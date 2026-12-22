"""Render verified per-cell medians from tests/cache_matrix.py."""
import csv
from pathlib import Path
from statistics import median
import sys

src, dest=map(Path,sys.argv[1:])
with src.open(encoding="utf8", newline="") as f:
    rows=list(csv.DictReader(f))
assert len(rows)==120 and all(int(r["count"])==sum(int(r[k]) for k in ("imu","images","clouds")) for r in rows)
lines=[
    "# SDK 并行回放实测",
    "",
    "Windows x64，Release。取 3 轮的中位数，峰值工作集取 3 轮最大值。每次都启动独立进程。"
    "随包 ROS 2 数据的两路图像复制为四路，各流记录重复 64 次，原样存储共 38,208 条。这里只比较此负载的交付速度。",
    "",
    "冷读在新文件上用非缓冲、写穿方式创建后直接打开。暖读先完整读取该文件。未清空设备缓存或系统全局缓存。"
    "端到端时间包括打开和索引准备。吞吐率、CPU 时间统计回放阶段，P95 为相邻回调的交付间隔。"
    "Windows CPU 计时分辨率有限。任务较短时 CPU 读数可能为 0。",
    "",
    "| 负载 | 文件缓存 | 线程 | 条/s | MiB/s | 端到端 ms | P95 μs | CPU ms | 峰值 MiB | IMU / 图像 / 点云解码次数 |",
    "|---|---|---:|---:|---:|---:|---:|---:|---:|---|"
]
notes=[]
for key,label in zip(("imu","lidar","dual","four","all"),("纯 IMU","单雷达","双雷达","四相机","全流")):
    for cache,name in (("cold","冷"),("warm","暖")):
        rates=[]
        for n in (1,2,4,6):
            block=[r for r in rows if (r["case"],r["cache"],int(r["workers"]))==(key,cache,n)]
            assert sorted(int(r["trial"]) for r in block)==[1,2,3]
            def med(k):
                return median(float(r[k]) for r in block)
            rss=max(int(r["peak_rss"]) for r in block)/(1<<20)
            counts=" / ".join(block[0][k] for k in ("imu","images","clouds"))
            rates.append(med("records_s"))
            lines.append(f"| {label} | {name} | {n} | {rates[-1]:.0f} | {med('stored_mib_s'):.2f} | "
                         f"{med('end_to_end_ms'):.2f} | {med('p95_gap_us'):.2f} | {med('cpu_ms'):.2f} | {rss:.2f} | {counts} |")
        if cache=="warm":
            fastest=(1,2,4,6)[rates.index(max(rates))]
            notes.append(f"- {label}的最高暖读吞吐出现在 {fastest} 线程。6 线程相对 1 线程变化 {(rates[-1]/rates[0]-1)*100:+.1f}%。")
lines.extend(["","## 线程数对吞吐的影响","",*notes,"",
              "短消息的并发调度、同步和内存访问可能抵消并行收益。对独立现场文件需重新测量。",
              f"[原始数据](evidence/{src.name})",""])
dest.write_text("\n".join(lines),encoding="utf8")
print("PASS",len(rows),"rows, 40 cells")
print("\n".join(notes))
