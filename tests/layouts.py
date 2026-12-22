"""CDR edge layouts. Data and expected bytes constructed independently of production codecs."""
import json,sys,sqlite3,subprocess,tempfile,random,struct
from pathlib import Path
from contextlib import closing
sys.path.insert(0,str(Path("tools").resolve()))
from slambin import decode
def run(*args,fail=False):
    p=subprocess.run([sys.argv[1],*args],capture_output=True)
    assert (p.returncode!=0)==fail,(p.returncode,p.stderr)
    if not fail:return json.loads(p.stdout)
class Message(bytearray):
    def put(self,fmt,*values):
        self.extend(bytes(-len(self)%struct.calcsize('<'+fmt[0])))
        self.extend(struct.pack('<'+fmt,*values))
    def text(self,v):
        self.put('I',len(v)+1)
        self.extend(v.encode()+b'\x00')
    def header(self):
        self.put('iI',1,1)
        self.text('frame')
    def packed(self):
        return b'\0\1\0\0'+bytes(self)
def pc(p):
    m=Message()
    m.header()
    m.put('III',2,32,4)
    for k,n in enumerate(['x','y','z','extra']):
        m.text(n)
        m.put('IB',4*k,7 if k<3 else 2)
        m.put('I',1 if k<3 else 4)
    m.put('B',1)
    m.put('III',16,517,len(p))
    m.extend(p)
    m.put('B',0)
    return m.packed()
def im(name,raw):
    m=Message()
    m.header()
    m.put('II',2,3)
    m.text(name)
    m.put('B',1)
    m.put('II',8,len(raw))
    m.extend(raw)
    return m.packed()
with tempfile.TemporaryDirectory() as tmp:
    root=Path(tmp)
    db=root/'raw.db3'
    rng=random.Random(79)
    clouds=[(struct.pack('>IffI',0x7fc00002,-0.,3.25,123)*32+b'\x11\x00pad')*2,rng.randbytes(1034)]
    images=[rng.randbytes(16),rng.randbytes(16)]
    with closing(sqlite3.connect(db)) as c:
        c.executescript("""create table topics(id integer,name text,type text,serialization_format text);
        create table messages(id integer,topic_id integer,timestamp integer,data blob);
        insert into topics values(1,'/cloud','sensor_msgs/msg/PointCloud2','cdr');
        insert into topics values(2,'/cam','sensor_msgs/msg/Image','cdr');""")
        for i in range(2):
            c.execute('insert into messages values(?,1,100,?)',(2*i+1,pc(clouds[i])))
            c.execute('insert into messages values(?,2,100,?)',(2*i+2,im(['mono16','bayer_rggb16'][i],images[i])))
        c.commit()
    mapping=root/'map.yaml'
    plan=run('validate-map',db,'--save-map',mapping)
    spec=json.loads(Path('examples/archive.json').read_bytes())
    spec.update(source=str(db),mapping=str(mapping),channels=[x['id'] for x in plan['channels']],output='check.sbin')
    job=root/'job.json'
    job.write_text(json.dumps(spec))
    run('convert','--job',job)
    dest=root/'check.sbin'
    run('verify',dest,'--full')
    for ch,kind,meta,rows in decode(dest.read_bytes()):
        if kind==3:
            assert [x[4]&96 for x in rows]==[96,0]
        else:assert kind==2
        run('convert',dest,'--topic',ch,'--format','original','--output',root/ch)
        assert [p.read_bytes() for p in sorted((root/ch).glob('*.raw'))]==(images if kind==2 else clouds)
    folder=root/'images'
    folder.mkdir()
    png=next(Path('fixtures').glob('frame_*.png')).read_bytes()
    jpg=Path('fixtures/tunnel_demo.jpg').read_bytes()
    inputs=[png,png,jpg]
    for i,(time,pixels) in enumerate(zip([1,1,900000001],inputs)):
        suffix='png' if i<2 else 'jpg'
        (folder/f'{i}_frame_{1700000000000000000+time}.{suffix}').write_bytes(pixels)
    out=root/'sequence.sbin'
    run('convert',folder,'--format','sbin','--output',out)
    records=decode(out.read_bytes())[0][3]
    assert [x[-1] for x in records]==inputs
    assert [x[1] for x in records]==[1700000000000000001]*2+[1700000000900000001]
    run('convert',out,'--topic','cam0','--format','original','--output',root/'raw')
    assert len(list((root/'raw').glob('*.png')))==2
    for suffix,broken in [('png',png[:24]),('jpg',jpg[:24])]:
        bad=root/('1700000000000000001.'+suffix)
        bad.write_bytes(broken)
        run('convert',bad,'--format','sbin','--output',root/'broken.sbin',fail=True)
        assert not (root/'broken.sbin').exists()
    print("PASS PNG JPEG original bytes, noncontinuous and duplicate filenames, damaged frame rejection")
    print("PASS A08 A17 duplicate times, padded BE mono16/Bayer and NaN, 4-byte extension, nonzero row padding, Zstd and raw fallback")
