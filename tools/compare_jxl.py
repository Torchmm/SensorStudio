"""Compare independent JPEG XL encodings of one JPEG or a local JPEG sequence.
No uploads or source edits. Metrics describe this image only, not SLAM accuracy.
"""
from pathlib import Path
import argparse, json, io, time
import imagecodecs as ic
import numpy as np
from PIL import Image
import cv2

def gray(a):
    return cv2.cvtColor(a,cv2.COLOR_RGB2GRAY) if a.ndim==3 else a
def features(a):
    return cv2.ORB_create(nfeatures=1000).detectAndCompute(gray(a),None)
def metrics(a,b,left):
    x=gray(a).astype('f8'); y=gray(b).astype('f8')
    def blur(t):return cv2.GaussianBlur(t,(11,11),1.5)
    u,v=blur(x),blur(y)
    ss=((2*u*v+6.5025)*(2*(blur(x*y)-u*v)+58.5225))/((u*u+v*v+6.5025)*(blur(x*x)+blur(y*y)-u*u-v*v+58.5225))
    mse=np.mean((x-y)**2)
    k1,d1=left;k2,d2=features(b)
    matches=[] if d1 is None or d2 is None else cv2.BFMatcher(cv2.NORM_HAMMING,crossCheck=True).match(d1,d2)
    inliers=sum(np.linalg.norm(np.subtract(k1[m.queryIdx].pt,k2[m.trainIdx].pt))<=2 for m in matches)
    return dict(psnr=round(float(10*np.log10(255**2/mse)),2) if mse else None,ssim=round(float(ss.mean()),5),
        orb=len(k2),matches=len(matches),inliers=int(inliers),inlier_pct=round(100*inliers/len(matches),2) if matches else None)

def test(p,previews=None):
    b=p.read_bytes()
    with Image.open(io.BytesIO(b)) as img:
        if img.format!='JPEG' or img.mode not in ('L','RGB'):raise ValueError('expected L/RGB JPEG')
        a=np.asarray(img)
    left=features(a);result=[]
    for d in [None,0,1,2,3]:
        t=time.perf_counter()
        if d is None:packed=b
        elif d==0:packed=ic.jpegxl_encode_jpeg(b,numthreads=1)
        else:packed=ic.jpegxl_encode(a,lossless=False,distance=d,effort=5,numthreads=1)
        ms=time.perf_counter()
        if d is None:back=a
        elif d==0:
            restored=ic.jpegxl_decode_jpeg(packed,numthreads=1)
            if restored!=b:raise ValueError('JPEG byte mismatch')
            back=np.asarray(Image.open(io.BytesIO(restored)))
        else:back=ic.jpegxl_decode(packed,numthreads=1)
        end=time.perf_counter()
        if back.shape!=a.shape:raise ValueError('shape mismatch')
        result.append(dict(distance=d,size=len(packed),encode_ms=round((ms-t)*1000,2) if d!=None else None,
            decode_ms=round((end-ms)*1000,2) if d!=None else None,**metrics(a,back,left)))
        if previews and d is not None:
            (previews/f'd{d}.jxl').write_bytes(packed)
            if d:Image.fromarray(back).save(previews/f'd{d}.webp',lossless=True)
    return dict(name=p.name,width=a.shape[1],height=a.shape[0],results=result)

if __name__=='__main__':
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument('source',type=Path)
    ap.add_argument('report',type=Path)
    ap.add_argument('--limit',type=int,default=10)
    ap.add_argument('--previews',type=Path,help='new folder, single input only')
    args=ap.parse_args()
    files=[args.source] if args.source.is_file() else sorted(p for p in args.source.iterdir() if p.suffix.lower() in ('.jpg','.jpeg'))
    if args.limit<=0 or not files or (args.previews and len(files)!=1):ap.error('invalid selection')
    if args.previews:args.previews.mkdir(exist_ok=False)
    cv2.setNumThreads(1)
    results=[]
    for f in files[:args.limit]:
        try:results.append(test(f,args.previews))
        except Exception as e:results.append(dict(name=f.name,error=str(e)))
    with args.report.open('x',encoding='utf8') as out:
        json.dump(results,out,ensure_ascii=False,indent=2,allow_nan=False)
    if any('error' in v for v in results):raise SystemExit('Some images failed, see report')
    print('OK',len(results),'independent images')
