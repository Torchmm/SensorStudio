"""Exercise the Windows guide against an isolated copy of the package fixtures."""
import os, shutil, subprocess, sys, tempfile
from pathlib import Path
pkg=Path(sys.argv[1]).resolve()
commands=Path("docs/GUIDE.md").read_text(encoding="utf8").splitlines()
with tempfile.TemporaryDirectory(prefix="传感器 工具 ") as d:
    root=Path(d)
    for sub in ["examples","fixtures"]:
        shutil.copytree(pkg/sub,root/sub)
    import hashlib, stat
    files=[p for p in (root/"fixtures").rglob("*") if p.is_file()]
    def digest():
        return [hashlib.sha256(p.read_bytes()).hexdigest() for p in files]
    baseline=digest()
    for p in files:p.chmod(stat.S_IREAD)
    env=dict(os.environ,PATH=os.environ['SystemRoot']+'\\System32')
    for line in commands:
        if not line.startswith('& $cli '):
            continue
        args=line.split()[2:]
        result=subprocess.run([pkg/'bin/sensorstudio.exe',*args],env=env,cwd=d,capture_output=True,timeout=60)
        assert not result.returncode,(line,result.stderr.decode(errors="replace"))
        print("PASS",line)
    assert (root/'out/merged.sbin').is_file()
    assert baseline==digest()
    for p in files:p.chmod(stat.S_IREAD|stat.S_IWRITE)
    print("PASS read-only fixture copies, SHA-256 unchanged, isolated PATH")

