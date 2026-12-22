import sys, subprocess, json, sqlite3, tempfile, shutil
from pathlib import Path
exe = Path(sys.argv[1]).resolve()
def run(*args, code=0):
    p = subprocess.run([exe,*args],capture_output=True,encoding="utf8")
    assert p.returncode==code, (args,p.stdout,p.stderr)
    return json.loads(p.stderr if code else p.stdout)

bag=Path("fixtures/trial.bag")
db=Path("fixtures/trial_db3")
mapping=Path("examples/mapping.yaml")
expected=json.loads(Path("fixtures/expected.json").read_bytes())["topics"]
for src in [bag,db,db/"metadata.yaml",db/"trial_db3.db3"]:
    topics=run("inspect",src)["topics"]
    assert {r["topic"]:int(r["count"]) for r in topics}=={r["topic"]:int(r["count"]) for r in expected}
    assert sum(t["supported"] for t in topics)==5
    for t in topics:
        p=run("preview",src,"--topic",t["topic"],"--ordinal","0")
        assert p["ordinal"]=="0" and "record_ns" in p
    assert len(run("validate-map",src,"--mapping",mapping)["channels"])==5
with tempfile.TemporaryDirectory() as tmp:
    path=Path(tmp)/"test.db3"
    shutil.copyfile(db/"trial_db3.db3",path)
    with sqlite3.connect(path) as con:
        for i,name,typ in [(41,"/new","custom/msg/Foo"),(42,"/front/mono","sensor_msgs/msg/Imu"),(43,"/empty","sensor_msgs/msg/Image")]:
            con.execute("insert into topics(id,name,type,serialization_format,offered_qos_profiles,type_description_hash) values (?,?,?,'cdr','','')",(i,name,typ))
        con.execute("insert into messages(topic_id,timestamp,data) values(41,0,x'0001')")
    con.close()
    result=run("inspect",path)["topics"]
    assert len(result)==9 and all(t["reason"] for t in result if not t["supported"])
    assert sum(t["supported"] for t in result)==5
    for change in [("id: cam1","id: CAM0"),("point_step: 24","point_step: 23"),("time, u32","time, f32")]:
        bad=Path(tmp)/"bad.yaml"
        bad.write_text(mapping.read_text().replace(*change))
        run("validate-map",db,"--mapping",bad,code=2)
print("PASS A01 A02 A03 catalog, previews, ambiguity and layout checks")
