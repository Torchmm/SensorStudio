"""SlamBin 1.2 reference for the included 32x24 mono fixtures, not arbitrary files."""
import argparse, io, random
from pathlib import Path
import imagecodecs as ic
import numpy as np
import zstandard as zs
from PIL import Image
from slambin import decode, encode, require, D, R, H, crc

def rearrange(data,a,reverse=False):
    # Each row's trailing padding stays at the end of that row.
    if 'point_num' in a:
        n,w,h,stride=a['point_num'],19,1,a['point_num']*19
    else:
        n,w,h,stride=(a[k] for k in ('width','point_step','height','row_step'))
    require(len(data)==stride*h and n*w<=stride,'point layout')
    out=bytearray()
    for y in range(h):
        line=data[y*stride:(y+1)*stride]
        pixels=np.frombuffer(line,dtype='u1',count=n*w)
        out.extend(pixels.reshape((w,n) if reverse else (n,w)).T.tobytes())
        out.extend(line[n*w:])
    return bytes(out)

def pixels(b,a):
    if a['codec']=='raw':
        require(a['encoding']=='mono8','fixture mono8')
        arr=np.frombuffer(b,'u1').reshape(a['height'],a['step'])
        require(not arr[:,a['width']:].any(),'nonzero padding must be preserved separately')
        return arr[:,:a['width']].copy()
    with Image.open(io.BytesIO(b)) as im:
        require(im.mode=='L' and im.size==(32,24),'fixture grayscale JPEG')
        return np.asarray(im)

def make(src,distance,level):
    for name,k,m,rows in src:
        meta=m.copy(); out=[]
        if k==2:
            a=m['layout']
            reversible=not distance and a['codec']=='jpeg'
            mode='jpeg_restore' if reversible else ('lossy' if distance else 'pixel_lossless')
            for r in rows:
                b=r[-1]
                if reversible:
                    z=ic.jpegxl_encode_jpeg(b,numthreads=1)
                    require(ic.jpegxl_decode_jpeg(z,numthreads=1)==b,'JPEG bytes')
                else:
                    z=ic.jpegxl_encode(pixels(b,a),distance=distance,lossless=not distance,effort=5,numthreads=1)
                out.append((*r[:-1],z))
            if sum(len(t[-1]) for t in out)>=sum(len(t[-1]) for t in rows):
                print(name,'no size gain, retaining original channel')
                yield name,k,m,rows
                continue
            k=6
            meta.update(original_layout=a,layout=dict(codec='jxl',mode=mode,width=32,height=24,encoding='mono8',
                frame_id=a['frame_id'],distance=distance,zero_row_padding=a['codec']=='raw' and not distance))
        elif k in (3,4):
            encoder=zs.ZstdCompressor(level=level)
            for r in rows:
                z=encoder.compress(rearrange(r[-1],m['layout']))
                out.append((*r[:4],r[4]|96,r[5],z) if len(z)<len(r[-1]) else r)
        else:out=rows
        yield name,k,meta,out

def read_direct(file,slot,j):
    # Seek using only the directory and one source-index row.
    file.seek(H.size+slot*D.size)
    d=D.unpack(file.read(D.size))
    require(j<d[3],'row')
    file.seek(d[8]+j*R.size)
    ordinal,t,_,_,off,n,_,checksum,_=R.unpack(file.read(R.size))
    file.seek(off)
    b=file.read(n)
    require(len(b)==n and crc(b)==checksum,'record')
    return ordinal,t,b

def validate(src,file):
    dst=decode(file.read())
    for slot,((name,k,m,rows),(name2,k2,m2,out)) in enumerate(zip(src,dst,strict=True)):
        require(name==name2 and (k2==k or (k==2 and k2==6)),'channel')
        require(len(rows)==len(out),'count')
        a=m['layout']; layout=m2['layout']; err=0
        require((m2.get('original_layout') if k2==6 else layout)==a,'layout')
        order=list(range(len(out)));random.Random(42).shuffle(order)
        for j in order:
            r,s=rows[j],out[j]
            n,t,b=read_direct(file,slot,j)
            require((n,t,b)==(r[0],r[1],s[-1]) and r[:4]==s[:4] and r[5]==s[5] and r[4]==(s[4]&15),'record mapping')
            if k2==6:
                mode=layout['mode']
                if mode=='jpeg_restore':
                    require(ic.jpegxl_decode_jpeg(b,numthreads=1)==r[-1],'restore JPEG')
                else:
                    require(mode in ('pixel_lossless','lossy'),'JXL mode')
                    src_pixels=pixels(r[-1],a)
                    x=ic.jpegxl_decode(b,numthreads=1)
                    require(x.shape==src_pixels.shape and x.dtype==src_pixels.dtype,'dimensions')
                    if mode=='pixel_lossless':
                        require(np.array_equal(src_pixels,x),'lossless pixels')
                        if a['codec']=='raw':
                            require(np.pad(x,((0,0),(0,a['step']-a['width']))).tobytes()==r[-1],'raw padding')
                    err+=np.abs(x.astype(float)-src_pixels).mean()
            else:
                if s[4]&96:
                    require(zs.frame_content_size(b)==len(r[-1]),'cloud length')
                    b=rearrange(zs.ZstdDecompressor().decompress(b,max_output_size=len(r[-1])),a,True)
                require(r[-1]==b,'lossless payload')
        print(name,len(out),'random seeks',sum(len(r[-1]) for r in rows),'->',sum(len(r[-1]) for r in out),
              'bytes',layout.get('mode',''),('MAE %.3f'%(err/len(out))) if k2==6 else '')
    return dst

if __name__=='__main__':
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument('file',type=Path)
    ap.add_argument('--check',action='store_true')
    ap.add_argument('--distance',type=float,default=0,choices=[0,1,1.5,2,3])
    ap.add_argument('--level',type=int,choices=range(1,10),default=3)
    opt=ap.parse_args()
    src=decode((Path(__file__).resolve().parents[1]/'fixtures/reference.sbin').read_bytes())
    if not opt.check:
        data=encode(list(make(src,opt.distance,opt.level)))
        validate(src,io.BytesIO(data))
        with opt.file.open('xb') as w:w.write(data)
    else:
        with opt.file.open('rb') as f:validate(src,f)
    print('OK',opt.file.stat().st_size,'bytes')
