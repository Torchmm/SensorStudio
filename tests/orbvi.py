"""ROS 2 SQLite/CDR interoperability test for ORBVI-4P. No camera capture needed."""
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile
from contextlib import closing

import numpy as np
from rosbags.rosbag2 import Writer
from rosbags.typesys import Stores, get_typestore, get_types_from_msg

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from slambin import decode

# Wire fields from Torchmm/orbvi-4p-driver @ 1f434fe67023c4943c37e39476cee53cc62f774d.
# Constants are not serialized. ORBVI_MSG_DIR enables testing the upstream files directly.
FIELDS = {
    "ImageFrame": """std_msgs/Header header
uint32 camera_id
uint32 width
uint32 height
string encoding
uint32 stride_y
uint32 stride_uv
uint8[] data
""",
    "ImageGroup": """std_msgs/Header header
uint64 group_sequence
uint64 boot_id
uint8[16] session_id
uint8 sync_state
uint8 clock_domain
uint8 device_time_source
uint8 selected_time_source
uint64 sync_generation
uint32 sync_age_ms
uint64 estimated_error_ns
bool absolute_time_valid
bool sensor_time_mapping_valid
uint64[4] raw_timestamp_ns
uint64[4] synchronized_timestamp_ns
uint32[4] exposure_duration_us
bool[4] exposure_duration_valid
orbvi_usb_msgs/ImageFrame[4] frames
""",
}
GROUP = "orbvi_usb_msgs/msg/ImageGroup"
FRAME = "orbvi_usb_msgs/msg/ImageFrame"
IMU = "sensor_msgs/msg/Imu"
TOPIC = "/orbvi/image_group"
T = 1700000000000000001
STEP = 100_000_000
SEQ = [80, 81, 83, 83, 84, 85, 86, 87, 88, 89, 90, 91]


def registry():
    store = get_typestore(Stores.ROS2_HUMBLE)
    for name, definition in FIELDS.items():
        if os.getenv("ORBVI_MSG_DIR"):
            definition = (Path(os.environ["ORBVI_MSG_DIR"]) / (name + ".msg")).read_text(encoding="utf8")
        store.register(get_types_from_msg(definition, "orbvi_usb_msgs/msg/" + name))
    return store


