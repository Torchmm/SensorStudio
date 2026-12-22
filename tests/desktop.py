import sys, subprocess, tempfile, os, json
from pathlib import Path
with tempfile.TemporaryDirectory() as tmp:
    job=json.loads(Path("examples/batch.json").read_text())
    job["template"]["mapping"]=str(Path("examples/mapping.yaml").resolve())
    job["items"]=[dict(source=str(Path("fixtures/trial.bag").resolve()),output="private.sbin"),
                  dict(source="private-missing.bag",output="missing.sbin")]
    spec=Path(tmp)/"private.json"
    spec.write_text(json.dumps(job))
    subprocess.run([sys.argv[1],"--test",spec,tmp],env=dict(os.environ,STUDIO_HISTORY_TEST="1"),check=True,timeout=40)
    history=json.loads((Path(tmp)/"task-history.json").read_bytes())
    assert history[0]["report"]["status"]=="partial" and history[0]["report"]["failed"]==1
    print("PASS task history isolated failure and redacted summary")
    subprocess.run([sys.argv[1],"--view","fixtures/imu.csv",tmp],check=True,timeout=25,
                   env=dict(os.environ,STUDIO_IMU_EDITOR=tmp))
    assert (Path(tmp)/"edited.bin").read_bytes()==Path("fixtures/imu_expected.bin").read_bytes()
    print("PASS visual IMU mapping, duplicate rejection and 397-sample byte comparison")
    subprocess.run([sys.argv[1],"--view","fixtures/trial.bag",tmp],check=True,timeout=35,
                   env=dict(os.environ,STUDIO_DETAIL_TEST="1"))
    for name in ("camera-detail","imu-detail"):
        assert (Path(tmp)/(name+".png")).stat().st_size>4096,name
    subprocess.run([sys.argv[1],"--test","fixtures/trial.bag",tmp],check=True,timeout=35)
    for name in ("chooser","import","viewer","conflict","analysis","diagnostics","conversion","compare","export","receipt"):
        assert (Path(tmp)/(name+".png")).stat().st_size>4096,name
    sys.path.insert(0,str(Path("tools").resolve()))
    from accept_product import compare
    assert compare(Path(tmp)/"desktop.sbin",False,True)==517
    env=dict(os.environ,STUDIO_TEST_ARCHIVE='1')
    subprocess.run([sys.argv[1],"--test","fixtures/trial.bag",tmp],env=env,check=True,timeout=50)
    assert (Path(tmp)/'budget.png').stat().st_size>4096
    from slambin import decode
    channels=decode((Path(tmp)/'archive.sbin').read_bytes())
    assert len(channels)==5 and sum(len(row[3]) for row in channels)==127
    assert all(row[2]['preset']=='archive' for row in channels)
    print("PASS GUI trial applied, range retained, five streams, 127 archived rows")
    subprocess.run([sys.argv[1],"--test","fixtures/trial.bag",tmp],check=True,timeout=60,
                   env=dict(os.environ,STUDIO_TEST_DRAFT='1'))
    subset=decode((Path(tmp)/'draft.sbin').read_bytes())
    assert sorted(len(c[3]) for c in subset)==[10,97], [(c[0],len(c[3])) for c in subset]
    assert all(c[2]['preset']=='archive' for c in subset)
    print("PASS A18 draft cancel/apply, two channels, 107 records")
