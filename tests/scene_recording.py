import subprocess, json, statistics, sys
from pathlib import Path
exe=sys.argv[1]
source=sys.argv[2]
j=json.loads(subprocess.check_output([exe,"compare",source,"--topic","cam0","--scenes","--samples","6","--seed","1729"],timeout=300))
print("scene probes",j["probed"],"eligible",j["eligible"])
for f in j["frames"]:
    print("ordinal",f["ordinal"],f["selection"],"luma",f.get("mean_luma"),"difference",f.get("frame_difference"))
    assert all("bytes" in t for t in f["trials"])
    t=f["trials"][0]
    assert t["mode"]=="jpeg_restore" and t["jpeg_restore_ms"]>0 and t["pixel_decode_ms"]>0
    assert abs(t["decode_ms"]-t["jpeg_restore_ms"]-t["pixel_decode_ms"])<.00001
for d in j["summary"]:
    print(json.dumps(d))
assert j["summary"][0]["jpeg_restored"]==6
print("PASS real JPEG reversible reconstruction and timed pixel decode")
