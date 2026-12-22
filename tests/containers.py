"""Exercise physical order, volume-local IDs and reconstruction in temporary copies."""
import bz2
import json
import shutil
import sqlite3
import struct
import subprocess
import sys
import tempfile
from contextlib import closing
from pathlib import Path

sys.path.insert(0,str(Path("tools").resolve()))
from accept_product import compare, fixtures, root

exe=Path(sys.argv[1]).resolve()
def run(*args):
    return json.loads(subprocess.check_output([exe,*args],timeout=30))

def export(path,ros1):
    job=json.loads((root/"examples/export.json").read_bytes())
    out=tmp/(path.name+".sbin")
    job.update(source=str(path),mapping=str(root/"examples/mapping.yaml"),output=str(out))
    config=tmp/"job.json"
    config.write_text(json.dumps(job))
    run("convert","--job",config)
    assert compare(out,False,ros1)==517

def pack(blob):
    return struct.pack("<I",len(blob))+blob

with tempfile.TemporaryDirectory() as work:
    tmp=Path(work)
    bag=(fixtures/"trial.bag").read_bytes()
    prefix=bytearray(bag[:4109])
    pos=prefix.index(b"index_pos=")+len(b"index_pos=")
    prefix[pos:pos+8]=bytes(8)
    # Keep physical data and connections, drop indexes as in an unsealed recording.
    begin=4109+4+struct.unpack_from("<I",bag,4109)[0]
    n=struct.unpack_from("<I",bag,begin)[0]
    raw=bag[begin+4:begin+4+n]
    codecs={"none":lambda b:b,"bz2":bz2.compress}
    try:
        import lz4.frame
        codecs["lz4"]=lz4.frame.compress
    except ImportError:
        print("SKIP LZ4 test generator missing")
    for codec,compress in codecs.items():
        h=pack(b"op=\x05")+pack(b"compression="+codec.encode())+pack(b"size="+struct.pack("<I",n))
        source=tmp/(codec+".bag")
        source.write_bytes(prefix+pack(h)+pack(compress(raw)))
        export(source,True)
        print("PASS unindexed",codec)

    folder=tmp/"分 卷"
    folder.mkdir()
    for part,name in enumerate(["a","b"]):
        path=folder/(name+".db3")
        shutil.copyfile(fixtures/"trial_db3/trial_db3.db3",path)
        with closing(sqlite3.connect(path)) as db:
            db.execute("delete from messages where id "+(">260" if part==0 else "<=260"))
            if part:
                db.execute("update topics set id=id+100")
                db.execute("update messages set topic_id=topic_id+100")
            db.commit()
    (folder/"metadata.yaml").write_text("rosbag2_bagfile_information:\n  storage_identifier: sqlite3\n  relative_file_paths: [a.db3, b.db3]\n")
    export(folder,False)
    print("PASS split SQLite3 manifest and local topic IDs")
    # Record timestamps reversed within one stream must not reverse source rows.
    path=folder/"a.db3"
    with closing(sqlite3.connect(path)) as db:
        db.execute("update messages set timestamp=-id")
        db.commit()
    first=run("preview",path,"--topic","/rig/imu_raw","--ordinal","0")
    last=run("preview",path,"--topic","/rig/imu_raw","--ordinal","last")
    assert int(first["record_ns"])>int(last["record_ns"])
    assert int(first["header_ns"])<int(last["header_ns"])
    print("PASS SQLite3 source order independent of record time")

