"""Opt-in storage test. Repeat a real scan stream across temporary ROS 2 volumes.
No new acquisition timestamps. Physical and logical byte counts are reported separately.
"""
import argparse
import ctypes as ct
import json
import mmap
import os
from pathlib import Path
import shutil
import sqlite3
import struct
import subprocess
import sys
import tempfile
import time
from contextlib import closing

sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"tools"))
from slambin import H,D,R

def scan(data):
    for i in range(H.unpack_from(data)[5]):
        ch=D.unpack_from(data,64+128*i)
        if ch[1]==4:
            return ch
    raise ValueError("supply original Livox rows")

def as_cdr(stamp,payload,frame_id):
    # Repackage the original, packed Livox point bytes without re-quantizing XYZ.
    assert len(payload)%19==0
    b=bytearray(b"\x00\x01\x00\x00")
    def integer(v):
        b.extend(bytes((-len(b))%4))
        b.extend(struct.pack("<I",v))
    def text(v):
        raw=v.encode()+b"\0"
        integer(len(raw))
        b.extend(raw)
    integer(stamp//10**9)
    integer(stamp%10**9)
    text(frame_id)
    integer(1)
    integer(len(payload)//19)
    integer(7)
    for name,off,kind in [("offset_time",0,6),("x",4,7),("y",8,7),("z",12,7),
                           ("reflectivity",16,2),("tag",17,2),("line",18,2)]:
        text(name)
        integer(off)
        b.append(kind)
        integer(1)
    b.append(0)
    integer(19)
    integer(len(payload))
    integer(len(payload))
    b.extend(payload)
    b.append(0)
    return bytes(b)

def make_volume(path,data):
    ch=scan(data)
    _,_,_,count,m,ml,_,_,rows,*_=ch
    frame=json.loads(data[m:m+ml])["layout"]["frame_id"]
    with closing(sqlite3.connect(path)) as con:
        con.executescript("""
        create table topics(id integer primary key,name text,type text,serialization_format text,offered_qos_profiles text,type_description_hash text);
        insert into topics values(1,'/capture/points','sensor_msgs/msg/PointCloud2','cdr','','');
        create table messages(id integer primary key, topic_id integer,timestamp integer,data blob);
        """)
        for i in range(count):
            _,stamp,h,record,pos,n,flags,_,base=R.unpack_from(data,rows+i*64)
            assert flags==15 and stamp==h
            con.execute("insert into messages values(?,1,?,?)",(i+1,record,as_cdr(h,data[pos:pos+n],frame)))
        con.commit()
    return count, rows

def run(*args, max_mib=0):
    started=time.monotonic()
    with subprocess.Popen([str(x) for x in args],stdout=subprocess.PIPE,stderr=subprocess.PIPE) as p:
        try:
            out,err=p.communicate(timeout=4800)
        except subprocess.TimeoutExpired:
            p.kill()
            p.wait()
            raise
        if p.returncode:
            raise RuntimeError(err.decode(errors="replace"))
        log={"step":args[1],"seconds":round(time.monotonic()-started,3)}
        if os.name=="nt":
            class Memory(ct.Structure):
                _fields_=[("cb",ct.c_ulong),("faults",ct.c_ulong),("peak",ct.c_size_t),("rest",ct.c_size_t*7)]
            info=Memory()
            info.cb=ct.sizeof(info)
            assert ct.windll.psapi.GetProcessMemoryInfo(ct.c_void_p(int(p._handle)),ct.byref(info),info.cb)
            log["peak_rss_bytes"]=info.peak
        print(json.dumps(log),flush=True)
        if max_mib:
            assert log["peak_rss_bytes"]<max_mib*(1<<20),("working set exceeded",max_mib,log)
        return json.loads(out) if out.strip() else None

def exercise(args,tmp,data):
    base=tmp/"0.db3"
    count,rows=make_volume(base,data)
    size=base.stat().st_size
    def free(minimum):
        if shutil.disk_usage(tmp).free<minimum+(20<<30):
            raise RuntimeError("insufficient free storage for temporary test")
    free((3*args.physical+1)*size)
    files=[base]
    for i in range(1,args.logical):
        dest=tmp/f"{i}.db3"
        if i<args.physical:
            free(size)
            shutil.copyfile(base,dest)
        else:
            os.link(files[i%args.physical],dest)
        files.append(dest)
    print("volumes",args.physical,args.logical,"bytes",size*args.physical,size*args.logical,
          "rows per volume",count,flush=True)
    def record(i):
        return R.unpack_from(data,rows+64*i)
    stamps=[record(i)[1] for i in range(count)]
    minimum=min(stamps)
    for volumes,clip in [(args.physical,False),(args.logical,True)]:
        config=tmp/"metadata.yaml"
        config.write_text(json.dumps({"rosbag2_bagfile_information":{"storage_identifier":"sqlite3",
            "relative_file_paths":[p.name for p in files[:volumes]]}}))
        info=run(args.cli,"inspect",config)
        assert int(info["topics"][0]["count"])==count*volumes
        plan=tmp/"map.yaml"
        run(args.cli,"validate-map",config,"--save-map",plan)
        job=json.loads(Path("examples/export.json").read_bytes())
        job.update(source=str(config),output=str(tmp/"result.sbin"),mapping=plan.name,channels=["lidar0"])
        if clip:
            job["range"]={"mode":"relative_ns","start":"0","end_exclusive":"1000000000"}
        path=tmp/"job.json"
        path.write_text(json.dumps(job))
        selected=[i for i,t in enumerate(stamps) if not clip or t-minimum<10**9]
        free(size*2*(1 if clip else volumes))
        result=run(args.cli,"convert","--job",path,max_mib=args.max_mib)
        assert int(result["written"])==volumes*len(selected)
        dest=tmp/"result.sbin"
        run(args.cli,"verify",dest,"--full",max_mib=args.max_mib)
        with dest.open("rb") as stream,mmap.mmap(stream.fileno(),0,access=mmap.ACCESS_READ) as generated:
            ch=D.unpack_from(generated,64)
            assert ch[1]==3 and ch[3]==volumes*len(selected)
            for i in range(ch[3]):
                ordinal,t,h,r,off,n,*_=R.unpack_from(generated,ch[8]+64*i)
                original=selected[i%len(selected)]
                _,ot,oh,orr,op,on,*_=record(original)
                assert (ordinal,t,h,r,n)==(count*(i//len(selected))+original,ot,oh,orr,on)
                assert generated[off:off+n]==data[op:op+on]
        print("PASS",volumes,"volumes",len(selected)*volumes,"rows, source bytes, ordinals and stamps",
              "output bytes",dest.stat().st_size,flush=True)
        dest.unlink()
        plan.unlink()

if __name__=="__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("cli",type=Path)
    parser.add_argument("recording",type=Path)
    parser.add_argument("--physical",type=int,default=1)
    parser.add_argument("--logical",type=int,default=1)
    parser.add_argument("--max-mib",type=int,default=0)
    a=parser.parse_args()
    assert 1<=a.physical<=a.logical
    with tempfile.TemporaryDirectory() as folder,a.recording.open("rb") as f,mmap.mmap(f.fileno(),0,access=mmap.ACCESS_READ) as data:
        exercise(a,Path(folder),data)
