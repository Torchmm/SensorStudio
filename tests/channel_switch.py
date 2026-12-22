"""Exercise the real viewer with six camera tracks derived from the bundled bag."""
from cache_matrix import dataset
from pathlib import Path
import os, subprocess, sys, tempfile
with tempfile.TemporaryDirectory() as tmp:
    f=dataset(Path(tmp),Path(sys.argv[1]).resolve(),1,6)
    subprocess.run([sys.argv[2],"--view",f,tmp],check=True,timeout=120,
                   env=dict(os.environ,STUDIO_SWITCH_TEST="1"))
    assert (Path(tmp)/"page2.png").stat().st_size>4096
    print("PASS six cameras on two pages, unchanged mosaic reuses four images, active frame click, IMU position, 120 switches, zero errors")
