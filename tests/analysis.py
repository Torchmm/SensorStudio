import json,subprocess,sys,tempfile
from pathlib import Path
def analyze(src,sensor,mode,*extra):
    return json.loads(subprocess.check_output([sys.argv[1],"analyze",src,"--sensor",sensor,"--time",mode,*extra]))
with tempfile.TemporaryDirectory() as d:
    for i,src in enumerate(["fixtures/trial.bag","fixtures/trial_db3","fixtures/reference.sbin"]):
        args=["--mapping","examples/mapping.yaml"] if i<2 else []
        for mode,expected,lost in [("header",[40,41,80,81,120],6),("record",[120],3)]:
            csv=Path(d)/f"{i}{mode}.csv"
            r=analyze(src,"imu0",mode,*args,"--events",csv)
            assert r["typical_ns"]=="5000000" and r["maximum_ns"]=="20000000"
            assert [int(e["ordinal"]) for e in r["events"]]==expected
            assert r["estimated_missing"]==lost and len(csv.read_text().splitlines())==1+len(expected)
            assert len(r["interval_extrema_rows"]) == len(r["interval_envelope_ns"])
            assert all(pair == [bucket[0],bucket[0]] for pair,bucket in zip(r["interval_extrema_rows"],r["interval_envelope_ns"]))
            assert r["axes"]["az"]["mean"]==9.81
            assert r["units"]["angular_velocity"]=="rad/s" and r["complete"]
            assert r["valid_timestamps"]==397 and r["interval_count"]==396
            assert r["source_rows"]==397 and r["processed_fraction"]==1
            assert r["payload_bytes_per_s"]>0
            assert all(e["clock_id"] and e["reason"] and e["time_source"]==mode for e in r["events"])
        cam=analyze(src,"cam0","header",*args)
        assert [x["row"] for x in cam["frames"]] == list(range(40))
        assert cam["per_second"][0]["first_row"] == 0
        low=[e for e in cam["value_events"] if e["kind"]=="low_sharpness"]
        assert {10,11}<={int(e["row"]) for e in low}
        assert all(e["value"]<=e["threshold"] for e in low)
        assert cam["gray_pixels_8bit"]==sum(cam["gray_histogram_8bit"])
        assert [x["gray_mean"] for x in cam["frames"][10:12]]==[0,255]
        cloud=analyze(src,"lidar0","header",*args)
        assert cloud["points"]==80
        assert [v["row"] for v in cloud["frames"]] == list(range(20))
    m=Path(d)/"xyzi.yaml"
    m.write_text("source_kind: xyzi")
    x=analyze("fixtures/xyzi.bin","lidar0","file","--mapping",m)
    assert x["points"]==4 and x["nonfinite_xyz"]==1 and x["zero_distance"]==1 and x["distance"]["max"]==5
    # Repeat the fixture rows in an isolated database to force interval bucketing.
    import shutil, sqlite3
    from contextlib import closing
    db=Path(d)/"buckets.db3"
    shutil.copyfile("fixtures/trial_db3/trial_db3.db3",db)
    with closing(sqlite3.connect(db)) as conn:
        topic=conn.execute("select id from topics where type like '%/Imu'").fetchone()[0]
        rows=conn.execute("select topic_id,timestamp,data from messages where topic_id=? order by id",(topic,)).fetchall()
        conn.executemany("insert into messages(topic_id,timestamp,data) values(?,?,?)",rows*3)
        conn.commit()
    report=analyze(db,"imu0","record","--mapping","examples/mapping.yaml")
    times=[r[1] for r in rows]*4
    step=(len(times)-1+1023)//1024
    assert step>1
    extrema=[]
    for i in range(1,len(times),step):
        group=range(i,min(i+step,len(times)))
        delta=lambda k:times[k]-times[k-1]
        extrema.append([min(group,key=delta),max(group,key=delta)])
    assert extrema==report["interval_extrema_rows"]
    assert any(a!=b for a,b in extrema)
    print("PASS interval extrema mapped to exact source rows",len(extrema))
    print("PASS A06 both clocks, raw image rows, IMU and clouds")
