"""Check actual desktop report navigation, restart, scope upgrades and invalidation."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time

exe=Path(sys.argv[1]).resolve()
with tempfile.TemporaryDirectory() as tmp:
    work=Path(tmp)
    cache=work/'cache'
    src=work/'输入数据.bag'
    shutil.copyfile('fixtures/trial.bag',src)
    def run(hit, full=False):
        env=dict(os.environ,STUDIO_TEST_CACHE=str(cache),STUDIO_REPORT_TEST="1",
                 STUDIO_EXPECT_REPORT=str(int(hit)),STUDIO_FULL_REPORT=str(int(full)))
        output=subprocess.run([exe,'--view',src,work],env=env,timeout=60,
                              stdout=subprocess.PIPE,stderr=subprocess.STDOUT).stdout.decode('utf8','replace')
        print('\n'.join(line for line in output.splitlines() if not line.startswith("This plugin")))
        assert 'PASS report navigation' in output,output[-2000:]
        reports=[json.loads(f.read_bytes()[64:]) for f in cache.glob('*.ssc')
                 if f.read_bytes()[64:65]==b'{' and f.stat().st_size>100]
        return next(r for r in reports if r['channels'][0]['range'] is None)
    timing=run(False)
    assert timing['scope']=='timestamps_only'
    assert all(c['decoded_records']==0 and 'payload_bytes' not in c for c in timing['channels'])
    assert run(True)==timing
    full=run(False,True)
    assert full['scope']=='timestamps_and_payloads'
    assert run(True)==full
    for t,c in zip(timing['channels'],full['channels']):
        for key in ('events','count','gaps','interval_envelope_ns','estimated_missing','backward_adjacent','duplicate_adjacent'):
            assert t[key]==c[key],key
    for f in cache.glob('*.ssc'):
        f.write_bytes(b'incomplete')
    assert run(False)==timing
    stamp=src.stat().st_mtime+5
    os.utime(src,(stamp,stamp))
    run(False)
    print("PASS timestamp equivalence, full report, reopen, corrupt cache fallback and mtime invalidation")
