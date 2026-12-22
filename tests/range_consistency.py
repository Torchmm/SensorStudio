"""Use a private copy of the ROS2 recording with a late IMU start."""
from contextlib import closing
from pathlib import Path
import json, shutil, sqlite3, subprocess, sys, tempfile

exe = Path(sys.argv[1]).resolve()
def call(*args):
    run = subprocess.run([exe, *map(str, args)], capture_output=True, timeout=90)
    assert run.returncode == 0, (args, run.stderr)
    return json.loads(run.stdout)

with tempfile.TemporaryDirectory() as folder:
    tmp = Path(folder)
    db = tmp / "late.db3"
    shutil.copyfile("fixtures/trial_db3/trial_db3.db3", db)
    with closing(sqlite3.connect(db)) as conn:
        conn.execute("""delete from messages where id in
            (select m.id from messages m join topics t on m.topic_id=t.id
            where t.type like '%/Imu' order by m.id limit 4)""")
        conn.commit()
    mapping = ["--mapping", "examples/mapping.yaml"]
    window = ["--relative-ns", "0", "30000000"]
    dest = tmp / "late.sbin"
    for source, options in [(db, mapping), (dest, [])]:
        for basis in [[], ["--time", "header"], ["--time", "record"]]:
            args = ["analyze", source, *options, *basis, *window, "--sensor"]
            group = call(*args, "all")
            expected = next(c for c in group["channels"] if c["sensor"] == "imu0")
            result = call(*args, "imu0")
            assert result["count"] == expected["count"], (result["count"], expected["count"])
            assert result["range"]["origin_ns"] == group["range"]["origin_ns"]
            assert result.get("coverage") == expected.get("coverage")
            assert result["events"] == expected["events"]
            if not basis:
                assert result["count"] == 2
        if source == db:
            report = call("convert", db, *mapping, "--format", "sbin", "--output", dest)
            assert report["preset"] == "archive" and report["written"] == "513"
    raw = tmp / "imu.bin"
    call("convert", dest, "--topic", "imu0", "--format", "imu-bin", *window, "--output", raw)
    assert raw.stat().st_size == 2 * 56
    clip = tmp / "imu.sbin"
    call("clip", dest, "--channels", "imu0", *window, "--output", clip)
    assert call("analyze", clip, "--sensor", "imu0")["count"] == 2
    print("PASS common range across db3/sbin, selected/header/record, extract, clip and archive default")
    for args, want in [(["--distances", "1,2,3", "--include-reversible"], [0,1,2,3]),
                       (["--distances", "2"], [2])]:
        j = call("compare", "fixtures/tunnel_demo.jpg", *args, "--json", tmp / ("test%d.json"%len(want)))
        assert [t["distance"] for t in j["trials"]] == want
    print("PASS documented compare syntax and distance selection")
