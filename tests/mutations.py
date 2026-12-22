"""Deterministic parser regressions. Only mutate temporary copies."""
import json, random, struct, subprocess, sys, tempfile, zlib
from pathlib import Path

original=Path('fixtures/reference_compact.sbin').read_bytes()
rng=random.Random(569)
with tempfile.TemporaryDirectory() as tmp:
    path=Path(tmp)/'截断 输入.sbin'
    def reject(b):
        path.write_bytes(b)
        p=subprocess.run([sys.argv[1],'verify',path,'--full'],capture_output=True,timeout=10)
        assert p.returncode==7 and json.loads(p.stderr)['reason'],(p.returncode,p.stderr)
    for i in [0,8,63,64,191,192,len(original)-24,len(original)-1]:
        reject(original[:i])
    for i in range(50):
        b=bytearray(original)
        b[rng.randrange(len(b))]^=1<<rng.randrange(8)
        reject(b)
    def fix(b):
        def crc(p,n):
            struct.pack_into('<I',b,p,zlib.crc32(b[p-n:p]))
        struct.pack_into('<I',b,56,zlib.crc32(b[64:64+5*128]))
        crc(60,60)
        reject(b)
    b=bytearray(original)
    b[192:224]=b[64:96]
    fix(b)
    b=bytearray(original)
    pos,n=struct.unpack_from('<QQ',b,64+48)
    nested=b'['*80+b']'*80
    b[pos:pos+n]=nested.ljust(n)
    struct.pack_into('<I',b,64+104,zlib.crc32(b[pos:pos+n]))
    fix(b)
    b=bytearray(original)
    struct.pack_into('<Q',b,64+56,2**64-1)
    fix(b)
    print('61 malformed inputs rejected, including duplicate channels and nested metadata')
