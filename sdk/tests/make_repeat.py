"""Generate a 1 s CPU benchmark, repeating one artificial JXL image. No dependency."""
from pathlib import Path
import sys, struct, json, zlib
H=struct.Struct('<8sHHIIIQQQQII')
D=struct.Struct('<32sII8Q4I8x')
R=struct.Struct('<QqqqQQIIQ')
T=struct.Struct('<qIIQ')
F=struct.Struct('<8sQII')
crc=zlib.crc32
def seal(b):return b[:-4]+struct.pack('<I',crc(b[:-4]))
def encode(streams):
    buf=bytearray(H.size+len(streams)*D.size)
    def put(b):
        buf.extend(bytes((-len(buf))%8))
        o=len(buf);buf.extend(b);return o
    glob=[]
    for slot,(name,meta,rows) in enumerate(streams):
        m=json.dumps(meta).encode()
        mo=put(m);data=b''.join(row[-1] for row in rows);do=pos=put(data)
        src=bytearray();local=[]
        for j,(t,b) in enumerate(rows):
            src.extend(R.pack(j,t,t,t,pos,len(b),7,crc(b),0));pos+=len(b)
            local.append((t,name,j,T.pack(t,slot,0,j)))
        glob.extend(local)
        idx=b''.join(v[-1] for v in sorted(local))
        so=put(src);lo=put(idx)
        D.pack_into(buf,H.size+slot*D.size,name.encode(),6,0,len(rows),mo,len(m),do,len(data),so,lo,len(local),
            crc(m),crc(data),crc(src),crc(idx))
    gi=b''.join(v[-1] for v in sorted(glob));go=put(gi)
    dl=D.size*len(streams)
    buf[:H.size]=seal(H.pack(b'SLAMBIN\0',1,1,H.size,0,len(streams),H.size,dl,go,len(glob),crc(buf[H.size:H.size+dl]),0))
    return bytes(buf)+seal(F.pack(b'SBINEND\0',len(buf)+F.size,crc(gi),0))
if __name__=='__main__':
    image=(Path(__file__).resolve().parents[1]/'fixtures/d2.jxl').read_bytes()
    streams=[]
    for k in range(4):
        name=f'cam{k}'
        meta=dict(source_topic=name,source_type='synthetic',source_encoding='file',clock_id='test_clock',time_source='header',
            original_layout=dict(codec='jpeg',format='jpeg'),layout=dict(codec='jxl',mode='lossy',width=1250,height=703,
            encoding='rgb8',distance=2,frame_id=name))
        streams.append((name,meta,[(j*10**9//30,image) for j in range(30)]))
    with open(sys.argv[1],'xb') as out:out.write(encode(streams))
