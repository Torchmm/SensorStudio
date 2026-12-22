"""Separate ROS writer. The C++ CLI supplies validated original records over a bounded pipe."""
import argparse
from contextlib import chdir
import hashlib
from importlib.metadata import version
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile
from rosbags.rosbag1 import Writer as Bag1, Reader as R1
from rosbags.rosbag2 import Writer as Bag2
from rosbags.typesys import Stores, get_typestore

def line(pipe):
    raw=pipe.readline(16<<20)
    if not raw.endswith(b'\n'):
        raise ValueError('truncated or oversized stream header')
    return json.loads(raw)

def update(stats,topic,stamp,data):
    # Readers may index by record time, even if the source has clock reversals.
    digest=hashlib.sha256(stamp.to_bytes(8,'little',signed=True))
    digest.update(data)
    record=stats.setdefault(topic,[0,0])
    record[0]+=1
    record[1]=(record[1]+int.from_bytes(digest.digest(),'big'))%(1<<256)

def write(args,pipe,path):
    lanes=line(pipe)['streams']
    old=lanes[0]['encoding']=='ros1'
    new=args.format=='ros1'
    cross=old!=new
    if cross and not args.accept_header_seq_change:
        raise ValueError('cross-generation change to Header.seq requires --accept-header-seq-change')
    store=get_typestore(Stores.ROS2_HUMBLE)
    losses=['connection metadata such as QoS, callerid and latching is not transferred']
    if cross:
        losses.append('Header.seq removed' if old else 'Header.seq initialized to zero')
    expected={}
    with (Bag1(path) if new else Bag2(path,version=9)) as writer:
        conns=[]
        for item in lanes:
            typ=item['type']
            if (item['encoding']=='ros1')!=old:
                raise ValueError('mixed encoding')
            if cross and typ not in {'sensor_msgs/msg/'+t for t in ['Image','CompressedImage','PointCloud2','Imu']}:
                raise ValueError('custom messages require same generation')
            if not cross and item['definition'] and item['hash']:
                kwargs={'msgdef':item['definition'],('md5sum' if new else 'rihs01'):item['hash']}
            elif typ.startswith('sensor_msgs/msg/'):
                kwargs={'typestore':get_typestore(Stores.ROS1_NOETIC) if new else store}
            else:
                raise ValueError('custom message definition and type hash required')
            conns.append(writer.add_connection(item['topic'],typ,**kwargs))
        count=0
        while True:
            entry=line(pipe)
            if 'end' in entry:
                if entry['end']!=count or not count:
                    raise ValueError('empty selection or truncated data')
                break
            size=entry['size']
            if not 0<size<=512<<20:
                raise ValueError('message size')
            data=pipe.read(size)
            if len(data)!=size:
                raise ValueError('incomplete message')
            stamp=entry['record']
            if new and not 0<=stamp<(1<<32)*10**9:
                raise ValueError('record outside ROS 1 sec range')
            conn=conns[entry['slot']]
            if cross:
                limit=((1<<32) if new else (1<<31))*10**9
                if not 0<=entry['header']<limit:
                    raise ValueError('unrepresentable header time')
                if not old and data[:2]!=b'\x00\x01':
                    raise ValueError('cross-generation conversion requires little-endian CDR')
                data=(store.ros1_to_cdr if old else store.cdr_to_ros1)(data,conn.msgtype)
            writer.write(conn,stamp,data)
            update(expected,conn.topic,stamp,data)
            count+=1
    actual={}
    if new:
        with R1(path) as reader:
            for conn,stamp,data in reader.messages():
                update(actual,conn.topic,stamp,data)
    else:
        for volume in path.glob('*.db3'):
            db=sqlite3.connect(volume.resolve().as_uri()+'?mode=ro',uri=True)
            try:
                for name,stamp,data in db.execute('SELECT name,timestamp,data FROM messages JOIN topics ON topic_id=topics.id ORDER BY messages.id'):
                    update(actual,name,stamp,data)
            finally:
                db.close()
    if expected!=actual:
        raise ValueError('round-trip payload or record timestamp mismatch')
    return dict(written=count,topics={k:v[0] for k,v in actual.items()},losses=losses,verified=True)

def main():
    p=argparse.ArgumentParser()
    p.add_argument('source')
    for key in ['exe','mapping','output','channels']:
        p.add_argument('--'+key,required=True)
    p.add_argument('--format',choices=['ros1','ros2'],required=True)
    p.add_argument('--relative-ns',nargs=2)
    p.add_argument('--accept-header-seq-change',action='store_true')
    a=p.parse_args()
    if version('rosbags')!='0.11.3':
        raise RuntimeError('install apps/adapters/requirements.txt')
    dest=Path(a.output).absolute()
    if dest.exists() or dest.is_symlink():
        raise FileExistsError(dest.name)
    if a.format=='ros1' and dest.suffix!='.bag':
        raise ValueError('ROS 1 requires a .bag file')
    cmd=[str(Path(a.exe).resolve()),'native-stream',a.source,'--mapping',a.mapping,'--channels',a.channels]
    if a.relative_ns:
        cmd+=['--relative-ns',*a.relative_ns]
    dest.parent.mkdir(parents=True,exist_ok=True)
    with tempfile.TemporaryDirectory(dir=dest.parent) as tmp:
        staged=Path(tmp)/('recording.bag' if a.format=='ros1' else 'recording')
        with subprocess.Popen(cmd,stdout=subprocess.PIPE,shell=False) as proc:
            try:
                # rosbags uses unescaped file: URIs. A local basename avoids interpreting parent # and %.
                with chdir(tmp):
                    report=write(a,proc.stdout,Path(staged.name))
                if proc.wait()!=0:
                    raise RuntimeError('input process failed')
            finally:
                if proc.poll() is None:
                    proc.terminate()
        if dest.exists() or dest.is_symlink():
            raise FileExistsError(dest.name)
        if staged.is_file() and os.name!='nt':
            os.link(staged,dest)
        else:
            staged.rename(dest)
    print(json.dumps(report))

if __name__=='__main__':
    try:
        main()
    except Exception as e:
        print(json.dumps({'stage':'ros-export','reason':str(e) or type(e).__name__}),file=sys.stderr)
        sys.exit(5)
