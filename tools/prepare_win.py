"""Fetch pinned MSVC release dependencies under build/deps with Python 3.12 + zstandard."""
from pathlib import Path
import hashlib
import json
import subprocess
import tarfile
import zipfile
import zstandard

root = Path(__file__).resolve().parents[1]
deps = root / "build/deps"
lock = json.loads((root / "tools/windows-lock.json").read_bytes())
for name, info in lock.items():
    dest = deps / name
    dest.parent.mkdir(parents=True, exist_ok=True)
    if not dest.exists():
        subprocess.run(["curl.exe", "-fL", "--retry", "2", info["url"], "-o", dest], check=True)
    with dest.open("rb") as stream:
        if hashlib.file_digest(stream,"sha256").hexdigest() != info["sha256"]:
            raise ValueError(f"wrong checksum for {name}")
    if name.endswith(".conda"):
        with zipfile.ZipFile(dest) as package:
            member = next(v for v in package.namelist() if v.startswith("pkg-"))
            with package.open(member) as data, zstandard.ZstdDecompressor().stream_reader(data) as raw:
                with tarfile.open(mode="r|", fileobj=raw) as archive:
                    archive.extractall(deps,filter="data")
    if name.endswith(".7z"):
        qt = deps / "6.8.1/msvc2022_64"
        qt.mkdir(parents=True,exist_ok=True)
        subprocess.run(["tar", "-xf", dest, "-C", qt], check=True)

