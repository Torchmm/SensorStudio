"""Sparse 4 GiB + one frame. Exercise all CRCs and both index offsets without a large fixture."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"tools"))
from slambin import H,D,R,T,F,crc,seal,MAGIC,END,align,CH,CD,CH_MAGIC
import zlib

N=17
size=256<<20
meta=json.dumps(dict(clock_id="test",source_encoding="raw",source_type="cloud",time_source="record",
    source_topic="test",layout=dict(width=size,height=1,point_step=1,row_step=size,
                                   big_endian=False,fields=[["i",0,2,1]],is_dense=True))).encode()
shared=align(64+128+len(meta))
zeros=bytes(1<<20)
crc_all=0
for i in range(N*256):
    crc_all=zlib.crc32(zeros,crc_all)
    if i==255:
        crc_frame=crc_all
for minor in (1,2):
    data=shared+(CH.size+N*CD.size if minor==2 else 0)
    source=data+N*size
    local=source+64*N
    global_index=local+24*N
    table=b""
    if minor==2:
        entries=b"".join(CD.pack(i,i,i,1,data+i*size,size,crc_frame,0) for i in range(N))
        table=seal(CH.pack(CH_MAGIC,10**9,64<<20,N,N*size,crc(entries),0))+entries
    rows=b"".join(R.pack(i,i,0,i,data+i*size,size,5,crc_frame,0) for i in range(N))
    times=b"".join(T.pack(i,0,i if minor==2 else 0,i) for i in range(N))
    directory=D.pack(b"pc",3,0,N,192,len(meta),shared,N*size,source,local,N,crc(meta),crc_all,crc(rows),crc(times))
    header=seal(H.pack(MAGIC,1,minor,64,0,1,64,128,global_index,N,crc(directory),0))
    tail=seal(F.pack(END,global_index+len(times)+24,crc(times),0))
    with tempfile.TemporaryDirectory() as tmp:
        path=Path(tmp)/"offsets.sbin"
        with path.open("wb") as f:
            if os.name=="nt":
                import ctypes,msvcrt
                handle=ctypes.c_void_p(msvcrt.get_osfhandle(f.fileno()))
                n=ctypes.c_ulong()
                if not ctypes.windll.kernel32.DeviceIoControl(handle,0x900c4,None,0,None,0,ctypes.byref(n),None):
                    raise ctypes.WinError()
            f.write(header+directory+meta)
            f.seek(shared)
            f.write(table)
            f.seek(source)
            f.write(rows+times+times+tail)
        subprocess.run([sys.argv[1],"verify",path,"--full"],check=True,timeout=300)
        print("PASS A15 version",minor,"bytes",path.stat().st_size,"last frame",data+16*size,"source index",source)