def make_bag(path, width=96, height=64, count=12, fault=None, topic=TOPIC):
    s = registry()
    types = s.types

    def header(t, name):
        stamp = types["builtin_interfaces/msg/Time"](*divmod(t, 10**9))
        return types["std_msgs/msg/Header"](stamp, name)

    with Writer(path, version=9) as out:
        group = out.add_connection(topic, GROUP, typestore=s)
        imu = out.add_connection("/orbvi/imu0", IMU, typestore=s)
        for k in range(count):
            stamp = T + k * STEP
            frames = []
            for cam in range(4):
                # Different Y/UV row padding. Camera colors distinguish U from V.
                sy, suv = width + 2 + cam, width + 6 + cam
                y = np.full((height, sy), 0xAD, dtype=np.uint8)
                uv = np.full((height // 2, suv), 0xBE, dtype=np.uint8)
                y[:, :width] = (np.arange(width) + np.arange(height)[:, None] + k * 7) % 196 + 24
                uv[:, :width:2] = [128, 90, 54, 230][cam]
                uv[:, 1:width:2] = [128, 220, 34, 110][cam]
                pixels = np.concatenate((y.ravel(), uv.ravel()))
                frame = types[FRAME](header(stamp, f"cam{cam}_optical"), cam, width, height,
                                     "nv12", sy, suv, pixels)
                if fault and k == 1 and cam == 3:
                    fault(frame)
                frames.append(frame)
            raw = np.arange(4, dtype=np.uint64) * 73 + np.uint64(2**63 + 20 + k * STEP)
            synced = np.arange(4, dtype=np.uint64) * 31 + np.uint64(stamp)
            session = np.arange(16, dtype=np.uint8)
            msg = types[GROUP](header(stamp, "orbvi"), SEQ[k] if k < len(SEQ) else 80+k,
                               2**63+41, session, 5, 1, 4, 3, 9, 2, 12345, False, True,
                               raw, synced, np.array([400, 550, 650, 700], dtype=np.uint32),
                               np.array([True, False, True, True]), frames)
            out.write(group, stamp+101, s.serialize_cdr(msg, GROUP, little_endian=k % 2 == 0))
            vec = types["geometry_msgs/msg/Vector3"]
            for j in range(20):
                t = stamp + j*STEP//20
                sample = types[IMU](header(t, "imu"), types["geometry_msgs/msg/Quaternion"](0.,0.,0.,1.),
                                    np.zeros(9), vec(0.25,0.,0.), np.zeros(9),
                                    vec(0.,0.,9.81), np.zeros(9))
                out.write(imu, t+102, s.serialize_cdr(sample, IMU))

def invoke(exe, *args, ok=True):
    p = subprocess.run([exe, *map(str, args)], capture_output=True, timeout=90)
    assert (p.returncode == 0) == ok, (args, p.returncode, p.stderr[:500], p.stdout[:300])
    return json.loads(p.stdout) if ok else p.stderr.decode("utf-8", errors="replace")


def check(cli, consumer, tmp):
    bag = tmp / "four"
    make_bag(bag)
    db = next(bag.glob("*.db3"))
    for source in [bag, bag / "metadata.yaml", db]:
        topics = invoke(cli, "inspect", source)["topics"]
        assert len(topics) == 5 and all(t["supported"] for t in topics)
        assert [t["camera_id"] for t in topics[:4]] == list(range(4))
        assert all(t["source_topic"] == TOPIC and t["count"] == "12" for t in topics[:4])
    print("PASS directory, metadata.yaml and db3 -> four virtual cameras plus IMU")
    group = invoke(cli, "preview", bag, "--topic", TOPIC, "--ordinal", 2)
    assert group["orbvi"]["group_sequence"] == "83"
    assert [f["camera_id"] for f in group["frames"]] == list(range(4))
    invoke(cli, "validate-map", bag, "--mapping", "examples/orbvi.yaml")
    physical = registry()
    with closing(sqlite3.connect(db.as_uri()+"?mode=ro", uri=True)) as con:
        source = [physical.deserialize_cdr(payload, GROUP) for (payload,) in con.execute(
            "select data from messages where topic_id=(select id from topics where type=?) order by id",
            (GROUP,))]
    estimate = invoke(cli, "estimate", bag, "--mapping", "examples/orbvi.yaml")
    sizes = {c["id"]: int(c["baseline_bytes"]) for c in estimate["channels"]}
    assert all(c["size_decodes"] == 0 for c in estimate["channels"])
    for i in range(4):
        assert sizes[f"cam{i}"] == sum(g.frames[i].data.nbytes for g in source)
    output = tmp / "original.sbin"
    report = invoke(cli, "convert", bag, "--format", "sbin", "--output", output)
    assert report["written"] == "288" and not any(c["lossy"] for c in report["channels"])
    assert invoke(cli, "verify", output, "--full")["status"] == "verified"
    channels = {name: (kind, meta, rows) for name, kind, meta, rows in decode(output.read_bytes())}
    assert set(channels) == {"cam0", "cam1", "cam2", "cam3", "imu0"}
    assert len(channels["imu0"][2]) == 240
    for i in range(4):
        kind, meta, rows = channels[f"cam{i}"]
        assert kind == 2 and len(rows) == len(source) == 12
        assert meta["source_topic"] == TOPIC and meta["camera_id"] == i and meta["source_type"] == GROUP
        for k, (row, group) in enumerate(zip(rows, source, strict=True)):
            frame = group.frames[i]
            t = T + k*STEP
            assert row[:4] == (k, t, t, t+101)
            assert row[-1] == frame.data.tobytes()
            a = {**meta["layout"], **meta.get("overrides", {}).get(str(k), {})}
            assert a["frame_id"] == frame.header.frame_id and a["camera_id"] == i
            assert (a["stride_y"], a["stride_uv"]) == (frame.stride_y, frame.stride_uv)
            g = a["orbvi"]
            assert g["group_sequence"] == str(group.group_sequence) and int(g["boot_id"]) == group.boot_id
            assert g["session_id"] == group.session_id.tolist()
            assert g["raw_timestamp_ns"] == list(map(str, group.raw_timestamp_ns))
            assert g["synchronized_timestamp_ns"] == list(map(str, group.synchronized_timestamp_ns))
            assert g["exposure_duration_us"] == group.exposure_duration_us.tolist()
            assert g["exposure_duration_valid"] == group.exposure_duration_valid.tolist()
            assert g["selected_time_source"] == 3 and g["sync_state"] == 5
    print("PASS CDR LE/BE, Y/UV bytes and padding, all four cameras, 64-bit times, group metadata")
    real = invoke(consumer, output)
    assert real["images"] == real["nv12_frames"] == 48 and real["groups"] == 12
    assert real["first_y"] == [24]*4
    assert real["first_rgb"][0] == [9, 9, 9]
    assert real["first_rgb"][1][0] > 145 and real["first_rgb"][3][2] > 200
    fused = invoke(consumer, output, "cam0", "cam1", "cam2", "cam3", "imu0")
    assert fused["groups"] == 12 and fused["imu"] == 240 and fused["first_accel"] == [0, 0, 9.81]
    assert "missing IMU" in invoke(consumer, output, "cam0", "cam1", "cam2", "cam3", "cam1", ok=False)
    print("PASS independent C++ SDK ordered groups, IMU, luma and color", fused)
    for src in (bag, output):
        j = invoke(cli, "analyze", src, "--sensor", "cam1")
        g = j["orbvi"]
        assert j["decode_failures"] == 0 and g["sequence_gaps"] == g["duplicates"] == 1
        assert g["invalid_exposure"] == 12 and g["max_raw_spread_ns"] == "219"
        assert g["max_synchronized_spread_ns"] == "93"
        assert j["frames"][1]["exposure_us"] is None
    print("PASS source and .sbin group gap, repeat, time spread and exposure diagnostics")

    clipped = tmp/"clip.sbin"
    invoke(cli, "clip", output, "--output", clipped, "--relative-ns", 2*STEP, 5*STEP)
    subset = invoke(consumer, clipped)
    assert subset["groups"] == 3 and subset["first_sequence"] == "83" and subset["first_ordinal"] == "2"
    partial = tmp/"partial.sbin"
    invoke(cli, "clip", output, "--output", partial, "--channels", "cam0,cam1,cam3")
    assert "missing camera" in invoke(consumer, partial, ok=False)
    assert "inconsistent" in invoke(consumer, output, "cam1", "cam0", "cam2", "cam3", ok=False)
    print("PASS grouped clip preserves ordinals and duplicate sequences, incomplete/swapped group rejected")

    save = tmp/"map.json"
    invoke(cli, "validate-map", bag, "--save-map", save)
    plan = json.loads(save.read_bytes())
    mixed = tmp/"mixed.json"
    plan["channels"][1]["time_source"] = "record"
    mixed.write_text(json.dumps(plan))
    assert "ORBVI" in invoke(cli, "validate-map", bag, "--mapping", mixed, ok=False)
    for c in plan["channels"]:
        c["enabled"] = c["id"] == "cam2"
        if c["enabled"]:
            c["id"] = "left"
            c["time_source"] = "record"
    custom = tmp/"single.json"
    custom.write_text(json.dumps(plan))
    single = tmp/"one.sbin"
    invoke(cli, "convert", bag, "--format", "sbin", "--mapping", custom, "--output", single)
    [(alias, _, meta, rows)] = decode(single.read_bytes())
    assert alias == "left" and meta["camera_id"] == 2 and rows[1][1] == rows[1][3] == T+STEP+101
    assert rows[1][-1] == source[1].frames[2].data.tobytes()
    for fmt in ["original", "png"]:
        folder = tmp / ("frames-" + fmt)
        invoke(cli, "convert", output, "--topic", "cam2", "--format", fmt, "--ordinal", 1, "--output", folder)
        if fmt == "original":
            assert next(folder.glob("*.nv12")).read_bytes() == rows[1][-1]
        else:
            assert next(folder.glob("*.png")).read_bytes().startswith(b"\x89PNG")
    print("PASS select one camera, alias/time basis, original NV12 and PNG export")

    job = json.loads(Path("examples/compact.json").read_bytes())
    job.update(source="four", mapping=save.name, channels=[f"cam{i}" for i in range(4)],
               output="lossy.sbin")
    (tmp/"job.json").write_text(json.dumps(job))
    report = invoke(cli, "convert", "--job", tmp/"job.json")
    assert all(c["lossy"] for c in report["channels"])
    assert invoke(consumer, tmp/"lossy.sbin")["groups"] == 12
    print("PASS explicitly lossy JPEG XL retains group metadata")

    for n, change in enumerate([lambda x: setattr(x, "camera_id", 1),
                                lambda x: setattr(x, "stride_uv", 1),
                                lambda x: setattr(x, "data", x.data[:-1]),
                                lambda x: setattr(x.header.stamp, "nanosec", 1),
                                lambda x: setattr(x, "encoding", "nv21")]):
        bad = tmp / f"bad{n}"
        make_bag(bad, count=4, fault=change)
        dest = tmp / f"bad{n}.sbin"
        error = invoke(cli, "convert", bad, "--format", "sbin", "--output", dest, ok=False)
        assert "ORBVI" in error and not dest.exists(), error
    print("PASS bad camera ID, stride, length, header or encoding prevents partial export")

    other = tmp / "remapped"
    make_bag(other, count=2, topic="/custom/four")
    with closing(sqlite3.connect(next(other.glob("*.db3")))) as con:
        con.execute("update message_definitions set encoded_message_definition='int32 wrong' where topic_type=?", (GROUP,))
        con.commit()
        topics = invoke(cli, "inspect", other)["topics"]
        assert not topics[0]["supported"] and topics[1]["supported"]
        con.execute("drop table message_definitions")
        con.commit()
    j = invoke(cli, "preview", other, "--topic", "/custom/four/frames/2")
    assert j["layout"]["camera_id"] == 2
    print("PASS incompatible definition isolated, remapping and definition-free Humble SQLite")


def desktop(exe, cli, tmp):
    make_bag(tmp/"four", 640, 544)
    invoke(cli, "convert", tmp/"four", "--format", "sbin", "--output", tmp/"four.sbin")
    for name in ["four", "four.sbin"]:
        folder = tmp / ("view-" + name)
        folder.mkdir()
        subprocess.run([exe, "--view", tmp/name, folder], check=True, timeout=90,
                       env=dict(os.environ, STUDIO_ORBVI_TEST="1", STUDIO_TEST_CACHE=str(tmp/"cache")))
        # Stored .sbin files go directly to the workbench without a mapping dialog.
        shots = ["color", "gray"] if name.endswith(".sbin") else ["import", "color", "gray"]
        for shot in shots:
            assert (folder/(shot + ".png")).stat().st_size > 4096
        print("PASS import, four-camera RGB and Y plane switch, final seek", name)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as path:
        if sys.argv[1] == "--desktop":
            desktop(*sys.argv[2:4], Path(path))
        else:
            check(*sys.argv[1:3], Path(path))
