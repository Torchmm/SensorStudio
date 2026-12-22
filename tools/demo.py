"""Generate new M2 outputs and read them with standalone SDK processes. No overwrite."""
import argparse
import os
import json
from pathlib import Path
import subprocess
from accept_product import compare, root

parser=argparse.ArgumentParser()
parser.add_argument("bin",type=Path,help="folder with sensorstudio, sbin_replay and sbin_ordered")
parser.add_argument("consumer",type=Path,help="independent offline_consumer executable")
parser.add_argument("dest",type=Path,help="new outputs folder")
args=parser.parse_args()
dest=args.dest.resolve()
dest.mkdir(exist_ok=True,parents=True)
cli=args.bin/"sensorstudio"
for key, name in [("ros1","trial.bag"),("ros2","trial_db3")]:
    src=root/"fixtures"/name
    subprocess.run([cli,"inspect",src,"--json",dest/(key+".json")],check=True,capture_output=True)
    for mode in ["export","clip"]:
        stem=key+"_"+mode
        out=dest/(stem+".sbin")
        job=dest/(stem+".json")
        spec=json.loads((root/"examples"/(mode+".json")).read_bytes())
    
        spec.update(source=os.path.relpath(src,dest),mapping=os.path.relpath(root/"examples/mapping.yaml",dest),output=out.name)
        with job.open("x",encoding="utf-8") as f:
            json.dump(spec,f,indent=2,ensure_ascii=False)
        subprocess.run([cli,"convert","--job",job],check=True)
        subprocess.run([cli,"verify",out,"--full"],check=True)
        subprocess.run([args.bin/"sbin_replay",out,"--verify"],check=True)
        subprocess.run([args.bin/"sbin_ordered",out,"4","imu0","cam0","lidar0"],check=True)
        subprocess.run([args.consumer,out,"clip" if mode=="clip" else "lvio"],check=True)
        print("PASS",stem,compare(out,mode=="clip",key=="ros1"),flush=True)

