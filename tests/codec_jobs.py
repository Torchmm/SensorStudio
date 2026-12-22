from pathlib import Path
import tempfile, subprocess, json, sys, sqlite3, shutil
from contextlib import closing
sys.path.insert(0,str(Path("tools").resolve()))
from slambin import decode
exe=Path(sys.argv[1]).resolve()
def call(*args,code=0):
    p=subprocess.run([exe,*map(str,args)],capture_output=True,encoding='utf8')
    assert p.returncode==code,(p.returncode,p.stderr)
    return json.loads(p.stderr if code else p.stdout)
with tempfile.TemporaryDirectory() as tmp:
    tmp=Path(tmp)
    db=tmp/'four.db3'
    shutil.copyfile('fixtures/trial_db3/trial_db3.db3',db)
    mapping=call('validate-map',db,'--mapping','examples/mapping.yaml')['channels']
    with closing(sqlite3.connect(db)) as con:
        for i in [2,3]:
            orig=mapping[i-1]
            name='/another/'+str(i)
            con.execute("insert into topics select id+100,?,type,serialization_format,offered_qos_profiles,type_description_hash from topics where id=?",(name,i))
            con.execute("insert into messages(topic_id,timestamp,data) select topic_id+100,timestamp,data from messages where topic_id=? order by id",(i,))
            c=dict(orig,id='cam'+str(i),topic=name)
            del c['stream_key']
            mapping.append(c)
        con.commit()
    spec=tmp/'map.yaml'
    spec.write_text(json.dumps(dict(version=1,defaults={},channels=mapping)))
    for d,kind in enumerate(['export','archive','balanced','balanced','compact']):
        j=json.loads(Path('examples',kind+'.json').read_bytes())
        path=tmp/(str(d)+'.sbin')
        j.update(output=str(path),source=str(db),mapping=str(spec),channels=[x['id'] for x in mapping])
        if d>=2:j['compression']['image']['distance']=d-1
        job=tmp/'job.json'
        job.write_text(json.dumps(j))
        stats=call('convert','--job',job)
        assert stats['written']=='597',stats
        call('verify',path,'--full')
        records=decode(path.read_bytes())
        if d==3 and len(sys.argv)>2 and sys.argv[2]=="--view":
            target=Path(sys.argv[4]) if len(sys.argv)>4 else tmp
            for label,ids in [('four','cam0,cam1,cam2,cam3'),('lidars','lidar0,lidar1'),('single','cam0'),('inertial','imu0')]:
                folder=target/label
                folder.mkdir(parents=True)
                clip=tmp/(label+'.sbin')
                call('clip',path,'--channels',ids,'--output',clip)
                subprocess.run([sys.argv[3],'--view',clip,folder],timeout=45,check=True)
                assert (folder/'viewer.png').stat().st_size>4096
                print("PASS timeline visibility and seek",label)
        elif d==3 and len(sys.argv)>2:
            import csv
            with open(sys.argv[3],"x",encoding="utf8",newline="") as f:
                csvout=None
                for case,ids in [('imu',['imu0']),('four',['cam0','cam1','cam2','cam3']),('single',['lidar0']),('dual',['lidar0','lidar1']),('all',[])]:
                    for n in (1,2,4,6):
                        for repeat in (1,2):
                            row=dict(case=case,repeat=repeat,**json.loads(subprocess.check_output([sys.argv[2],path,str(n),*ids])))
                            if not csvout:
                                csvout=csv.DictWriter(f,fieldnames=list(row))
                                csvout.writeheader()
                            assert row['count']==dict(imu=397,four=160,single=20,dual=40,all=597)[case]
                            assert row['images']==(160 if case in ('four','all') else 0)
                            assert row['clouds']==dict(single=20,dual=40,all=40).get(case,0)
                            csvout.writerow(row)
        if d==0:raw=records
        for i,(name,k,meta,rows) in enumerate(records):
            assert [r[:4] for r in rows]==[r[:4] for r in raw[i][-1]]
            if name.startswith('cam') and d>=2:assert k==6 and meta['layout']['distance']==d-1,(name,k,stats)
            if name=='cam0' and d==1:assert k==6 and meta['layout']['mode']=='pixel_lossless'
            if name.startswith('lidar') and d>0:assert any(r[4]&96 for r in rows)
        if d>=2:
            j['compression']['allow_lossy_images']=False
            job.write_text(json.dumps(j))
            call('convert','--job',job,code=2)
            for r in [1,2]:
                result=tmp/f'{d}-{r}.sbin'
                call('clip',path,'--relative-ns','100000000','600000000','--output',result)
                for a,k,m,rows in decode(result.read_bytes()):
                    orig=dict((x[0],x) for n,_,_,rr in records if n==a for x in rr)
                    assert rows and all(orig[x[0]]==x for x in rows)
                    assert set(m.get('overrides',{})) <= {str(x[0]) for x in rows}
                path=result
        print('PASS',kind,d,'four camera lanes',stats['written'])
    result=call('compare','fixtures/trial.bag','--topic','/front/mono')
    assert abs(result['trials'][0]['ssim']-1)<1e-10
    assert result['trials'][0]['orb']['inlier_pct'] is None
    assert result['trials'][0]['exact_pixels'] and len(result['trials'])==4
