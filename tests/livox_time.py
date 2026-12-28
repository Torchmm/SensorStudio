"""Drive the Qt export sheet, then check independent index and SDK point reads."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path("tools").resolve()))
from slambin import decode, encode12

gui, cli = (Path(a).resolve() for a in sys.argv[1:3])


def read(path):
    return {name: (kind, meta, rows) for name, kind, meta, rows in decode(path.read_bytes())}


def desktop(src, name, mode="default", *, fail=False, **options):
    dest = work / name
    dest.mkdir()
    env = dict(os.environ, STUDIO_LIVOX_TIME=mode, STUDIO_TEST_CACHE=str(work / "cache"),
               QT_FORCE_STDERR_LOGGING="1", **options)
    proc = subprocess.run([gui, "--view", src, dest], env=env, capture_output=True, timeout=50)
    out = dest / "livox.sbin"
    if fail:
        assert proc.returncode == 1 and b"ROS Header" in proc.stderr and not out.exists(), proc.stderr
        return
    assert proc.returncode == 0, proc.stderr[-1500:]
    assert (dest / "livox.png").stat().st_size > 4096
    report = json.loads((dest / "livox.json").read_bytes())
    checks = {c["id"]: c["livox_time"] for c in report["channels"] if "livox_time" in c}
    preview = json.loads((dest / "preview.json").read_bytes())
    assert "lidar0" not in preview
    subprocess.run([cli, "verify", out, "--full"], check=True, capture_output=True, timeout=20)
    return out, checks, preview["lidar1"]["check"]


def check_header(old, path):
    new = read(path)
    assert new.keys() == old.keys()
    for name, (kind, meta, rows) in new.items():
        before = old[name][2]
        if name != "lidar1":
            assert rows == before
            continue
        assert kind == 4 and meta["livox_point_time_base"] == "header"
        assert len(rows) == len(before)
        for a, b in zip(before, rows):
            assert a[:5] == b[:5] and a[-1] == b[-1] and b[5] == a[2]
            layout = dict(meta["layout"], **meta.get("overrides", {}).get(str(a[0]), {}))
            assert layout["livox_original_timebase_ns"] == str(a[5])
            assert layout["point_time"] == ["offset_time", "ns", "timebase"]
    point = json.loads(subprocess.check_output(
        [cli, "preview", path, "--topic", "lidar1", "--point", "1"]))["point"]
    assert int(point["absolute_ns"]) == old["lidar1"][2][0][2] + int(point["fields"]["offset_time"])


with tempfile.TemporaryDirectory() as tmp:
    work = Path(tmp)
    bag = Path("fixtures/trial.bag")
    raw, checks, preview = desktop(bag, "original")
    assert preview["basis"] == checks["lidar1"]["basis"] == "timebase"
    assert preview["peak_timebase_minus_header_ns"] == "-10000"
    assert checks["lidar1"]["checked"] == 20 and not checks["lidar1"]["timebase_header_mismatch"]
    original = read(raw)
    assert all(row[5] == row[2] - 10000 for row in original["lidar1"][2])
    for src, name in [(bag, "ros1"), ("fixtures/trial_db3/metadata.yaml", "ros2")]:
        out, checks, _ = desktop(src, name, "header")
        check_header(original, out)
        assert checks["lidar1"]["basis"] == "header"
    skipped, checks, _ = desktop(bag, "skip", "skip")
    assert not checks and "lidar1" not in read(skipped)
    print("PASS ROS1 + ROS2, default original, Header + offset, channel deselection")

    kind, meta, rows = read(Path("fixtures/reference_compact.sbin"))["lidar1"]
    # A large clock difference, one unsampled outlier, and the exact 1 s boundary.
    def move(row, delta):
        return (*row[:5], row[2] + delta, row[-1])

    dual = work / "dual.sbin"
    shifted = [move(row, 37000000000) for row in rows]
    sparse = [move(row, -1000000001 if i == 5 else 1000000000) for i, row in enumerate(rows)]
    dual.write_bytes(encode12([("lidar1", kind, meta, shifted), ("lidar2", kind, meta, sparse)]))
    out, checks, preview = desktop(dual, "corrected", "header")
    assert preview["timebase_header_mismatch"] == preview["checked"] == 3
    assert preview["peak_timebase_minus_header_ns"] == "37000000000"
    assert checks["lidar1"]["timebase_header_mismatch"] == 20
    assert checks["lidar1"]["effective_scan_mismatch"] == 0
    assert checks["lidar2"]["timebase_header_mismatch"] == checks["lidar2"]["effective_scan_mismatch"] == 1
    assert checks["lidar2"]["first_anomaly_ordinal"] == "5"
    assert checks["lidar2"]["first_scan_mismatch_ordinal"] == "5"
    check_header(read(dual), out)
    copy, checks, preview = desktop(out, "again")
    assert checks["lidar1"]["basis"] == preview["basis"] == "header"
    check_header(read(dual), copy)
    restored, checks, _ = desktop(copy, "restore", "timebase", STUDIO_LIVOX_START="0.5",
                                  STUDIO_LIVOX_END="1")
    assert checks["lidar1"]["checked"] == checks["lidar1"]["effective_scan_mismatch"] == 5
    _, restored_meta, restored_rows = read(restored)["lidar1"]
    assert "livox_point_time_base" not in restored_meta and restored_rows == shifted[5:10]
    assert "livox_original_timebase_ns" not in restored_meta["layout"]
    print("PASS independent channels, 37 s, strict threshold, unsampled anomaly, compressed round trip")
    mixed = work / "mix.json"
    mixed.write_text(json.dumps(dict(version=1, clock_id=meta["clock_id"], output="mixed.sbin",
        sources=[dict(source_id="a", path="dual.sbin"),
                 dict(source_id="b", path="corrected/livox.sbin")])))
    proc = subprocess.run([cli, "merge", "--job", mixed], capture_output=True, timeout=20)
    assert proc.returncode and b"livox_point_time_base" in proc.stdout + proc.stderr
    assert not (work / "mixed.sbin").exists()

    # A primary clock based on device time must stay on device time in Header mode.
    other_clock = work / "other-clock.sbin"
    device = [(a[0], a[5], *a[2:]) for a in shifted]
    other_clock.write_bytes(encode12([("lidar1", kind, dict(meta, time_source="timebase"), device)]))
    other, checks, preview = desktop(other_clock, "preserve-clock", "header")
    assert preview["original_scan_mismatch"] == 0 and preview["header_scan_mismatch"] == 3
    assert checks["lidar1"]["effective_scan_mismatch"] == 20
    check_header(read(other_clock), other)
    print("PASS mixed-basis merge guard and selected clock preserved with warning")

    for case, stamp in [("missing", None), ("negative", -1), ("overflow", 2**63 - 1)]:
        bad = work / (case + ".sbin")
        a = rows[0]
        flags = a[4] if stamp is not None else a[4] & ~2
        bad.write_bytes(encode12([("lidar1", kind, meta,
                                   [(a[0], a[1], stamp or 0, a[3], flags, *a[5:]), *rows[1:]])]))
        _, checks, preview = desktop(bad, case + "-raw")
        assert checks["lidar1"]["invalid_header"] == preview["invalid_header"] == 1
        desktop(bad, case + "-reject", "header", fail=True)
    print("PASS missing, negative or unsafe Header reported, no silent fallback or partial output")
