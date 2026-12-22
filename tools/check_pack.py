"""Offline package checks. Needs only Python 3.10+ standard library."""
import csv, json, struct, sqlite3, math, hashlib, statistics
from pathlib import Path
root=Path(__file__).resolve().parents[1]
f=root/'fixtures'
if not __debug__:raise RuntimeError('Run without -O.')
for s in (root/'SHA256SUMS').read_text(encoding='utf8').splitlines():
    h,p=s.split('  ',1)
    assert hashlib.sha256((root/p).read_bytes()).hexdigest()==h,p
a=json.loads((f/'expected.json').read_text(encoding='utf8'))
assert (f/'trial.bag').read_bytes().startswith(b'#ROSBAG V2.0\n')
db=next(f.glob('trial_db3/*.db3'))
with sqlite3.connect(db.as_uri()+'?mode=ro&immutable=1',uri=True) as c:
    d=dict(c.execute('select t.name, count(m.id) from topics t left join messages m on m.topic_id=t.id group by t.name'))
assert d=={r['topic']:r['count'] for r in a['topics']}
with (f/'imu.csv').open(encoding='utf-8') as inp:rows=list(csv.reader(inp))[1:]
assert b''.join(struct.pack('<q6d',int(r[0]),*map(float,r[1:])) for r in rows)==(f/'imu_expected.bin').read_bytes()
ts=[int(r[0]) for r in rows]
B=int(a['base_ns'])
assert ts[0]==B and len(ts)==397
def quality(times):
    ds=[y-x for x,y in zip(times,times[1:])]
    p=statistics.median_low([v for v in ds if v>0])
    gaps=[x for x in ds if x*2>3*p]
    return (ds.count(0),sum(x<0 for x in ds),len(gaps),sum(math.floor(x/p+0.5)-1 for x in gaps),max(ds),[i+1 for i,x in enumerate(ds) if x<=0 or 2*x>3*p])
assert quality(ts)==(1,1,3,6,20000000,a['imu']['bad_indices_zero_based'])
assert sum(B+500000000<=x<B+1000000000 for x in ts)==a['clip_500ms_1000ms']['imu0']==97
assert sum(a['selected_output'].values())==517 and sum(a['clip_500ms_1000ms'].values())==127
p=list(struct.iter_unpack('<ffff',(f/'xyzi.bin').read_bytes()))
assert len(p)==4 and sum(not math.isfinite(math.hypot(*v[:3])) for v in p)==1
for name in ('clip','export'):
    j=json.loads((root/f'examples/{name}.json').read_text(encoding='utf8'))
    assert j['channels']==list(a['selected_output']) and (root/'examples'/j['source']).is_dir()
print('OK · checksums, containers, SQLite counts, IMU values, defects, XYZI, jobs and clip bounds')

from slambin import decode, H, D, F, T, crc, seal
full=(f/'reference.sbin').read_bytes()
streams=decode(full)
clip=decode((f/'reference_clip.sbin').read_bytes())
for src,key in ((streams,'selected_output'),(clip,'clip_500ms_1000ms')):
    assert {s[0]:len(s[3]) for s in src}==a[key]
assert b''.join(row[-1] for row in streams[0][3])==(f/'imu_expected.bin').read_bytes()
for s,j in zip(streams,clip,strict=True):
    assert s[:3]==j[:3] and [r for r in s[3] if B+500000000<=r[1]<B+1000000000]==j[3]
assert clip[0][3][0][0]==100
assert struct.unpack_from('<ffffH2xI',streams[3][3][0][-1],52)==(3,-2,0.5,62,0,2000000)
assert streams[4][3][0][5]==B-10000 and struct.unpack_from('<I',streams[4][3][0][-1],38)[0]==4000000
def reject(b):
    try:decode(b)
    except ValueError:return
    raise AssertionError('corruption accepted')
reject(full[:-1])
def flip(pos):
    b=bytearray(full); b[pos]^=1; return b
reject(flip(D.unpack_from(full,64)[6]))
b=flip(8); b[:64]=seal(b[:64]); reject(b)
b=bytearray(full)
struct.pack_into('<Q',b,64+64,2**64-1)
struct.pack_into('<I',b,56,crc(b[64:64+5*128]))
b[:64]=seal(b[:64]); reject(b)
b=bytearray(full); go=H.unpack_from(b)[8]
b[go:go+48]=b[go+24:go+48]+b[go:go+24]
struct.pack_into('<I',b,len(b)-8,crc(b[go:-24]))
b[-24:]=seal(b[-24:]); reject(b)
print('OK · SlamBin full + clip, original ordinals, IMU bytes, cloud fields, 5 rejection tests')
for name in ['archive','compact']:
    packed=decode((f/f'reference_{name}.sbin').read_bytes())
    assert len(packed)==5
    for s,t in zip(streams,packed,strict=True):
        assert s[0]==t[0] and [r[:4] for r in s[-1]]==[r[:4] for r in t[-1]]
        if t[1] in (3,4): assert any((r[4]&96)==96 for r in t[-1])
    assert packed[0]==streams[0] and packed[1][1]==6
    assert packed[1][2]['layout']['mode']==('pixel_lossless' if name=='archive' else 'lossy')
    if name=='archive':assert packed[2]==streams[2]
    else:assert packed[2][1]==6
for job in ['export','clip','archive','balanced','compact']:
    config=json.loads((root/f'examples/{job}.json').read_text())
    assert config['format']=='slambin.v1.1' and config['compression']['imu']['codec']=='raw'
print('OK · archive + compact headers, JXL modes, point flags, IMU bytes, jobs')
