"""SlamBin 1.1/1.2 reference for SensorStudio's small, trusted fixtures only."""
import argparse, re, json, struct, zlib
from pathlib import Path
from struct import Struct
H=Struct('<8sHHIIIQQQQII')
D=Struct('<32sII8Q4I8x')
R=Struct('<QqqqQQIIQ')
T=Struct('<qIIQ')
CH=Struct('<8sQQQQII')
CD=Struct('<qqQQQQII')
CH_MAGIC=b'SBCHUNK\0'
F=Struct('<8sQII')
IMU=Struct('<q6d')
POINT=Struct('<IfffBBB')
MAGIC=b'SLAMBIN\0'
END=b'SBINEND\0'
crc=zlib.crc32
def require(ok,msg):
    if not ok: raise ValueError(msg)
def seal(b):return b[:-4]+struct.pack('<I',crc(b[:-4]))
def align(n):return (n+7)&~7

def fixture(path,clip=False):
    from generate_fixtures import AnyReader, registry, B, T as topics, M, C
    names=['imu0','cam0','cam1','lidar0','lidar1']
    streams=[(name,kind,dict(source_topic=topic,source_type=typ,synthetic=True,
        clock_id='test_clock',time_source='header',source_encoding='ros1' if path.suffix=='.bag' else 'cdr'),[])
        for name,kind,topic,typ in zip(names,[1,2,2,3,4],topics,M)]
    seen=[0]*6
    # These fixtures have strictly increasing recorder time in physical order.
    with AnyReader([path],default_typestore=registry(path.suffix=='.bag')) as reader:
        for c,rt,raw in reader.messages():
            i=topics.index(c.topic)
            require(c.msgtype==M[i],'fixture type')
            n=seen[i]; seen[i]+=1
            if i==5: continue
            x=reader.deserialize(raw,c.msgtype)
            t=x.header.stamp.sec*10**9+x.header.stamp.nanosec
            if clip and not 500000000<=t-B<1000000000: continue
            _,_,meta,rows=streams[i]
            if hasattr(x.header,"seq"): meta.setdefault("overrides",{})[str(n)]={"ros_seq":x.header.seq}
            base=0
            layout=dict(frame_id=x.header.frame_id)
            if i==0:
                a=x.linear_acceleration; g=x.angular_velocity; q=x.orientation
                b=IMU.pack(t,a.x,a.y,a.z,g.x,g.y,g.z)
                layout.update(accel_unit='m/s^2',gyro_unit='rad/s',orientation_xyzw=[q.x,q.y,q.z,q.w],
                    orientation_covariance=x.orientation_covariance.tolist(),linear_acceleration_covariance=x.linear_acceleration_covariance.tolist(),
                    angular_velocity_covariance=x.angular_velocity_covariance.tolist())
            elif i==1:
                layout.update(codec='raw',encoding=x.encoding,width=x.width,height=x.height,step=x.step,big_endian=bool(x.is_bigendian))
                b=bytes(x.data)
            elif i==2:
                layout.update(codec='jpeg',format=x.format)
                b=bytes(x.data)
            elif i==3:
                layout.update(width=x.width,height=x.height,point_step=x.point_step,row_step=x.row_step,
                    big_endian=x.is_bigendian,is_dense=x.is_dense,fields=[[f.name,f.offset,f.datatype,f.count] for f in x.fields],
                    point_time=['time','ns','header'])
                b=bytes(x.data)
            else:
                base=x.timebase
                layout.update(point_num=x.point_num,lidar_id=x.lidar_id,rsvd=x.rsvd.tolist(),point_time=['offset_time','ns','timebase'])
                b=b''.join(POINT.pack(p.offset_time,p.x,p.y,p.z,p.reflectivity,p.tag,p.line) for p in x.points)
            require(meta.setdefault('layout',layout)==layout,'fixture layout changed')
            rows.append((n,t,t,rt,15 if i==4 else 7,base,b))
    require(seen==C,'only the supplied ROS fixtures are supported')
    return streams

