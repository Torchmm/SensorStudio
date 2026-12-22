"""Generate deterministic sensor values with real ROS serialization. Only writes a new directory."""
from pathlib import Path
import json, math, struct, sys, io
import numpy as np
from PIL import Image
from rosbags.rosbag1 import Writer as W1
from rosbags.rosbag2 import Writer as W2, StoragePlugin as SP
from rosbags.typesys import Stores, get_typestore, get_types_from_msg
from rosbags.highlevel import AnyReader

B=1700000000000000001
T=['/rig/imu_raw','/front/mono','/right/compressed','/roof/points','/solid/cloud','/trial/note']
M=['sensor_msgs/msg/'+s for s in ['Imu','Image','CompressedImage','PointCloud2']]+['livox_ros_driver2/msg/CustomMsg','std_msgs/msg/String']
C=[397,40,40,20,20,1]
P='livox_ros_driver2/msg/CustomPoint'
# Field layouts for the synthetic Livox fixture. Upstream schema links in the brief.
D1='uint32 offset_time\nfloat32 x\nfloat32 y\nfloat32 z\nuint8 reflectivity\nuint8 tag\nuint8 line\n'
D2='std_msgs/Header header\nuint64 timebase\nuint32 point_num\nuint8 lidar_id\nuint8[3] rsvd\nCustomPoint[] points\n'
def registry(one):
    s=get_typestore(Stores.ROS1_NOETIC if one else Stores.ROS2_HUMBLE)
    s.register({**get_types_from_msg(D1,P), **get_types_from_msg(D2,M[4])})
    return s
def imu(k):
    stamp=B+5000000*({40:39,80:78}.get(k,k))
    return [stamp,k/1000.,-0.25,9.81,0.125,0.,-k/2000.]
def records(s,one):
    cls=s.types
    vec=cls['geometry_msgs/msg/Vector3']
    PF=cls['sensor_msgs/msg/PointField']
    def u(data):return np.frombuffer(data,dtype=np.uint8).copy()
    def head(stamp,k,f):
        sec,nsec=divmod(stamp,10**9)
        return cls['std_msgs/msg/Header'](*([k] if one else []),cls['builtin_interfaces/msg/Time'](sec,nsec),f)
    for k in range(400):
        now=B+k*5000000
        if k not in (120,121,122):
            st,*v=imu(k)
            yield 0,now+1000000,cls[M[0]](head(st,k,'imu'),cls['geometry_msgs/msg/Quaternion'](0.,0.,0.,1.),np.zeros(9),vec(*v[3:]),np.zeros(9),vec(*v[:3]),np.zeros(9))
        if k%10==0:
            i=k//10
            img=picture(i)
            padded=b''.join(row.tobytes()+b'\x00\x00' for row in img)
            yield 1,now+1200000,cls[M[1]](head(now,i,'front'),24,32,'mono8',0,34,u(padded))
            data=io.BytesIO()
            Image.fromarray(img).save(data,format='JPEG',quality=92)
            yield 2,now+1300000,cls[M[2]](head(now,i,'right'),'jpeg',u(data.getvalue()))
        if k%20==0:
            i=k//20
            fields=[PF(n,o,t,1) for n,o,t in [('x',0,7),('y',4,7),('z',8,7),('intensity',12,7),('ring',16,4),('time',20,6)]]
            points=b''.join(struct.pack('<ffffH2xI',j+1.,-j,0.5,60.+j,j%2,j*1000000)+(b'PAD!' if j%2 else b'') for j in range(4))
            yield 3,now+1500000,cls[M[3]](head(now,i,'roof'),2,2,fields,False,24,52,u(points),True)
            lp=[cls[P](j*2000000,1.+j,0.,2.,100+j,16,j) for j in range(3)]
            yield 4,now+1600000,cls[M[4]](head(now,i,'solid'),now-10000,3,1,np.zeros(3,dtype=np.uint8),lp)
        if k==0: yield 5,now+1700000,cls[M[5]]('SensorStudio synthetic test')
def picture(i):
    return np.full((24,32),0 if i==10 else 255,dtype=np.uint8) if i in (10,11) else ((np.indices((24,32)).sum(0)*5+i)%256).astype('uint8')
def make(out):
    out.mkdir(parents=True,exist_ok=False)
    for name,kind in [('trial.bag',None),('trial_db3',SP.SQLITE3)]:
        one=kind is None;s=registry(one)
        with W1(out/name) if one else W2(out/name,version=9,storage_plugin=kind) as w:
            cons=[w.add_connection(n,m,typestore=s) for n,m in zip(T,M)]
            ser=s.serialize_ros1 if one else s.serialize_cdr
            for j,rt,msg in records(s,one):w.write(cons[j],rt,ser(msg,M[j]))
    valid=[imu(i) for i in range(400) if i not in (120,121,122)]
    (out/'imu.csv').write_text('timestamp_ns,ax,ay,az,gx,gy,gz\n'+''.join(','.join(map(str,r))+'\n' for r in valid),encoding='utf-8')
    (out/'imu_expected.bin').write_bytes(b''.join(struct.pack('<q6d',*r) for r in valid))
    (out/'xyzi.bin').write_bytes(b''.join(struct.pack('<ffff',*r) for r in [(0,0,0,10),(3,4,0,80),(-1,2,2,30),(math.nan,1,1,12)]))
    for i in (0,10,11): Image.fromarray(picture(i)).save(out/f'frame_{B+i*50000000}.png')
    (out/'expected.json').write_text(json.dumps(dict(synthetic=True,base_ns=str(B),messages=sum(C),topics=[dict(topic=n,normalized_type=m,count=c) for n,m,c in zip(T,M,C)],imu=dict(duplicate_adjacent=1,backward_adjacent=1,gap_gt_7_5ms=3,estimated_missing=6,maximum_interval_ns='20000000',bad_indices_zero_based=[40,41,80,81,120]),selected_output=dict(imu0=397,cam0=40,cam1=40,lidar0=20,lidar1=20),clip_500ms_1000ms=dict(imu0=97,cam0=10,cam1=10,lidar0=5,lidar1=5)),indent=2)+'\n',encoding='utf-8')
def verify(out):
    for name in ('trial.bag','trial_db3'):
        one=name.endswith('.bag');s=registry(one)
        ser=s.serialize_ros1 if one else s.serialize_cdr
        with AnyReader([out/name],default_typestore=s) as r:
            assert len(r.connections)==6
            seen=[0]*6
            for (con,rt,data),(j,t,msg) in zip(r.messages(),records(s,one),strict=True):
                assert (con.topic,con.msgtype,rt)==(T[j],M[j],t)
                assert bytes(data)==bytes(ser(msg,M[j]))
                obj=r.deserialize(data,con.msgtype)
                if j==3:assert obj.row_step==52 and len(obj.data)==104
                if j==4:assert obj.points[2].offset_time==4000000
                seen[j]+=1
            assert seen==C
        print(name,seen,sum(seen),'OK')
if __name__=='__main__':
    if not __debug__: raise RuntimeError('Do not run with -O.')
    path=Path(sys.argv[1]) if len(sys.argv)>1 else Path(__file__).resolve().parents[1]/'fixtures'
    if len(sys.argv)>1:make(path)
    verify(path)
