import json, sys, subprocess, tempfile
from pathlib import Path

def call(src,dest,fmt,ids,*flags,code=0):
    p=subprocess.run([sys.executable,'apps/adapters/ros_export.py',src,'--exe',sys.argv[1],'--mapping','examples/mapping.yaml','--format',fmt,'--output',dest,'--channels',ids,*flags],capture_output=True,timeout=50)
    assert p.returncode==code,(p.returncode,p.stdout,p.stderr)
    if code:
        assert not dest.exists()
        return
    report=json.loads(p.stdout)
    assert report['verified']
    topics=json.loads(subprocess.check_output([sys.argv[1],'inspect',dest]))['topics']
    assert {t['topic']:int(t['count']) for t in topics if t['supported']}==report['topics'],topics
    for t in topics:
        subprocess.run([sys.argv[1],"preview",dest,"--topic",t["topic"],"--ordinal","last"],stdout=subprocess.DEVNULL,check=True)
    print(src,fmt,report)
    return report['written']

with tempfile.TemporaryDirectory() as d:
    root=Path(d)
    bag='fixtures/trial.bag'
    db='fixtures/trial_db3'
    std='imu0,cam0,cam1,lidar0'
    ids=std+',lidar1'
    accept='--accept-header-seq-change'
    assert call(bag,root/'same.bag','ros1',ids)==517
    assert call(db,root/'same','ros2',ids,'--relative-ns','500000000','1000000000')==127
    assert call(bag,root/'cross','ros2',std,accept)==497
    assert call(db,root/'cross.bag','ros1',std,accept)==497
    call(bag,root/'denied','ros2',std,code=5)
    call(bag,root/'livox','ros2',ids,accept,code=5)
