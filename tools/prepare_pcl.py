"""Optional upstream headers for the Windows PCL data adapters. No system installation."""
from pathlib import Path
import hashlib,subprocess,zipfile,tarfile,zstandard
root=Path(__file__).resolve().parents[1]/'build'
root.mkdir(exist_ok=True)
p=root/'pcl.conda'
if not p.exists():
    subprocess.run(['curl.exe','-fL','https://conda.anaconda.org/conda-forge/win-64/pcl-1.15.1-headless_hdfad353_17.conda','-o',p],check=True)
if hashlib.sha256(p.read_bytes()).hexdigest()!='125ebecbde7bd592e2645a09018aae597cc63bdd1d628f8cf495c82672ebbdcb':raise ValueError("PCL checksum")
with zipfile.ZipFile(p) as z:
    for member in z.namelist():
        if not member.endswith('.tar.zst'):continue
        with z.open(member) as f,zstandard.ZstdDecompressor().stream_reader(f) as stream,tarfile.open(fileobj=stream,mode='r|') as tar:
            for m in tar:
                if m.isfile() and m.name.startswith(('Library/include/','info/licenses/')):
                    tar.extract(m,root/'pcl',filter='data')

