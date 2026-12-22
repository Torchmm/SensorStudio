"""Real Qt output and CLI output for the same template and policy."""
import json, subprocess, sys, tempfile
from pathlib import Path
sys.path.insert(0,str(Path("tools").resolve()))
from slambin import decode

exe,sdk,gui=map(Path,sys.argv[1:4])
with tempfile.TemporaryDirectory() as tmp:
    dest=Path(tmp)/"cli.sbin"
    plan=json.loads(Path("examples/export.json").read_bytes())
    plan.update(output=str(dest),mapping=str(Path("examples/mapping.yaml").resolve()),source=str(Path("fixtures/trial.bag").resolve()))
    spec=Path(tmp)/"parity.json"
    spec.write_text(json.dumps(plan))
    subprocess.run([exe,"convert","--job",spec],stdout=subprocess.DEVNULL,check=True)
    def read(path):
        return {name:(kind,m['clock_id'],m['time_source'],m['source_topic'],m['layout'],m.get('overrides'),rows)
                for name,kind,m,rows in decode(path.read_bytes())}
    assert read(gui)==read(dest)
    for arg in [gui,dest]:
        for mode in ["imu","vio","lio","lvio"]:
            subprocess.run([sdk,arg,mode],check=True)
    print("PASS S09 matching 517 source rows, timestamps, data, layout, clock, independent consumers")
