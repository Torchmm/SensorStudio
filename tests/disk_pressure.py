"""Windows-only A10. Creates an already full, disposable FAT16 fixed VHD offline.
No host drive letters, formatting operations, filesystem quotas or global cache changes.
"""
import argparse
from pathlib import Path
import struct
import hashlib
import json
import os
import shutil
import subprocess
import tempfile
import time
import uuid


def make_disk(path, token):
    # 32 MiB fixed image, MBR and one FAT16 partition, 2 KiB clusters.
    sectors, start = 65536, 2048
    total = sectors-start
    size = sectors*512
    image = bytearray(size)
    struct.pack_into("<B3sB3sII",image,446,0,b"\xfe\xff\xff",6,b"\xfe\xff\xff",start,total)
    struct.pack_into("<I",image,440,int(token,16))
    image[510:512]=b"\x55\xaa"
    volume=start*512
    image[volume:volume+11]=b"\xeb\x3c\x90MSDOS5.0"
    fat_sectors, root_entries, spc = 64, 512, 4
    tag=("SS"+token).encode().ljust(11)
    struct.pack_into("<HBHBHHBHHHII",image,volume+11,512,spc,1,2,root_entries,total,0xf8,
                     fat_sectors,63,255,start,0)
    struct.pack_into("<BBBI11s8s",image,volume+36,0x80,0,0x29,int(token,16),tag,b"FAT16   ")
    image[volume+510:volume+512]=b"\x55\xaa"
    clusters=(total-1-2*fat_sectors-root_entries//16)//spc
    assigned=clusters-16
    for copy in [0,1]:
        base=volume+512*(1+copy*fat_sectors)
        struct.pack_into("<HH",image,base,0xfff8,0xffff)
        struct.pack_into("<H",image,base+2*(assigned+2),0xffff)
        for c in range(2,assigned+2):
            struct.pack_into("<H",image,base+c*2,c+1 if c<assigned+1 else 0xffff)
    root=volume+(1+2*fat_sectors)*512
    struct.pack_into("<11sB",image,root,tag,8)
    struct.pack_into("<11sB14xHI",image,root+32,b"RESERVEDBIN",32,2,assigned*spc*512)
    folder=assigned+2
    struct.pack_into("<11sB14xHI",image,root+64,b"TESTOUT    ",16,folder,0)
    contents=root+root_entries*32+assigned*spc*512
    struct.pack_into("<11sB14xHI",image,contents,b".          ",16,folder,0)
    struct.pack_into("<11sB14xHI",image,contents+32,b"..         ",16,0,0)
    # Fixed VHD footer, geometry per legacy CHS fallback.
    footer=bytearray(512)
    struct.pack_into(">8sIIQI4sI4sQQHBBII16s",footer,0,b"conectix",2,0x10000,
                     0xffffffffffffffff,int(time.time()-946684800),b"SSDK",0x10000,
                     b"Wi2k",size,size,sectors//68,4,17,2,0,uuid.uuid4().bytes)
    struct.pack_into(">I",footer,64,~sum(footer)&0xffffffff)
    with path.open("xb") as fp:
        fp.write(image)
        fp.write(footer)
    return assigned*spc*512


def exercise(cli, root, tag, expected, work):
    if not root.startswith("\\\\?\\Volume{") or not root.endswith("}\\"):
        raise ValueError("Expected a private volume GUID")
    volume=Path(root)
    if (volume/"RESERVED.BIN").stat().st_size!=expected:
        raise RuntimeError("Volume marker mismatch")
    free=shutil.disk_usage(volume).free
    assert free<=32768
    print("isolated FAT16 available bytes",free,flush=True)
    original=Path("fixtures/trial.bag").resolve()
    digest=hashlib.sha256(original.read_bytes()).digest()
    output=volume/"TESTOUT"
    assert output.is_dir()
    with (output/"check.txt").open("xb") as test:
        test.write(b"can create a small file")
    dest=output/(tag+".sbin")
    job=json.loads(Path("examples/export.json").read_bytes())
    job.update(source=str(original),mapping=str(Path("examples/mapping.yaml").resolve()),output=str(dest))
    config=work/"job.json"
    config.write_text(json.dumps(job))
    command=[cli,"convert","--job",config]
    proc=subprocess.run(command,capture_output=True,timeout=35)
    print("full-volume result",proc.returncode,proc.stderr.decode(errors="replace"),flush=True)
    assert proc.returncode==5 and "space" in json.loads(proc.stderr)["reason"].lower(),proc.stderr
    assert not dest.exists() and not list(output.glob(".sbin-*.part"))
    retry=work/"recovery.sbin"
    job["output"]=str(retry)
    config.write_text(json.dumps(job))
    result=json.loads(subprocess.check_output(command,timeout=35))
    assert int(result["written"])==517
    subprocess.run([cli,"verify",retry,"--full"],check=True,timeout=35)
    assert hashlib.sha256(original.read_bytes()).digest()==digest
    print("PASS A10 no output, no spool, input unchanged, 517 rows on retry")


if __name__=="__main__":
    p=argparse.ArgumentParser()
    p.add_argument("cli",type=Path)
    p.add_argument("--mounted",nargs=4)
    a=p.parse_args()
    if a.mounted:
        root,tag,expected,tmp=a.mounted
        exercise(a.cli,root.rstrip(chr(92))+chr(92),tag,int(expected),Path(tmp))
    else:
        if os.name!="nt":raise SystemExit("Windows only")
        with tempfile.TemporaryDirectory(prefix="SSTest-") as tmp:
            path=Path(tmp)/"limited.vhd"
            token=uuid.uuid4().hex[:8].upper()
            expected=make_disk(path,token)
            env=dict(os.environ,STUDIO_VHD=str(path),STUDIO_LABEL="SS"+token,
                     STUDIO_MARKER=str(expected),STUDIO_CLI=str(a.cli.resolve()))
            subprocess.run([os.environ.get("STUDIO_PWSH","pwsh.exe"),"-NoProfile","-NonInteractive","-File",
                            "tests/mount_test_volume.ps1"],env=env,check=True)