def encode11(streams):
    buf=bytearray(H.size+len(streams)*D.size)
    def put(b):
        buf.extend(bytes(align(len(buf))-len(buf)))
        o=len(buf); buf.extend(b); return o
    glob=[]
    for slot,(name,kind,meta,rows) in enumerate(streams):
        m=json.dumps(meta,ensure_ascii=False,sort_keys=True,allow_nan=False,separators=(',',':')).encode()
        mo=put(m); data=b''.join(row[-1] for row in rows); do=pos=put(data)
        src=bytearray(); local=[]
        for j,(n,t,h,r,flags,base,b) in enumerate(rows):
            src.extend(R.pack(n,t,h,r,pos,len(b),flags,crc(b),base))
            pos+=len(b)
            local.append((t,name,n,T.pack(t,slot,0,j)))
        glob.extend(local)
        idx=b''.join(v[-1] for v in sorted(local))
        so=put(src); lo=put(idx)
        D.pack_into(buf,H.size+slot*D.size,name.encode(),kind,0,len(rows),mo,len(m),do,len(data),so,lo,len(local),
            crc(m),crc(data),crc(src),crc(idx))
    gi=b''.join(v[-1] for v in sorted(glob)); go=put(gi)
    dl=D.size*len(streams)
    buf[:H.size]=seal(H.pack(MAGIC,1,1,H.size,0,len(streams),H.size,dl,go,len(glob),crc(buf[H.size:H.size+dl]),0))
    return bytes(buf)+seal(F.pack(END,len(buf)+F.size,crc(gi),0))

def encode12(streams, span_ns=10**9, max_bytes=64 << 20):
    """Independent reference encoder for small trusted interoperability fixtures."""
    dl = D.size * len(streams)
    buf = bytearray(H.size + dl)

    def put(data):
        buf.extend(bytes(align(len(buf)) - len(buf)))
        start = len(buf)
        buf.extend(data)
        return start

    metas, order = [], []
    for slot, (name, kind, meta, rows) in enumerate(streams):
        m = json.dumps(meta, ensure_ascii=False, allow_nan=False, separators=(',', ':')).encode()
        metas.append((put(m), m))
        order.extend((t, name, ordinal, slot, j, row[-1])
                     for j, row in enumerate(rows) for ordinal, t in [row[:2]])
    require(order and span_ns > 0 and max_bytes > 0, 'empty output or invalid chunk size')
    blocks, refs = [], {}
    for i, (t, name, ordinal, slot, j, data) in enumerate(sorted(order)):
        if not blocks or t - blocks[-1][0] >= span_ns or len(blocks[-1][3]) + len(data) > max_bytes:
            blocks.append([t, t, i, bytearray(), 0])
        block = blocks[-1]
        refs[slot, j] = (len(blocks)-1, len(block[3]))
        block[1] = t
        block[3].extend(data)
        block[4] += 1
    shared = put(bytes(CH.size + len(blocks) * CD.size))
    offsets = []
    for i, (first, last, start, data, count) in enumerate(blocks):
        offsets.append(len(buf))
        CD.pack_into(buf, shared+CH.size+i*CD.size, first, last, start, count,
                     len(buf), len(data), crc(data), 0)
        buf.extend(data)
    data_start = offsets[0]
    buf[shared:shared+CH.size] = seal(CH.pack(CH_MAGIC, span_ns, max_bytes, len(blocks),
                                             len(buf)-data_start, crc(buf[shared+CH.size:data_start]), 0))
    glob = []
    for slot, (name, kind, meta, rows) in enumerate(streams):
        mo, m = metas[slot]
        src, local, size, checksum = bytearray(), [], 0, 0
        for j, (ordinal, t, h, r, flags, base, data) in enumerate(rows):
            block, offset = refs[slot, j]
            src.extend(R.pack(ordinal, t, h, r, offsets[block]+offset, len(data), flags, crc(data), base))
            local.append((t, name, ordinal, T.pack(t, slot, block, j)))
            size += len(data)
            checksum = crc(data, checksum)
        glob.extend(local)
        idx = b''.join(x[-1] for x in sorted(local))
        so, lo = put(src), put(idx)
        D.pack_into(buf, H.size+slot*D.size, name.encode(), kind, 0, len(rows), mo, len(m),
                    shared, size, so, lo, len(rows), crc(m), checksum, crc(src), crc(idx))
    gi = b''.join(x[-1] for x in sorted(glob))
    go = put(gi)
    buf[:H.size] = seal(H.pack(MAGIC, 1, 2, H.size, 0, len(streams), H.size, dl,
                               go, len(glob), crc(buf[H.size:H.size+dl]), 0))
    return bytes(buf) + seal(F.pack(END, len(buf)+F.size, crc(gi), 0))


