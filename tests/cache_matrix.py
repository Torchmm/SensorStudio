"""S10: isolated file-cache pairs. No machine-wide purge or admin privileges."""
import argparse
import csv
import ctypes as ct
import json
import os
from pathlib import Path
import shutil
import sqlite3
import subprocess
import tempfile
from contextlib import closing
from statistics import median

def cold_copy(source, path):
    if os.name!="nt":
        shutil.copyfile(source, path)
        with path.open("rb") as fp:
            os.fsync(fp.fileno())
            os.posix_fadvise(fp.fileno(),0,0,os.POSIX_FADV_DONTNEED)
        return "fadvise"
    # Write a fresh file ID using unbuffered aligned I/O. No reads before Reader opens it.
    from ctypes import wintypes as w
    k=ct.WinDLL("kernel32",use_last_error=True)
    k.CreateFileW.restype=w.HANDLE
    k.CreateFileW.argtypes=[w.LPCWSTR,w.DWORD,w.DWORD,ct.c_void_p,w.DWORD,w.DWORD,w.HANDLE]
    k.WriteFile.argtypes=[w.HANDLE,ct.c_void_p,w.DWORD,ct.POINTER(w.DWORD),ct.c_void_p]
    k.CloseHandle.argtypes=[w.HANDLE]
    handle=k.CreateFileW(str(path),0x40000000,0,None,1,0xa0000080,None)
    if handle==ct.c_void_p(-1).value:
        raise ct.WinError(ct.get_last_error())
    try:
        block=1<<20
        buf=ct.create_string_buffer(block+65536)
        ptr=(ct.addressof(buf)+65535)&~65535
        with source.open("rb") as fp:
            while True:
                part=fp.read(block)
                if not part:break
                n=(len(part)+4095)&~4095
                ct.memmove(ptr,part,len(part))
                ct.memset(ptr+len(part),0,n-len(part))
                written=w.DWORD()
                if not k.WriteFile(handle,ptr,n,ct.byref(written),None) or written.value!=n:
                    raise ct.WinError(ct.get_last_error())
    finally:
        k.CloseHandle(handle)
    os.truncate(path,source.stat().st_size)
    return "unbuffered"

def call(*args):
    return json.loads(subprocess.check_output(args,timeout=600))

def dataset(tmp,cli,repeats,cameras=4):
    db=tmp/"capture.db3"
    shutil.copyfile("fixtures/trial_db3/trial_db3.db3",db)
    mapping=call(cli,"validate-map",db,"--mapping","examples/mapping.yaml")["channels"]
    with closing(sqlite3.connect(db)) as con:
        for i in range(2,cameras):
            src=2+i%2
            delta=100*i
            name="/copy/"+str(i)
            con.execute("insert into topics select id+?, ?,type,serialization_format,offered_qos_profiles,type_description_hash from topics where id=?",(delta,name,src))
            con.execute("insert into messages(topic_id,timestamp,data) select topic_id+?,timestamp,data from messages where topic_id=? order by id",(delta,src))
            extra=dict(mapping[src-1],id="cam"+str(i),topic=name)
            extra.pop("stream_key")
            mapping.append(extra)
        original=con.execute("select topic_id,timestamp,data from messages order by id").fetchall()
        for _ in range(repeats-1):
            con.executemany("insert into messages(topic_id,timestamp,data) values(?,?,?)",original)
        con.commit()
    (tmp/"map.yaml").write_text(json.dumps(dict(version=1,defaults={},channels=mapping)))
    result=tmp/"result.sbin"
    job=json.loads(Path("examples/export.json").read_bytes())
    job.update(source=db.name,mapping="map.yaml",channels=[x["id"] for x in mapping],output=result.name)
    config=tmp/"job.json"
    config.write_text(json.dumps(job))
    assert int(call(cli,"convert","--job",config)["written"])==(517+(cameras-2)*40)*repeats
    return result

def main():
    p=argparse.ArgumentParser()
    p.add_argument("cli",type=Path)
    p.add_argument("bench",type=Path)
    p.add_argument("output",type=Path)
    p.add_argument("--rounds",type=int,default=3)
    p.add_argument("--repeats",type=int,default=64)
    args=p.parse_args()
    groups={"imu":["imu0"],"lidar":["lidar0"],"dual":["lidar0","lidar1"],
            "four":["cam0","cam1","cam2","cam3"],"all":[]}
    rows=[]
    with tempfile.TemporaryDirectory() as temp:
        tmp=Path(temp)
        source=dataset(tmp,args.cli,args.repeats)
        print("dataset bytes",source.stat().st_size,"input repeats",args.repeats,flush=True)
        for case,channels in groups.items():
            for threads in (1,2,4,6):
                for i in range(args.rounds):
                    path=tmp/f"{case}-{threads}-{i}.sbin"
                    method=cold_copy(source,path)
                    for condition in ("cold","warm"):
                        if condition=="warm":
                            with path.open("rb") as fp:
                                while fp.read(1<<20):pass
                        row=call(args.bench,path,str(threads),*channels)
                        row.update(case=case,trial=i+1,cache=condition,method=method)
                        for metric,prefix,count in [("imu","imu",397),("images","cam",40),("clouds","lidar",20)]:
                            selected=sum(n.startswith(prefix) for n in (channels or groups["imu"]+groups["dual"]+groups["four"]))
                            assert row[metric]==selected*args.repeats*count,row
                        assert row["count"]==row["imu"]+row["images"]+row["clouds"]
                        assert row["end_to_end_ms"]>=row["ms"]>0
                        rows.append(row)
                    path.unlink()
            for condition in ("cold","warm"):
                rates=[round(median(r["records_s"] for r in rows if (r["case"],r["workers"],r["cache"])==(case,k,condition))) for k in (1,2,4,6)]
                print(case,condition,"records/s at 1/2/4/6 workers",rates,flush=True)
    with args.output.open("x",newline="") as stream:
        writer=csv.DictWriter(stream,fieldnames=sorted(rows[0]))
        writer.writeheader()
        writer.writerows(rows)
    print("PASS S10",len(rows),"measurements")
if __name__=="__main__":
    main()
