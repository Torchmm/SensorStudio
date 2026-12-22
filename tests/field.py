"""Cross-check an original Header-time IMU/JPEG/Livox ROS1 recording without loading the bag."""
import json,mmap,sys,struct,time,subprocess
from pathlib import Path
from rosbags.rosbag1 import Reader
sys.path.insert(0,str(Path("tools").resolve()))
from slambin import H,D,R

job=Path(sys.argv[1])
bag=Path(json.loads(job.read_bytes())['source'])
dest=Path(sys.argv[2])
exe=Path(sys.argv[3])
sdk=Path(sys.argv[4])
def run(command,*args):
    start=time.perf_counter()
    result=subprocess.run([command,*args],capture_output=True,timeout=900)
    if result.returncode:
        raise RuntimeError(result.stderr.decode(errors='replace'))
    print(command.stem,args[0] if command==exe else 'SDK',round(time.perf_counter()-start,3),'sec',flush=True)
    return result.stdout
info=json.loads(run(exe,'inspect',bag))
print('source bytes',bag.stat().st_size,[(t['normalized_type'],t['count']) for t in info['topics']])
print('mapped channels',len(json.loads(run(exe,'validate-map',bag,'--mapping',job.parent/'live.yaml'))['channels']))
if not dest.exists():
    print('written',json.loads(run(exe,'convert','--job',job,'--output',dest))['written'])
print('bytes',dest.stat().st_size,run(exe,'verify',dest,'--full').decode())
print(run(sdk/'sbin_ordered.exe',dest,'4').decode())
print(run(sdk/'sbin_bench.exe',dest,'4','imu0').decode())
print(run(sdk/'sbin_bench.exe',dest,'4').decode())
start=time.perf_counter()
with dest.open('rb') as f,mmap.mmap(f.fileno(),0,access=mmap.ACCESS_READ) as data, Reader(bag) as reader:
    channels={}
    for slot in range(H.unpack_from(data)[5]):
        name,kind,_,rows,m,ml,_,_,src,*_=D.unpack_from(data,64+128*slot)
        topic=json.loads(data[m:m+ml])['source_topic']
        channels[topic]=[kind,rows,src,0]
    # Reorder each connection index to physical bag order, independent of Header.
    for entries in reader.indexes.values():
        entries.sort(key=lambda e:(e.chunk_pos,e.offset))
    for c,record,raw in reader.messages():
        if c.topic not in channels:continue
        kind,count,src,i=channels[c.topic]
        ordinal,t,h,r,offset,n,flags,_,base=R.unpack_from(data,src+64*i)
        _,sec,ns,frame=struct.unpack_from('<IIII',raw)
        assert ordinal==i and r==record and t==h==sec*10**9+ns and flags&7==7
        body=raw[16+frame:]
        if kind==1:
            expected=struct.pack('<q',t)+body[200:224]+body[104:128]
        elif kind==2:
            expected=body[8+int.from_bytes(body[:4],'little'):]
        else:
            assert kind==4 and flags&8 and base==int.from_bytes(body[:8],'little')
            expected=body[20:]
        assert data[offset:offset+n]==expected,(kind,i)
        channels[c.topic][-1]+=1
    assert all(n==i for _,n,_,i in channels.values())
    print('PASS independent source payloads, header and record stamps, source ordinals, Livox timebase',sum(v[-1] for v in channels.values()),round(time.perf_counter()-start,3),'sec')