encode = encode12


def decode(b):
    require(len(b)>=H.size+F.size,'truncated')
    magic,major,minor,hs,flags,count,off,dl,go,gn,dc,hc=H.unpack_from(b)
    require((magic,major,hs,flags,off)==(MAGIC,1,64,0,64) and minor in (1,2),'header/version')
    require(hc==crc(b[:60]) and count and dl==D.size*count,'header CRC/count')
    end=len(b)-F.size
    fm,size,gc,fc=F.unpack_from(b,end)
    require((fm,size,fc)==(END,len(b),crc(b[end:-4])),'footer')
    cursor=H.size
    def take(o,l,c):
        nonlocal cursor
        require(o==align(cursor) and o+l<=end and not any(b[cursor:o]),'offset/padding')
        cursor=o+l
        section=b[o:cursor]
        require(crc(section)==c,'section CRC')
        return section
    directory=take(off,dl,dc)
    block_ids = {}
    if minor == 2:
        entries = list(D.iter_unpack(directory))
        metas = [json.loads(take(d[4], d[5], d[11])) for d in entries]
        shared = entries[0][6]
        require(all(d[6] == shared for d in entries), 'shared chunk directory')
        header = b[shared:shared+CH.size]
        require(len(header) == CH.size and align(cursor) == shared and not any(b[cursor:shared]), 'chunk header')
        magic, span, budget, blocks, size, tc, hc = CH.unpack(header)
        require(magic == CH_MAGIC and crc(header[:44]) == hc and span and budget and 0 < blocks <= gn, 'chunks')
        cursor = shared + CH.size
        table = take(cursor, CD.size*blocks, tc)
        require(go+gn*T.size == end and size == sum(d[7] for d in entries), 'chunk sizes')
        start = 0
        prev = None
        for i, (first, last, at, count, off, length, checksum, reserved) in enumerate(CD.iter_unpack(table)):
            require(at == start and count and at+count <= gn and not reserved and off == cursor, 'chunk range')
            require(0 <= last-first < span and (length <= budget or count == 1), 'chunk limits')
            cursor += length
            require(cursor <= go and crc(b[off:cursor]) == checksum, 'chunk CRC')
            pos = off
            for j in range(at, at+count):
                t, slot, block, row = T.unpack_from(b, go+j*T.size)
                require(slot < len(entries) and row < entries[slot][3] and block == i, 'chunk reference')
                source = entries[slot][8] + row*R.size
                require(source+R.size <= go, 'source offset')
                _, stamp, _, _, addr, n, *_ = R.unpack_from(b, source)
                require(t == stamp and addr == pos and pos+n <= cursor, 'physical record order')
                if j == at:
                    require(first == t and (prev is None or t-prev[0] >= span or prev[1]+n > budget), 'split')
                if j+1 == at+count:
                    require(t == last, 'chunk end')
                require((slot, row) not in block_ids, 'duplicate reference')
                block_ids[slot, row] = i
                pos += n
            require(pos == cursor, 'chunk coverage')
            start += count
            prev = first, length
        require(start == gn, 'global coverage')
    glob=[]; streams=[]; names=set()
    for slot,entry in enumerate(D.iter_unpack(directory)):
        raw,k,flags,n,mo,ml,do,dl,so,lo,ln,mc,dc,sc,lc=entry
        name=raw.rstrip(b'\0').decode()
        require(re.fullmatch(r"[A-Za-z][A-Za-z0-9_]{0,30}",name) and name.lower() not in names and b'\0' not in name.encode() and len(name.encode())<32,'channel ID')
        names.add(name.lower())
        require(k in (1,2,3,4,6) and not flags and n==ln and not any(directory[(slot+1)*128-8:(slot+1)*128]),'entry')
        if minor == 1:
            meta=json.loads(take(mo,ml,mc).decode())
            take(do,dl,dc)
        else:
            meta=metas[slot]
        src=take(so,n*R.size,sc); idx=take(lo,ln*T.size,lc)
        pos=do; prev=-1; rows=[]; local=[]; checksum=0
        for j,(ordinal,t,h,r,o,l,v,c,base) in enumerate(R.iter_unpack(src)):
            require(ordinal>prev and (minor==2 or o==pos) and pos+l<=do+dl,'ordinal/span')
            require(v&1 and v<128 and not v&16 and (v&2 or not h) and (v&4 or not r) and bool(v&8)==(k==4) and (k==4 or not base),'flags')
            payload=b[o:o+l]; prev=ordinal; pos+=l
            checksum=crc(payload,checksum)
            require(crc(payload)==c,'payload CRC')
            a=meta['layout'].copy()
            a.update(meta.get('overrides',{}).get(str(ordinal),{}))
            if k==1:require(l==56 and IMU.unpack(payload)[0]==t,'IMU')
            if k==2 and a['codec']=='raw':require(l==a['height']*a['step'],'image')
            if k==2 and a['codec']=='nv12':
                width,height,y,uv=(a[key] for key in ('width','height','stride_y','stride_uv'))
                require(a['encoding']=='nv12' and width>0 and height>0 and
                        not (width%2 or height%2) and min(y,uv)>=width and
                        l==height*y+(height//2)*uv,'NV12')
            if k==6:require(a['codec']=='jxl' and payload.startswith((b'\xff\x0a',b'\0\0\0\x0cJXL ')),'JXL')
            require((v&96)==0 or ((v&96)==96 and k in (3,4)),'codec flags')
            if k==3 and not v&32:require(l==a['height']*a['row_step'] and a['point_step']*a['width']<=a['row_step'],'cloud')
            if k==4 and not v&32:require(l==19*a['point_num'],'Livox')
            rows.append((ordinal,t,h,r,v,base,payload))
            block = block_ids.get((slot,j), -1) if minor == 2 else 0
            require(block >= 0,'missing source reference')
            local.append((t,name,ordinal,T.pack(t,slot,block,j)))
        require(checksum == dc,'sensor payload CRC')
        require(pos==do+dl and idx==b''.join(x[-1] for x in sorted(local)),'local index')
        glob.extend(local); streams.append((name,k,meta,rows))
    gi=take(go,gn*T.size,gc)
    require(cursor==end and gi==b''.join(x[-1] for x in sorted(glob)),'global index')
    return streams

if __name__=='__main__':
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument('mode',choices=['build','verify'])
    ap.add_argument('file',type=Path)
    ap.add_argument('--source',type=Path,help='compare against trial.bag or trial_db3')
    ap.add_argument('--clip',action='store_true')
    args=ap.parse_args()
    if (args.clip or args.mode=='build') and not args.source:ap.error('--source required')
    expected=fixture(args.source,args.clip) if args.source else None
    if args.mode=='build':
        packed=encode(expected)
        require(decode(packed)==expected,'round trip')
        with args.file.open('xb') as out:out.write(packed)
    result=decode(args.file.read_bytes())
    if expected:
        by_id={x[0]:x for x in result}
        require(len(expected)==len(result),'stream count')
        for name,k,m,rows in expected:
            _,kind,meta,actual=by_id[name]
            require(kind==k and actual==rows and all(meta.get(key)==v for key,v in m.items()),name)
    print(args.file,'OK', {name:len(rows) for name,k,m,rows in result},sum(len(x[-1]) for x in result))
