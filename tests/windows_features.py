import subprocess, sys, tempfile, json, struct, csv
from pathlib import Path
exe=Path(sys.argv[1]).resolve()
src=Path('fixtures/reference.sbin')
def call(*args,fail=False):
    p=subprocess.run([exe,*map(str,args)],capture_output=True,timeout=60)
    assert (p.returncode!=0)==fail,(p.returncode,p.stderr)
    if not fail:return json.loads(p.stdout)
with tempfile.TemporaryDirectory() as tmp:
    tmp=Path(tmp)
    def export(topic,fmt,name,*args,**kw):
        return call('convert',src,'--topic',topic,'--format',fmt,'--output',tmp/name,*args,**kw)
    for i in range(2):
        folder='pcd'+str(i)
        export('lidar'+str(i),'pcd',folder)
        files=sorted((tmp/folder).glob('*.pcd'))
        assert len(files)==20
        header,payload=files[0].read_bytes().split(b'DATA binary\n')
        assert (b'ring time' if not i else b'reflectivity tag line') in header
        assert len(payload)==(4*22 if not i else 3*19)
        call('preview',files[0],'--topic','lidar0')
    export('lidar0','xyzi','no',fail=True)
    assert not (tmp/'no').exists()
    export('lidar0','xyzi','xy','--allow-lossy')
    log=json.loads((tmp/'xy/manifest.jsonl').read_text().splitlines()[0])
    assert 'ring' in str(log['losses']) and len((tmp/'xy'/log['file']).read_bytes())==64
    export('lidar1','xyzi','no2','--allow-lossy',fail=True)
    export('lidar1','xyzi','reflect','--allow-lossy','--intensity-field','reflectivity')
    export('cam0','jpeg','no3',fail=True)
    export('cam0','jpeg','jpeg','--allow-lossy','--quality','92','--relative-ns','500000000','1000000000')
    assert len(list((tmp/'jpeg').glob('*.jpeg')))==10
    export('imu0','imu-bin','sorted.bin','--order','time')
    times=[r[0] for r in struct.iter_unpack('<q6d',(tmp/'sorted.bin').read_bytes())]
    assert len(times)==397 and times==sorted(times)
    print('PASS PCD binary, XYZI, JPEG permission and interval, IMU sorted')
    j=call('analyze',src,'--sensor','all','--events',tmp/'events.csv')
    assert len(j['channels'])==5 and j['common_coverage'] and j['channels'][0]['per_second']
    j=call('analyze',src,'--sensor','imu0','--variable-rate')
    assert j['estimated_missing']==0 and j['backward_adjacent']==1
    assert call('analyze',src,'--sensor','imu0','--period-ns','5000000')['estimated_missing']==6
    point=call('preview',src,'--topic','lidar1','--point','1')
    assert int(point['point']['absolute_ns'])==int(point['timebase'])+int(point['point']['fields']['offset_time'])
    print('PASS aggregate analysis, variable rate, nominal period and absolute point time')
    budget=call('estimate',src)
    assert sum(int(i['records']) for i in budget['channels'])==517
    assert int(budget['index_bytes'])==517*112
    assert int(budget['payload_bytes'])>0 and budget['gb_per_hour']>0
    sub=call('estimate','fixtures/trial.bag','--mapping','examples/mapping.yaml','--relative-ns','0','1000000000')
    assert 0<int(sub['index_bytes'])<517*112
    trial=call('compare',src,'--topic','cam0','--relative-ns','500000000','1000000000','--samples','3','--seed','6','--csv',tmp/'comparison.csv')
    assert len(list(csv.DictReader((tmp/'comparison.csv').open())))==12
    assert all(10<=int(frame['row'])<20 for frame in trial['frames'])
    args=('compare',src,'--topic','cam0','--relative-ns','500000000','1000000000','--samples','6','--seed','7','--scenes')
    scenes=call(*args,'--csv',tmp/'scenes.csv')
    again=call(*args,"--benchmark")
    assert again["benchmark"]["jxl_encoder_version"]>0
    assert all(s["workers"]==4 and s["four_worker_fps"]>0 and
               s["random_source_fetch_p95_ms"]>=0 and s["random_memory_decode_p95_ms"]>0 and
               s["process_peak_mib"]>0 for s in again["summary"])
    assert scenes['sampling']=='scene_proxies' and scenes['probed']==10
    pairs=lambda report: [(int(f['row']), f['selection']) for f in report['frames']]
    assert pairs(scenes)==pairs(again)
    assert {k for _,k in pairs(scenes)}=={'high_change','low_change','dark','low_texture','high_residual','random'}
    assert len({i for i,_ in pairs(scenes) if 10<=i<20})==6
    rows=list(csv.DictReader((tmp/'scenes.csv').open()))
    assert len(rows)==24 and all(r['selection'] and r['pixel_decode_ms'] for r in rows)
    for f in scenes['frames']:
        for trial in f['trials']:
            assert abs(trial['decode_ms']-trial.get('jpeg_restore_ms',0)-trial['pixel_decode_ms'])<1e-5
            assert ('jpeg_restore_ms' in trial)==(trial['mode']=='jpeg_restore')
    print('PASS capacity, selection, scene sampling, separate timings and CSV')

