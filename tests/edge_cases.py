"""No ROS installation required. Manufacture faults only in the temporary directory."""
import json
import sqlite3
import struct
import subprocess
import sys
import tempfile
import zlib
from contextlib import closing
from pathlib import Path

exe=Path(sys.argv[1]).resolve()
sys.path.insert(0,str(Path("tools").resolve()))
from slambin import decode

def run(*args,code=0):
    p=subprocess.run([exe,*args],capture_output=True,encoding="utf8",timeout=30)
    assert p.returncode==code,(args,p.returncode,p.stdout,p.stderr)
    return json.loads(p.stderr if code else p.stdout)

def cloud(stride=13,cut=False):
    b=bytearray()
    def put(fmt,*xs):
        b.extend(bytes((-len(b))%struct.calcsize(">"+fmt[0])))
        b.extend(struct.pack(">"+fmt,*xs))
    def text(s):
        put("I",len(s)+1)
        b.extend(s.encode()+b"\0")
    put("iI",-1,999999999)
    text("roof")
    put("III",2,2,2)
    text("xy")
    put("IB",1,7)
    put("I",2)
    text("time")
    put("IB",9,6)
    put("I",1)
    put("B",1)
    raw=b"".join(b"".join(struct.pack(">BffI",128,i,-i,i*10) for i in pair)+b"pad" for pair in [(1,2),(3,4)])
    put("III",stride,29,len(raw))
    b.extend(raw)
    put("B",1)
    return bytes(4)+bytes(b[:-2] if cut else b)

def livox(endian, last):
    # Two 19-byte points, a nonzero CDR alignment byte and near-limit timebase.
    encapsulation = bytes([0, int(endian == "<"), 0, 0])
    header = struct.pack(endian+"iII4sQIB3sI", 1, 2, 4, b"imu\0", 2**63-11, 2, 7, bytes(3), 2)
    def point(offset):
        return struct.pack(endian+"IfffBBB", offset, 1.5, -2, 3, 4, 5, 6)
    return encapsulation + header + point(1) + b"X" + point(last)

def put32(b,off,v):
    struct.pack_into("<I",b,off,v)
def crc(b,off,size):
    return zlib.crc32(b[off:off+size])

with tempfile.TemporaryDirectory() as tmp:
    root=Path(tmp)
    db=root/"test.db3"
    with closing(sqlite3.connect(db)) as con:
        con.executescript("""create table topics(id integer,name text,type text,serialization_format text);
        create table messages(id integer,topic_id integer,timestamp integer,data blob);
        insert into topics values(7,'/pc','sensor_msgs/msg/PointCloud2','cdr');""")
        for i,blob in enumerate([cloud(),cloud(12),cloud(cut=True)]):
            con.execute("insert into messages values(?,7,?,?)",(i,5-i,blob))
        con.execute("create table message_definitions(topic_type text,encoded_message_definition text)")
        with closing(sqlite3.connect("file:fixtures/trial_db3/trial_db3.db3?mode=ro", uri=True)) as source:
            con.executemany("insert into message_definitions values(?,?)",
                            source.execute("select topic_type,encoded_message_definition from message_definitions"))
        con.execute("insert into topics values(8,'/solid','livox_ros_driver2/msg/CustomMsg','cdr')")
        for i, blob in enumerate([livox("<",10), livox(">",10), livox("<",11),
                                  livox(">",11), livox("<",10)[:-1]]):
            con.execute("insert into messages values(?,8,?,?)",(i+10,i,blob))
        con.commit()
    for row in ("0", "1"):
        points=run("preview",db,"--topic","/solid","--ordinal",row)["points"]
        assert len(points)==2 and points[1]["offset_time"]==10 and points[1]["x"]==1.5
    for row in ("2", "3", "4"):
        bad=run("preview",db,"--topic","/solid","--ordinal",row,code=4)
        assert bad["topic"]=="/solid" and bad["ordinal"]==row
    print("PASS Livox CDR padding, both endiannesses, maximum time, overflow and truncation")
    p=run("preview",db,"--topic","/pc")
    assert p["header_ns"]=="-1" and p["record_ns"]=="5"
    assert p["points"]==[dict(xy=[i,-i],time=i*10) for i in range(1,5)]
    for row in ["1","2"]:
        err=run("preview",db,"--topic","/pc","--ordinal",row,code=4)
        assert err["topic"]=="/pc" and err["ordinal"]==row
    print("PASS A04 big-endian CDR and 2x2 organized cloud, unaligned fields, count, padding, span and truncation")

    src=Path("fixtures/trial_db3").resolve()
    plan=json.loads(Path("examples/export.json").read_bytes())
    dest=root/"new.sbin"
    job=root/"spec.json"
    mapping=root/"map.yaml"
    plan.update(source=str(src),mapping=str(mapping),output=str(dest))
    template=run("validate-map",src,"--save-map",mapping)
    job.write_text(json.dumps(plan),encoding="utf8")
    run("convert","--job",job,"--relative-ns","0","9223372036854775807",code=2)
    assert not dest.exists()
    template["channels"][0]["clock_id"]="other"
    mapping.write_text(json.dumps(template))
    run("convert","--job",job,code=2)
    template["channels"][0]["clock_id"]="source"
    mapping.write_text(json.dumps(template))
    run("convert","--job",job)
    content=dest.read_bytes()
    run("convert","--job",job,code=5)
    assert dest.read_bytes()==content and not list(root.glob("*.part"))
    assert len(decode(content))==5
    print("PASS A05 overflow and clock conflict, S05 existing output")
    sample=root/"bad.sbin"
    def reject(data):
        sample.write_bytes(data)
        return run("verify",sample,"--full",code=7)
    reject(content[:-1])
    for off in [8,64,struct.unpack_from("<Q",content,64+64)[0]]:
        b=bytearray(content)
        b[off]^=1
        reject(b)
    b=bytearray(content)
    struct.pack_into("<Q",b,64+64,2**64-1)
    put32(b,56,crc(b,64,128*5))
    put32(b,60,crc(b,0,60))
    assert "bounds" in reject(b)["reason"]
    b=bytearray(content)
    b[64+108]^=1
    put32(b,56,crc(b,64,128*5))
    put32(b,60,crc(b,0,60))
    assert "payload CRC mismatch" in reject(b)["reason"]
    print("PASS section CRC mismatch with intact record payload and checksums")
    b=bytearray(content)
    g=struct.unpack_from("<Q",b,40)[0]
    b[g:g+48]=b[g+24:g+48]+b[g:g+24]
    put32(b,len(b)-8,zlib.crc32(b[g:-24]))
    put32(b,len(b)-4,zlib.crc32(b[-24:-4]))
    assert "order" in reject(b)["reason"]
    print("PASS A15 corruption cases including CRC-resealed index inversion")
