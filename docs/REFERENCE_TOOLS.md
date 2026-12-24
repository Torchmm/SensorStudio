# SensorStudio 参考工具与样本说明

对应总任务书 V2.0。以下命令均从开发包根目录执行。产品开发要求以根目录总任务书为准。

## 查看界面

直接打开 reference/SensorStudio_V0.5.html。主导航选择“压缩对比”，切换原始、可逆、D1、D2、D3，拖动分界线，切换热力图，下载实测 JSON 或实际压缩帧。点击“应用到导出”或从“导出数据”进入四档配置，均衡支持 D1 和 D2。容量估算按可编辑的独立采集方案计算。导入数据可查看任一 .sbin 的实际文件头和目录。网页不上传本地文件。

浏览器比较的是预先压缩与解码的内置隧道示意图。差异图在浏览器计算，可能受色彩管理影响。预览图使用无损 WebP 传递解码像素，下载文件为实际 JXL。Bag 映射、多通道导出仍展示交互并生成演示任务，真实的数据转换由桌面端实现。生产任务 JSON 见 examples，演示 JSON 不可当作真实任务执行。

## 版本约定

tools/slambin.py 的 build 和 tools/compact.py 的新输出使用 1.2。decode 同时校验 1.1 与 1.2。bootstrap_samples.py 刻意用 encode11 生成旧参考文件以持续验证兼容性。examples/read_imu.cpp 通过源序索引读两版文件。HTML 保留原型当时的协议版本展示，1.2 目录请用新版桌面或 CLI inspect --chunks 检查。

## 快速自检

在包根目录运行。第一步仅需 Python 3.10+ 标准库，不能使用 -O。C++17 示例不依赖 ROS、Qt 或图像库。Windows 可运行 `cl /EHsc /std:c++17 examples\read_imu.cpp`。

```sh
python tools/check_pack.py
g++ -std=c++17 -O2 examples/read_imu.cpp -o read_imu
./read_imu fixtures/reference.sbin
./read_imu fixtures/reference_clip.sbin
./read_imu fixtures/reference_archive.sbin
./read_imu fixtures/reference_compact.sbin
```

| fixtures 文件 | 记录数 | 实际字节 | 说明 |
|---|---:|---:|---|
| reference.sbin | 517 | 138528 | 五路原样数据，397 条 IMU |
| reference_clip.sbin | 127 | 35600 | [0.5,1) 秒，97 条 IMU，第一条 ordinal 为 100 |
| reference_archive.sbin | 517 | 107272 | 逐帧像素无损，微小 JPEG 可逆重压缩变大后整路保留原字节 |
| reference_compact.sbin | 517 | 95352 | 两路 32×24 图像各 40 帧，JXL D2，对应 balanced.json。文件名 compact 表示压缩样本，极限任务 compact.json 使用 D3 |

压缩样本的两路点云均经过逐行字节重排与无损压缩。四个文件使用同一 IMU 记录布局。二进制原件仅供小样本功能测试，不代表现场压缩率。

## 完整验收与真实 JPEG 试压

参考环境为 Python 3.12。先创建干净的虚拟环境，安装依赖。下列命令不会覆盖已有输出。Python 适配器只接受本包的合成场景，按记录时间遍历，已知本组记录时间与物理记录顺序一致。生产程序须读取真实物理顺序并使用有界内存。

```sh
python -m pip install -r tools/requirements.txt
python tools/generate_fixtures.py
python tools/slambin.py build ros1.sbin --source fixtures/trial.bag
python tools/slambin.py verify fixtures/reference.sbin --source fixtures/trial_db3
python tools/slambin.py verify fixtures/reference_clip.sbin --source fixtures/trial_db3 --clip
python tools/compact.py fixtures/reference_archive.sbin --check
python tools/compact.py fixtures/reference_compact.sbin --check
python tools/compact.py trial_d3.sbin --distance 3 --level 3
python tools/test_codecs.py
python tools/compare_jxl.py fixtures/tunnel_demo.jpg metrics.json --previews preview_out
```

compare_jxl.py 也可处理自有 JPEG 文件夹。运行 `python tools/compare_jxl.py my_jpg_folder my_metrics.json --limit 30`，按文件名顺序取前 30 张 RGB 或灰度 JPEG，不递归，不上传。只对单个 JPEG 输入支持 --previews。失败项记入报告，成功项分别测可逆重压缩与三档有损编码。时间为单次测量，不能用于确定目标板吞吐。脚本不运行 SLAM。

fixtures/tunnel_demo.jpg 为原型中的合成隧道示意图，fixtures/jxl/d0.jxl 为可恢复该 JPEG 的重压缩样本，d1 至 d3 为逐帧有损样本。原样档及零误差时 PSNR 以 null 记录。内点率只比较同一幅图像压缩前后 ORB 特征，未做连续序列跟踪验证。任务书 §07 给出完整生产验收口径。
