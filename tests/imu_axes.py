"""Exercise the real desktop toggle and compare all six IMU components independently."""
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path("tools").resolve()))
from slambin import decode, encode12

gui, cli = (Path(a).resolve() for a in sys.argv[1:3])


def read(path):
    return {name: (kind, meta, rows) for name, kind, meta, rows in decode(path.read_bytes())}


def rotate(payload):
    t, x, y, z, gx, gy, gz = struct.unpack("<q6d", payload)
    return struct.pack("<q6d", t, x, -y, -z, gx, -gy, -gz)


def command(*args, fail=False):
    proc = subprocess.run([cli, *args], capture_output=True, timeout=25)
    assert (proc.returncode != 0) == fail, (args, proc.stderr)
    if not fail:
        return json.loads(proc.stdout)


def desktop(src, dest, mode):
    dest.mkdir()
    env = dict(os.environ, STUDIO_IMU_AXES=mode, STUDIO_TEST_CACHE=str(dest.parent/"cache"))
    proc = subprocess.run([gui, "--view", src, dest], env=env, capture_output=True, timeout=45)
    assert proc.returncode == 0, proc.stderr[-1500:]
    assert (dest/"imu-axes.png").stat().st_size > 4096
    report = json.loads((dest/"axes.json").read_bytes())
    assert [c["id"] for c in report["channels"] if "imu_transform" in c] == (
        ["imu0"] if mode == "rotate" else [])
    out = dest/"axes.sbin"
    command("verify", out, "--full")
    return out


def check(old, new):
    assert old.keys() == new.keys()
    for name, (kind, meta, rows) in new.items():
        before = old[name][2]
        if name != "imu0":
            assert rows == before, name
            continue
        assert kind == 1 and meta["imu_frame"] == "FLU"
        assert meta["imu_transform"]["axis_signs"] == [1, -1, -1]
        assert len(rows) == len(before) == 397
        for a, b in zip(before, rows):
            assert a[:-1] == b[:-1] and rotate(a[-1]) == b[-1], a[0]


with tempfile.TemporaryDirectory() as tmp:
    work = Path(tmp)
    bag = Path("fixtures/trial.bag")
    original = read(desktop(bag, work/"default", "copy"))
    assert "imu_frame" not in original["imu0"][1]
    assert b"".join(row[-1] for row in original["imu0"][2]) == Path("fixtures/imu_expected.bin").read_bytes()
    result = desktop(bag, work/"enabled", "rotate")
    rotated = read(result)
    check(original, rotated)
    assert rotated["imu0"][1]["layout"]["orientation_xyzw"] == [1, 0, 0, 0]
    assert read(desktop(result, work/"locked", "locked"))["imu0"] == rotated["imu0"]
    db = Path("fixtures/trial_db3/metadata.yaml")
    check(original, read(desktop(db, work/"ros2", "rotate")))
    print("PASS ROS1, ROS2, default off, channel exclusion, six axes, timestamps and repeat guard")

    archive = Path("fixtures/reference_compact.sbin")
    check(read(archive), read(desktop(archive, work/"compressed", "rotate")))
    _, meta, rows = original["imu0"]
    layout = meta["layout"]
    layout["orientation_xyzw"] = [0.5, -0.5, 0.5, 0.5]
    layout["angular_velocity_covariance"] = [10, 1, 2, 1, 20, 3, 2, 3, 30]
    layout["linear_acceleration_covariance"] = layout["angular_velocity_covariance"]
    layout["orientation_covariance"] = layout["angular_velocity_covariance"]
    unknown = [-1] + [1] * 8
    meta["overrides"]["1"].update(orientation_covariance=unknown,
                                  angular_velocity_covariance=unknown,
                                  orientation_xyzw=[0, 0, 0, 1])
    dual = work/"dual.sbin"
    dual.write_bytes(encode12([("imu0", 1, meta, rows), ("imu1", 1, meta, rows)]))
    two = read(desktop(dual, work/"two", "rotate"))
    check(read(dual), two)
    out = two["imu0"][1]
    assert out["layout"]["source_frame_id"] == "imu" and out["layout"]["frame_id"] == "imu_flu"
    assert out["layout"]["orientation_xyzw"] == [0.5, 0.5, 0.5, -0.5]
    for field in ("orientation_covariance", "angular_velocity_covariance", "linear_acceleration_covariance"):
        assert out["layout"][field] == [10, -1, -2, -1, 20, 3, -2, 3, 30]
    assert out["overrides"]["1"]["orientation_xyzw"] == [0, 0, 0, 1]
    assert out["overrides"]["1"]["orientation_covariance"] == unknown
    assert out["overrides"]["1"]["angular_velocity_covariance"] == unknown
    print("PASS compressed frame byte parity, two IMUs, orientation, covariances and -1 sentinels")

    flags = ["--imu-frd-to-flu", "imu0"]
    for fmt in ("imu-bin", "csv", "txt"):
        target = work/f"imu.{fmt}"
        report = command("convert", "fixtures/imu.csv", "--mapping", "examples/imu.yaml",
                         "--format", fmt, "--output", target, *flags)
        assert report["imu_frame"] == "FLU"
        data = target.read_bytes()
        if fmt != "imu-bin":
            values = [line.replace(",", " ").split() for line in data.decode().splitlines()[int(fmt=="csv"):]]
            data = b"".join(struct.pack("<q6d", int(v[0]), *map(float, v[1:])) for v in values)
        assert data == b"".join(r[-1] for r in rotated["imu0"][2])
    target = work/"clip.sbin"
    command("clip", archive, *flags, "--relative-ns", "500000000", "1000000000", "--output", target)
    assert read(target)["imu0"][2] == [row for row in rotated["imu0"][2]
                                      if 500000000 <= row[1] - 1700000000000000001 < 1000000000]
    for source, channel in ((result, "imu0"), (archive, "cam0"), (archive, "unknown")):
        command("clip", source, "--imu-frd-to-flu", channel, "--output", work/"invalid.sbin", fail=True)
        assert not (work/"invalid.sbin").exists()
    env = dict(os.environ, STUDIO_IMU_SINGLE="1", STUDIO_TEST_CACHE=str(work/"cache"))
    subprocess.run([gui, "--view", bag, work], env=env, capture_output=True, timeout=30, check=True)
    assert (work/"single.bin").read_bytes() == (work/"imu.imu-bin").read_bytes()
    spec = work/"mix.json"
    spec.write_text(json.dumps(dict(version=1, clock_id="source", output="mixed.sbin",
        sources=[dict(source_id="a", path="default/axes.sbin"),
                 dict(source_id="b", path="enabled/axes.sbin")])))
    command("merge", "--job", spec, fail=True)
    assert not (work/"mixed.sbin").exists()
    print("PASS single export button, BIN/CSV/TXT, range clipping and invalid selections")
