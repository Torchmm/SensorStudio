"""Exercise the real Qt timeline without timing assertions on shared CI machines."""
import json, os, subprocess, sys, tempfile, time
from pathlib import Path

with tempfile.TemporaryDirectory() as tmp:
    env = dict(os.environ, STUDIO_BENCH_MS=sys.argv[3] if len(sys.argv)>3 else "1200")
    begin = time.monotonic()
    cmd = [sys.argv[1],"--view",sys.argv[2],tmp]
    with subprocess.Popen(cmd, env=env) as proc:
        try:
            limit = 300 + int(env["STUDIO_BENCH_MS"])/1000
            if os.name == "nt" and os.getenv("STUDIO_MEMORY_LOG"):
                import csv
                import ctypes as ct
                from ctypes import wintypes
                class Memory(ct.Structure):
                    _fields_=[("cb",wintypes.DWORD),("faults",wintypes.DWORD),
                              ("peak",ct.c_size_t),("rss",ct.c_size_t),
                              ("other",ct.c_size_t*6),("private",ct.c_size_t)]
                with open(os.environ["STUDIO_MEMORY_LOG"], "x", newline="") as log:
                    writer=csv.writer(log)
                    writer.writerow(["seconds","rss_bytes","peak_rss_bytes","private_bytes"])
                    while proc.poll() is None:
                        now=time.monotonic()-begin
                        if now>limit:
                            raise subprocess.TimeoutExpired(cmd,limit)
                        info=Memory()
                        info.cb=ct.sizeof(info)
                        if ct.windll.psapi.GetProcessMemoryInfo(wintypes.HANDLE(int(proc._handle)),ct.byref(info),info.cb):
                            writer.writerow([round(now,2),info.rss,info.peak,info.private])
                            log.flush()
                        try:
                            proc.wait(timeout=10)
                        except subprocess.TimeoutExpired:
                            pass
            code = proc.wait(timeout=limit)
            if code:
                raise subprocess.CalledProcessError(code, cmd)
            if os.name == "nt":
                import ctypes as ct
                from ctypes import wintypes
                class Counters(ct.Structure):
                    _fields_ = [("cb",wintypes.DWORD),("faults",wintypes.DWORD),
                                ("peak",ct.c_size_t),("other",ct.c_size_t*7)]
                info = Counters()
                info.cb = ct.sizeof(info)
                ok = ct.windll.psapi.GetProcessMemoryInfo(wintypes.HANDLE(int(proc._handle)),
                                                           ct.byref(info),info.cb)
                if ok:
                    print("peak_working_set_bytes",info.peak)
        finally:
            if proc.poll() is None:
                proc.kill()
    report = Path(tmp)/"playback.json"
    assert report.exists(), "missing 100 seek, playback and decode measurements"
    data = json.loads(report.read_bytes())
    data["updates_per_second"]=round(data["updates"]*1000/data["elapsed_ms"],2)
    print(json.dumps(data, indent=2))
    assert data["seeks"]==100 and data["updates"]>1 and data["errors"]==0
    assert data["imu_reads"]>0
    assert 0 < data["update_p95_ms"] <= data["update_p99_ms"] <= data["update_max_ms"]
    assert 0 <= data["updates_over_100ms"] <= data["updates_over_50ms"] <= data["updates"]
    for kind in ("image", "cloud"):
        assert 0 <= data[f"playback_{kind}_reads"] <= data[f"{kind}_reads"]
    if "inertial" in sys.argv[2] or "imu.csv" in sys.argv[2]:
        assert data["cloud_reads"]==data["image_reads"]==0
    print("PASS view benchmark elapsed",round(time.monotonic()-begin,3))
