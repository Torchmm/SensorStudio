"""Exercise real Qt export controls, cached startup, selection and byte accounting."""
import json
import os
from pathlib import Path
import shutil
import sqlite3
from contextlib import closing
import subprocess
import sys
import tempfile

exe = Path(sys.argv[1]).resolve()
expected = {"imu0": (397, 22232), "cam0": (40, 32640), "cam1": (40, 20119),
            "lidar0": (20, 2080), "lidar1": (20, 1140)}

with tempfile.TemporaryDirectory() as tmp:
    work = Path(tmp)
    bag = work / "容量测试.bag"
    shutil.copyfile("fixtures/trial.bag", bag)
    cache = work / "cache"

    def run(src, *, hit=False, samples=8, fallback=0, **options):
        env = dict(os.environ, STUDIO_TEST_CACHE=str(cache), STUDIO_ESTIMATE_TEST=str(samples),
                   QT_FORCE_STDERR_LOGGING="1", **options)
        p = subprocess.run([exe, "--view", src, work], env=env, timeout=60,
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        log = p.stdout.decode("utf8", "replace")
        assert p.returncode == 0, log[-2000:]
        assert f"cached {str(hit).lower()} export false" in log, log[-2000:]
        assert "cached true export true" in log, log[-2000:]
        report = json.loads((work / "estimate.json").read_bytes())
        assert all(c["indexed_times"] for c in report["channels"])
        assert sum(c["size_decodes"] for c in report["channels"]) == fallback
        if not options:
            assert {c["id"]: (c["records"], int(c["baseline_bytes"]))
                    for c in report["channels"]} == expected
        return report

    full = run(bag)
    assert full["policy"]["preset"] == "archive"
    assert run(bag, hit=True) == full
    fewer = run(bag, samples=3)
    assert {c["samples"] for c in fewer["channels"]} == {0, 3}
    partial = run(bag, STUDIO_ESTIMATE_END="0.5")
    assert 0 < int(partial["index_bytes"]) < int(full["index_bytes"])
    assert len(run(bag, STUDIO_ESTIMATE_SUBSET="1")["channels"]) == len(expected) - 1
    raw = run(bag, STUDIO_ESTIMATE_RAW="1")
    assert int(raw["payload_bytes"]) == sum(size for _, size in expected.values())
    assert run(bag, hit=True) == full
    for f in cache.glob("*.ssc"):
        if f.read_bytes()[64:65] == b"{":
            f.write_bytes(b"incomplete")
    assert run(bag) == full
    stamp = bag.stat().st_mtime + 5
    os.utime(bag, (stamp, stamp))
    assert run(bag) == full
    db = Path("fixtures/trial_db3/metadata.yaml").resolve()
    assert run(db) == full
    assert run(db, samples=3) == fewer
    # Enlarge one CDR frame_id by a multiple of 4. Only this message should
    # require decoding for its length. The image payload itself stays identical.
    long_header = work / "long.db3"
    shutil.copyfile(db.with_name("trial_db3.db3"), long_header)
    with closing(sqlite3.connect(long_header)) as con:
        row, data = con.execute(
            "SELECT id,data FROM messages WHERE topic_id IN "
            "(SELECT id FROM topics WHERE type='sensor_msgs/msg/CompressedImage') "
            "ORDER BY id LIMIT 1 OFFSET 1").fetchone()
        assert data[:2] == bytes([0, 1])
        n = int.from_bytes(data[12:16], "little")
        payload = data[:12] + (n + 512).to_bytes(4, "little") + b"x" * 512 + data[16:]
        con.execute("UPDATE messages SET data=? WHERE id=?", (payload, row))
        con.commit()
    assert run(long_header, fallback=1)["total_bytes"] == full["total_bytes"]
    stored = run(Path("fixtures/reference.sbin").resolve())
    assert stored["policy"] == "stored copy" and stored["total_bytes"] == raw["total_bytes"]
    print("PASS ROS1/2 and SlamBin lengths, timeline, export reuse, range, subset, "
          "compression, sample count, cache corruption, long header and source invalidation")
