import tempfile,subprocess,sys,json,shutil
from pathlib import Path
exe=Path(sys.argv[1]).resolve()
def run(*args,code=0):
    p=subprocess.run([exe,*args],capture_output=True,encoding="utf8")
    assert p.returncode==code,(args,p.returncode,p.stderr)
    return json.loads(p.stdout if not code else p.stderr)
with tempfile.TemporaryDirectory() as d:
    tmp=Path(d)
    src=Path("fixtures")
    gold=(src/"imu_expected.bin").read_bytes()
    # A reordered, headerless dump with a spare first column must retain every source sample.
    plain=tmp/"reordered.txt"
    rearranged=[",".join(["0",*reversed(line.split(","))]) for line in (src/"imu.csv").read_text().splitlines()[1:]]
    plain.write_text("\n".join(rearranged))
    config=dict(header=False,columns=["time","ax","ay","az","gx","gy","gz"],
                units=dict(time="ns",acceleration="m/s^2",angular_velocity="rad/s"),
                column_indices=[7,6,5,4,3,2,1])
    layout=tmp/"columns.yaml"
    layout.write_text(json.dumps(config))
    run("convert",plain,"--mapping",layout,"--format","imu-bin","--output",tmp/"mapped.bin")
    assert (tmp/"mapped.bin").read_bytes()==gold
    config["column_indices"][2]=6
    layout.write_text(json.dumps(config))
    run("inspect",plain,"--mapping",layout,code=2)
    print("PASS headerless seven-column reordering, byte parity and duplicate rejection")
    for fmt in ["sbin","imu-bin"]:
        run("convert",src/"imu.csv","--mapping","examples/imu.yaml","--format",fmt,"--output",tmp/f"imu.{fmt}")
    assert (tmp/"imu.imu-bin").read_bytes()==gold
    for source in [tmp/"imu.sbin",src/"reference.sbin"]:
        dest=tmp/(source.name+".bin")
        run("convert",source,"--topic","imu0","--format","imu-bin","--output",dest)
        assert dest.read_bytes()==gold
    run("convert",src/"reference_clip.sbin","--topic","cam0","--format","png","--output",tmp/"images")
    assert len(list((tmp/"images").glob("*.png")))==10
    seq=tmp/"sequence"
    seq.mkdir()
    for f in src.glob("*.png"):shutil.copy(f,seq)
    run("convert",seq,"--format","sbin","--output",tmp/"cam.sbin")
    assert run("verify",tmp/"cam.sbin","--full")["count"]=="3"
    mapfile=tmp/"layout.yaml"
    mapfile.write_text("source_kind: xyzi\ntimestamp_ns: '1700000000000000001'\n")
    run("convert",src/"xyzi.bin","--mapping",mapfile,"--format","sbin","--output",tmp/"pc.sbin")
    pcd=tmp/"p.pcd"
    pcd.write_text("FIELDS x y z intensity\nSIZE 4 4 4 4\nTYPE F F F F\nCOUNT 1 1 1 1\nWIDTH 1\nHEIGHT 1\nPOINTS 1\nDATA ascii\n1 -2 3 4\n")
    assert run("preview",pcd,"--topic","lidar0")["points"][0]["y"]==-2
    run("convert",pcd,"--format","sbin","--output",tmp/"no.sbin",code=2)
    print("PASS IMU exact bytes, original ordinal PNG, filename timestamps, XYZI, PCD, untimed rejection")
