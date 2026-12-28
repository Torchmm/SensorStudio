# SensorStudio 开发进度

当前为 Windows x64 本地预览版。M0–M9 分阶段实测记录见下文。最新操作、构建和范围说明见 [使用指南](GUIDE.md) 与 [发布说明](RELEASE.md)。未全部验收，不能作为跨平台正式发行版。

## M0–M2 实施记录

Windows x64 · Visual Studio 2022 MSVC 19.44.35228 · Windows SDK 10.0.26100 · CMake 4.3.3 · Release · Qt Widgets 6.8.1。当前目录来自解压包，无 Git 历史。原始包、fixtures、协议和参考校验器未改。根目录指本文所在 docs 的上一级。

## 交付和证据

| 阶段 | 已实现 | 实测结果 | 证据 |
|---|---|---|---|
| M0 | 根 CMake、Windows/Linux 预设、CI 配置、统一错误对象、Unicode 命令行 | 起始 SDK 的窄字符参数无法读取中文绝对路径，改用 wmain 转 UTF-8。单独重新构建 SDK 3/3、源码消费者 5/5 | [初始失败](evidence/base-win.log)、[参考自检](evidence/m0-retest.log)、[最终构建](evidence/final.log) |
| M1 | 原生 ROS 1、ROS 2 输入，Qt 导入向导、筛选和选通、图像缩略图、IMU 和点云预览、独立时间来源、逐点时间、模板和 CLI | A01–A03。两种输入各发现 6 个话题，支持 5 个，禁用文本。验证目录、metadata.yaml、独立卷、分卷本地 ID 变化、无索引、BZ2、LZ4、同名异型、空流、未知定义、冲突别名和旧布局。离屏 Qt 加载真实模板并与参考逐条比对 | [截图](evidence/import.png)、[界面输出](evidence/desktop.sbin)、[回归](evidence/regression.log) |
| M2 | C++ Writer、源序和两级时间索引、CRC、临时文件、严格原样输出、相对裁剪、完整校验、nearest、独立读回 | A04、A05、A07、S01、S02、S05。根工程 CTest 8/8，耗时 5.32 s。A15 的 Windows 部分通过，跨平台结论待验证 | [产品验收](evidence/product.log)、[新进程回放](evidence/demo.log)、[大偏移](evidence/recheck.log)、[验收矩阵](ACCEPTANCE.csv) |

### 数据核对

| 输入 | 期望 | 实测 | 校验方法 |
|---|---:|---:|---|
| trial.bag 与 trial_db3，分别全量 | 各 517 | 各 517 | 397 IMU、80 图像、40 点云。文本消息不写入 |
| 两种输入各裁剪 [0.5,1.0) s | 各 127 | 各 127 | 97 IMU、20 图像、10 点云。第一条 IMU 的 ordinal 为 100 |
| 本机实采 ROS 1 Bag，1,138,658,121 字节 | 61,680 | 61,680 | 独立 rosbags 目录计数对照。56,069 IMU、2,806 JPEG、2,805 Livox，读回 56,064,096 点，跳过 0 条 |

随包两份是合成内容的真实 ROS 容器。四份文件由产品 CLI 从 Bag 生成，参考 Python 解码器核对每条 ordinal、时间、标志、负载和约定布局。独立消费者 LVIO 子集只选 imu0/cam0/lidar0，全量 397/40/20，裁剪 97/10/5。读回测试只验证传感器输入，没有执行估计器。

本机额外数据使用按类型建议的映射，保留 Header 作为 selected_ns，record_ns 单独保留。未进行对时或校正。来源设备和现场场景未确认，不能据此签收 A14。首次完整转换含内部校验约 106.77 s，文件大小 1,128,019,552 字节。该次使用切换 Windows 提交方式前的构建。最终构建重新扫描并完整校验、回放，见 [转换记录](evidence/field.log) 与 [最终核对](evidence/recheck.log)。不把单次耗时当作性能承诺。

## 在本机试用

直接运行 `build/windows/Release/sensorstudio_gui.exe`。导入 `fixtures/trial.bag` 或 `fixtures/trial_db3`，点击话题名预览，载入 `examples/mapping.yaml`，再导出到新文件。模板明确指定 PointCloud2 的 time 为相对 Header 的 ns，Livox 的 offset_time 相对 timebase。对未知时间字段，默认只保留原值，不推断单位。双击输出名修改，搜索后全选、清空、反选只影响可见行。相对范围单位为纳秒，留空导出全量。用 `500000000` 和 `1000000000` 复现裁剪。

```powershell
$bin = "build/windows/Release"
& "$bin/sensorstudio.exe" inspect fixtures/trial.bag
& "$bin/sensorstudio.exe" preview fixtures/trial_db3 --topic /roof/points --ordinal 0
& "$bin/sensorstudio.exe" validate-map fixtures/trial.bag --mapping examples/mapping.yaml
& "$bin/sensorstudio.exe" convert --job examples/export.json --output out/new.sbin
& "$bin/sensorstudio.exe" convert --job examples/clip.json --output out/new-clip.sbin
& "$bin/sensorstudio.exe" verify out/new.sbin --full
& "$bin/sbin_replay.exe" out/ros1_export.sbin --verify
& "$bin/sbin_ordered.exe" out/ros2_clip.sbin 4 imu0 cam0 lidar0
```

CLI 输出 UTF-8 JSON。命令行路径相对当前目录，作业路径相对 JSON 所在目录。退出码 0 成功、2 输入配置或映射、3 不支持、4 源读取、5 写入、6 取消、7 校验失败。inspect 可带 --json FILE，preview 支持 --ordinal last、--time-ns 记录时间或 --stream-key 消歧。validate-map 不带 --mapping 时自动建议，--save-map FILE 输出 YAML 1.2 兼容的 JSON 形式。convert --relative-ns START END 可覆盖区间。所有导出请用新文件名。

## 构建和回归

本机已经准备 build/deps 和 vcpkg 的 x64-windows 前缀。新机器使用 VS2022 x64、CMake 3.21+、Python 3.12 和 zstandard。Windows 依赖见 [下载锁](../tools/windows-lock.json)，首次在根目录运行 python tools/prepare_win.py。vcpkg 安装 x64-windows 的 zlib 1.3.1、libpng 1.6.46、libjpeg-turbo 3.1.0、zstd 1.5.7、bzip2 1.0.8、lz4 1.10.0、sqlite3 3.49.1 和 OpenCV 4 的 core、imgproc、features2d。可选 Python lz4 用于构造压缩测试。SDK、CLI 和桌面可独立运行，原生回写适配器需要单独安装 Python 依赖。

```powershell
$env:VCPKG_ROOT = "H:/vcpkg" # 按开发机路径替换
$env:PATH = "$PWD/build/deps/Library/bin;$PWD/build/deps/6.8.1/msvc2022_64/bin;$env:VCPKG_ROOT/installed/x64-windows/bin;$env:PATH"
$env:PYTHONUTF8 = "1"
python tools/check_pack.py
python tools/accept_product.py --self-test
python -m pip install -r apps/adapters/requirements.txt
cmake --preset windows -DSTUDIO_ROS_EXPORT_TESTS=ON
cmake --build --preset windows
./tools/stage-win.ps1
ctest --preset windows
$prefix = "$PWD/build/deps;$PWD/build/deps/Library;$env:VCPKG_ROOT/installed/x64-windows"
cmake -S sdk -B build/check-sdk -G "Visual Studio 17 2022" -A x64 "-DCMAKE_PREFIX_PATH=$prefix"
cmake --build build/check-sdk --config Release --parallel 4
ctest --test-dir build/check-sdk -C Release --output-on-failure
cmake -S tests/sdk_consumer -B build/check-consumer -G "Visual Studio 17 2022" -A x64 "-DCMAKE_PREFIX_PATH=$prefix"
cmake --build build/check-consumer --config Release --parallel 4
ctest --test-dir build/check-consumer -C Release --output-on-failure
python tools/accept_product.py --exe build/windows/Release/sensorstudio.exe
python tools/demo.py build/windows/Release build/check-consumer/Release/offline_consumer.exe out/repeat
python tests/large_offsets.py build/windows/Release/sensorstudio.exe
```

## 未覆盖与后续

- A15 已在 Windows 验证截断、错版本、目录/负载损坏、偏移溢出、重算 CRC 后乱序、4,563,405,144 字节稀疏文件。未配置 WSL 发行版。Linux CI 配置已写，尚未在远端执行。ARM64 未测。
- S05 使用不可满足的剩余空间预算触发空间不足，未真实填满磁盘。负载按通道暂存，索引和逐帧属性仍占内存。单帧或单块上限 512 MiB，每流元数据上限 64 MiB。Windows 不覆盖移动提交，其他平台要求输出卷支持硬链接。
- M1 覆盖 ROS 标准传感器和有对应定义的 Livox。未知自定义类型仅展示目录和有限字节，尚无通用 .msg/.idl 编辑器。ROS 2 支持原始 SQLite3 和消息级 Zstd 路径，文件级压缩会明确拒绝。消息级 Zstd 未实测。未实现全部类型的自定义字段重排。图像超出当前解码能力时严格失败。
- M2 时仅启用 original。压缩、回放、安装、浏览、诊断和发行验证见后续阶段。


### restart · 本轮

复读任务书并按 M0、M1、M2 重建和测试，SDK 3/3、消费者 5/5、根工程 8/8。 [日志](evidence/restart.log)

### m3 · 本轮

根工程 9/9。原样、无损、均衡 D1/D2 和极限 D3，JPEG 字节还原、像素回读、按通道回退、逐行 Shuffle+Zstd、原负载复制裁剪。压缩对比为当前帧实测与单流估算，尚缺多帧 SSIM、ORB 和差值热图。 [日志](evidence/m3.log)

### m4 · 本轮

10/10。加入 CSV/TXT、56 字节 IMU、图像序列、XYZI、PCD、SlamBin 输入，原序预览播放、独立显隐、单流提取。尚缺 GPU 多视口、完整时间轨道、部分投影与序列格式。 [日志](evidence/m4.log)

### m5 · 本轮

11/11。按源序统计时间间隔、六轴和模长、灰度、清晰度与点云特征。Qt 异常定位和 JSON/CSV 导出。header.csv 和 record.csv 对应两种时基。详细报告仍常驻内存，尚缺分页和完整趋势交互。 [日志](evidence/m5.log)

### m6 · 本轮

根工程 12/12，20.64 秒。实现源序及时间游标、分块 IMU、解码计数、按序并行回放、按条数和字节限流、算法回调和 CMake 安装。Eigen 与 OpenCV 独立桥接通过 1/1（bridges.log），PCL 缺依赖。matrix.log 分别记录各配置构建。尚缺估计器等待 IMU 覆盖的示例、完整节拍控制和线程检查。 [日志](evidence/m6.log)

### matrix · 本轮

独立构建运行 tools/test-sdk.ps1，IMU、LIO、VIO、完整配置均验证 SDK、自带源码接入和移动目录后 find_package，12 组共 33 次测试。 [日志](evidence/matrix.log)

### m7 · 本轮

13/13，16.31 秒。跨 4 GiB（4,563,405,144 字节）和 61 个变异文件复测。tools/package_win.py 生成本地候选目录，见 package7.log。40 组回放数据在 benchmark.csv，非受控冷缓存。 [日志](evidence/m7.log)

### m8 · 本轮

15/15，21.15 秒。batch 按项校验恢复，merge 逐条验证 257 条来源与存储字节。ROS 同代回写 ROS 1 全量 517、ROS 2 选区 127，跨代标准类型各 497。修复 ROS1 消息定义和临时路径含 # 的 SQLite 问题。详见 native.log。适配器单独安装，未运行原生 rosbag info 或 ros2 bag info。 [日志](evidence/m8.log)

### m9 · 本轮

Windows 复测与发行候选。完整链路证据见 field9.log 和 field-fast.log，原始三通道独立逐字节和逐时刻核对 61,680 条。新增多通道浏览、I/O 选区、OpenGL 点云视口、诊断包络、单帧 SSIM；离屏截图使用 CPU。没有获得标明无人机或管道的现场录制资料，未运行 Ubuntu、ARM 或 ROS 原生工具。 [日志](evidence/m9.log)

### parity · 本轮

运行 tests/parity.py 比较 Qt 离屏导出与命令行原样作业，再由安装包消费者读取，两组 517 条逐条一致。 [日志](evidence/parity.log)

### layouts · 本轮

tests/layouts.py 覆盖非零行填充、大端、NaN、扩展字段、重复时刻、Mono16、Bayer16、Zstd 有收益和无收益。 [日志](evidence/layouts.log)

### final9 · 本轮

23/23，38.44 秒。单目、四相机、双雷达、纯 IMU 视图用真实数据库读取，反复 seek，关掉全部图层后再开启，导出勾选保持不变。独立 SDK 新增可暂停的节拍回放、单步、停止、六种算法输入、前后 IMU 覆盖检查及各路摘要。仅验证输入接口。日志 accept9.log 另含 4 GiB、参考工具和真实录制记录。 [日志](evidence/final9.log)

### images · 本轮

测试脚本 tests/layouts.py 增加 PNG 与 JPEG 负载逐字节比对、损坏拒绝、同时间非连续文件名，复测通过。 [日志](evidence/images.log)

### portable-sdk · 本轮

tools/verify-package.ps1 检查安装目录移动后不借用开发机的压缩库，中文空格路径限制 PATH，CMake 安装消费端 5/5。后续重点是 Ubuntu 22.04、干净 Windows、GPU 实机、ARM64 现场数据和长时压力回归。 [日志](evidence/portable-sdk.log)

### metrics · 本轮

最后重建 cmake --preset windows -DSTUDIO_ROS_EXPORT_TESTS=ON、cmake --build --preset windows、ctest --preset windows。23/23，31.25 秒，GUI 和 CLI 一致性再次通过。8 位灰度用 11×11 高斯窗 SSIM、PSNR 和 ORB 双向汉明匹配。compare --samples 8 --seed 17 两次抽中相同 8 行，详见 samples8.json。示例 tunnel.json 单独记录，未混入真实采集。 [日志](evidence/metrics.log)

### final-consumer · 本轮

在 dist/SensorStudio-Windows-x64 上用 tools/verify-package.ps1 重建独立消费者，检查导入库均取自包内，5/5，0.27 秒。消费者另读 Qt 实际导出，LVIO 子集 397、40、20。package9.log 记录原生程序的限制路径冒烟测试。 [日志](evidence/final-consumer.log)

### qt-package · 本轮

第一次测试把测试程序放在包外，仅用 PATH 查找运行库，测试超时，无法确认具体原因。将测试程序和实际包内的 bin 目录内容放在一起，PATH 仅保留 System32，Qt 离屏扫描、浏览、分析、试压和导出 517 条均通过。发布时保留 platforms 与 imageformats 相对位置。 [日志](evidence/qt-package.log)

## 复测与继续开发

从源码根目录运行下列命令，Windows 环境和依赖见上文。打包需要先从相应发行包准备许可证文本，build/licenses 提供 Qt、GPL 和 nlohmann 的许可证，其余直接取自 vcpkg 与固定 conda 包。重新打包应使用新的目标目录。外发前检查脱敏结果和第三方条款。

```powershell
cmake --preset windows -DSTUDIO_ROS_EXPORT_TESTS=ON
cmake --build --preset windows
./tools/stage-win.ps1
ctest --preset windows
cmake --install build/windows/sdk --config Release --prefix build/release-sdk
./tools/test-sdk.ps1 -Prefix $prefix
python tests/large_offsets.py build/windows/Release/sensorstudio.exe
python tools/accept_product.py --exe build/windows/Release/sensorstudio.exe
python tests/codec_jobs.py build/windows/Release/sensorstudio.exe build/windows/sdk/Release/sbin_bench.exe build/bench-new.csv
python tools/package_win.py dist/LocalPreview
./tools/verify-package.ps1 -Package dist/LocalPreview -Build build/verify-new
python tools/release_archive.py dist/LocalPreview
```

Ubuntu 构建依赖和安装矩阵见 .github/workflows/test.yml。当前未执行 Linux CI。下一阶段在 Ubuntu 22.04 复测相同的 517/127 条原样导出和 4 GiB 寻址，复核 Linux 下的 PCL 类型投影。真实录制路径不写入发布包。现场确认设备及采集条件后再继续 A14。未验证项按 ACCEPTANCE.csv 跟踪。

### win-adapters · 本轮

独立 SDK 启用 PCL、Eigen 和 OpenCV 后 15/15 通过。新增三种可替换的算法输入接收器，按已知逐点时间最小值和最大值核对 IMU 覆盖。现场包 61680 条进入 PA-LVIO 类输入，开头 2 条前向覆盖不足，末尾等待 0。仅验证输入接口。 [日志](evidence/win-adapters.log)

### win-pcl-full · 本轮

扩展大端测试，验证 PCLPointCloud2 保留大端标记、非对齐 offset、count=2 和原始字节。安装可选桥接包后保留默认核心包独立构建。 [日志](evidence/win-pcl-full.log)

### win-final · 本轮

桌面五项主导航、格式提取、分析趋势、诊断筛选、联动回放和区间压缩报告纳入 Windows 构建。27/27 通过，独立消费端逐条确认 Qt 与 CLI 同源、同时间和布局。 [日志](evidence/win-final.log)

### win-data · 本轮

对本地原始录制和输出逐条核验，共 61680 条。前 1.2 秒扫描 236 条 IMU、相机和雷达各 12 帧，无解码失败。真实相机按种子 32 抽取 3 张，四种 JXL 策略分别校验，不作为其他数据的压缩率承诺。 [日志](evidence/win-data.log)

### win-trials · 本轮

使用 0.5 至 1 秒的真实选区，127 条共 14224 B 索引，四档全采样估算与实写负载相等。保存原始帧及四档 JXL 后重新比对字节。验证重复种子、三条取消路径、只读源和纯 IMU 零跨路解码。 [日志](evidence/win-trials.log)

### win-release · 本轮

Windows 最终构建通过 28/28。Qt 单帧无损试压实际点击应用至导出，保留 5 路和半秒范围，写入并核对 127 条。517 条原样导出与 CLI、独立消费者一致。使用 NVIDIA GeForce GTX 1050 Ti 的 Windows Qt 平台插件加载真实录制并完成 OpenGL 着色器、显隐和跳转。 [日志](evidence/win-release.log)

### win-bridge-consumer · 本轮

安装带可选桥接的独立 SDK 后，以 tests/bridge_consumer 在新目录通过 find_package 重建。PCL、OpenCV 与 Eigen、融合输入 3/3 通过。 [日志](evidence/win-bridge-consumer.log)

### win-consumer · 本轮

默认无可选桥接依赖的交付包在新目录重新构建下游，5/5 通过。独立消费者和 GUI / CLI 对照相同的 517 条记录，限制 PATH 后启动桌面。另见 [22 条命令行示例](evidence/win-cli.log)。 [日志](evidence/win-consumer.log)

### win-workbench · 本轮

最后一次增量修复 Qt 显示时长的参数重载。新增绝对纳秒和相对秒跳转、时间轨滚轮缩放、拖动选区、前后 5/15 秒、主通道步进、六档播放速度、XYZ 显隐和工作台数据摘要。28/28 通过，GTX 1050 Ti 原生 OpenGL 复测和交付包限制 PATH 启动通过。当前包为 dist/SensorStudio-Windows-Plus，保留旧预览包。 [日志](evidence/win-workbench.log)

### ui-scale · 本轮

工作台重构。完成映射后进入常驻浏览页，通道显隐独立于导出，原始数据分析、数据诊断、格式转换、压缩对比在同一窗口切换。加测取消重配、选区与导出，新增 tests/desktop_scale.py。Qt 离屏 125% 和 150% 均验证导入及五个页面的窗口尺寸，两次导出分别校验 517 条。此测试未覆盖物理显示器跨屏切换。另见 [基线](evidence/ui-base.log) 和 [窄屏](evidence/ui-small.log)。 [日志](evidence/ui-scale.log)

### ui-workbench · 本轮

Windows Release 全部 28/28，39.77 秒。Qt 的导入页、别名冲突页、数据浏览、分析、诊断、格式转换、压缩对比和导出均留存截图。多路相机、单路相机、多雷达、纯 IMU 完成隐藏恢复和跳转。使用本机 1.14 GB ROS 1 原包和此前转换的 61,680 条 SlamBin，原生 OpenGL 实测三路同屏，时间轴均为 280.606 s。原始录制及截图留在本机，未随包分发。随包 trial.bag 导出 517 条，与 CLI 和独立 SDK 读回一致。 [日志](evidence/ui-workbench.log)

### ui-consumer · 本轮

本轮交付为 dist/SensorStudio-Windows-Workbench。在新的构建目录从交付包编译独立程序，5/5 通过，逐条核对 517 条记录。限制 PATH 后启动工作台并加载随包示例。[部署](evidence/ui-package.log) 和 [22 条 CLI 示例](evidence/ui-cli.log) 通过。保留旧版 Plus 和旧用户会话。后续重点为长时回放、内存压力、物理屏幕缩放和干净机验收。 [日志](evidence/ui-consumer.log)

### speed-final · Windows 工作台

继续 M4、M5、M7、M9 的 Windows 回归。python tools/check_pack.py、python tools/accept_product.py --self-test、4 个最小测试和旧安装消费者 5/5 通过，见 [基线](evidence/speed-base.log)。新增测试先在旧版暴露区间峰谷缺少行号、播放缺少计量。cmake --preset windows、cmake --build --preset windows、ctest --preset windows 共 29/29，40.09 秒。python tests/desktop_scale.py 和纯 IMU 的 tests/view_speed.py 通过。点云首帧自动取景，右下角为坐标轴，左下角为颜色范围。点击间隔极值和逐帧指标可跳回源行，分析汇总保持整数纳秒。两种 ROS 输入 Header 和 Livox timebase 各 517 条核对，794 组极值验证见 [逐行测试](evidence/speed-rows.log)。 [日志](evidence/speed-final.log)

### speed-consumer · Windows 工作台

使用 tools/package_win.py 生成 dist/SensorStudio-Windows-Playback。tests/package_cli.py 的 22 条示例通过。tools/verify-package.ps1 在 build/playback-consumer 重新构建独立下游，5/5 通过。隔离 PATH 后桌面运行通过，tests/parity.py 对照 517 条。包内 sbin_fusion 使用 palvio imu0 cam0 lidar0 读完真实 .sbin 的 61,680 条记录，前置 IMU 覆盖不足 2 条，详见 [实测](evidence/speed-package.log)。此检查仅验证离线算法输入。 [日志](evidence/speed-consumer.log)

### speed-playback · Windows 工作台

Windows 原生 OpenGL，运行 python tests/view_speed.py build/windows/libs/Release/studio_test.exe out/field9.sbin 300000。真实三路数据，100 次固定种子随机跳转，P50/P95 分别为 26.45 / 33.28 ms。连续播放 300.028 秒，包含源文件末尾循环。9,276 次视图更新，峰值工作集 1,311,256,576 字节，零次预览解码错误。相机、点云、IMU 读取计数分别为 3,047、3,090、90,199，含跳转。此前两分钟试验 P95 249.66 ms，未隔离缓存、计时负载和视角变化，不能归因于单项优化。Windows 大于物理内存的输入、多小时稳定性、受控冷暖缓存、跨屏与干净主机、Linux 尚未验收。下一项为记录多小时工作集和私有内存趋势并复测大文件。 [日志](evidence/speed-playback.log)

### speed-check · Windows 工作台

在五分钟回放验证后，对采用整数源行刻度和中文事件筛选的交付版本执行 cmake --build --preset windows --target studio_test 和 ctest --preset windows -R '^(analysis|desktop|desktop_playback|trial_export|view_layouts)$'，5/5 通过。125%、150% 窗口检查和 tests/parity.py 通过，GUI 与 CLI 及安装消费者的 517 条记录一致。交付目录 dist/SensorStudio-Windows-Playback，旧 Workbench 保留。后续验收入口见 speed-playback。 [日志](evidence/speed-check.log)

### disk-retry · Windows 工作台

A10 在隔离的临时 FAT16 卷只剩 20 KiB 时写至耗尽，首次复现仅报 badbit。修复后返回错误码 5，明确提示磁盘空间不足、可用字节 0，未留下目标或临时文件。卸载前确认源散列一致，换卷重试成功，完整校验五流 517 条。其他故障覆盖见 m7.log、memory-build.log。 [日志](evidence/disk-retry.log)

### window-reader · Windows 工作台

M7 复测 Windows 大文件分窗读取、聚合 CRC 与取消。3.2 GB 分卷转换的峰值工作集由 3,213,115,392 降至 151,003,136 字节，8,415 帧逐条核验，见 volume-after.log。4 线程 256 次定位，借用帧跨窗口淘汰和 Reader 析构仍可读。目录 CRC 重算后仍拒绝错误的负载段校验值。继续执行超内存分卷和回放测试。 [日志](evidence/window-reader.log)

### channel-switch · Windows 工作台

M4/M7 回归通过 4/4。多相机页按可见通道分组，单击画面切换当前相机，导出随选中相机。IMU 曲线可按源位置点击。随包 SQLite3 的相机消息复制为六路用于界面压力测试，翻页、点选、定位、120 次切换后导出选择不变。 [日志](evidence/channel-switch.log)

### scene-recording · Windows 工作台

M5/M6/M7 真实 2,806 帧 JPEG 中按种子筛查 24 帧，选取 6 帧同源比较 4 档，逐帧 JPEG 还原和像素解码分段计时。复原 P50 5.42 ms，像素解码 P50 1.55 ms。场景按相对特征排序，不将帧差或高频残差解释为设备真值。29/29 见 scenes-build.log。 [日志](evidence/scene-recording.log)

### memory-asan · Windows 工作台

Windows x64 上用 MSVC AddressSanitizer 构建非桌面产品和 SDK，25/25 测试通过，另测 4 线程 256 次跨窗口取数和析构后读取。无 Linux 环境，尚未运行 UBSan / TSan，继续保留 S11 未完状态。 [日志](evidence/memory-asan.log)

### analysis-full · Windows 工作台

M4–M7 增量复测 30/30。转换、裁剪、试压及分析界面显示工作进度。上次成功导出报告保留各通道输入、过滤、写入、负载字节、压缩数与损失。分析报告补充单位、时间间隔分母、时基和同规格清晰度 P10 筛选，事件 CSV 增加证据说明。SDK 的源码、迁移消费者与四种组件组合共 42 项通过，详见 stream-matrix.log。 [日志](evidence/analysis-full.log)

### stream-ui · Windows 工作台

窗口缩放 125%、150% 的六个页面及 517 条独立读取通过。GUI、CLI、移出安装树的消费者逐条核对 517 条数据，IMU、VIO、LIO、LVIO 均通过。 [日志](evidence/stream-ui.log)

### volume-endurance · Windows 工作台

A12 先完成 17 份物理分卷合计 18,165,108,736 字节，超过本机 16,959,062,016 字节物理内存。完整转换 47,685 帧，峰值 168,808,448 字节。94 份逻辑卷共 100,442,365,952 字节，利用临时硬链接重复读取，取 1 秒保留 1,034 帧。原始输入为 2,805 帧 Livox 点数据，按 19 字节字段无损封入 PointCloud2，时间、序号、点字节逐条通过。并非 100 GB 独立采集。 [日志](evidence/volume-endurance.log)

### stream-asan · Windows 工作台

加入 SQLite 消息头部分读取后再次用 AddressSanitizer 编译、运行全部 25 项非桌面测试和跨窗口并发检查。验证主键与 rowid 不同、显式 _rowid_ 列、WITHOUT ROWID 表三种 SQLite3 布局。Ubuntu CI 增加 UBSan 和 TSan 配置，未在本机执行。 [日志](evidence/stream-asan.log)

### volume-stream · Windows 工作台

A12 复验同一 17 物理、94 逻辑分卷。全量转换 577.344 s，峰值 169,377,792 字节。先读 SQLite3 消息头后，94 卷 1 秒区间转换实测 19.797 s，峰值 153,858,048 字节。旧版同任务 1,085.579 s。负载和缓存未固定，仅比较实际观测。两轮各 47,685 和 1,034 帧的点字节、时间与序号全部核对。 [日志](evidence/volume-stream.log)

### stream-source · Windows 工作台

真实 Bag 重新转换，原样 61,680 条，3 路共 1,128,020,448 字节。离线 SDK 仅 IMU 读取 56,069 条且图像和点云零解码。独立源读取器逐条核对原始负载、时间、序号和 Livox timebase。PA-LVIO 接入读取 56,064,096 点，缺前置 IMU 两条，未改时。 [日志](evidence/stream-source.log)

### stream-checked · Windows 工作台

最终 Windows 工作台 Release 30/30，125% 与 150% 窗口回归通过。调整导出报告列宽，完整显示测试记录纳秒值，默认仅显示文件名，鼠标悬停可查路径。导出结果经迁移 SDK 独立消费者核对。 [日志](evidence/stream-checked.log)

### cache-steady · Windows 工作台

S10 在大分卷任务结束后重跑。5 种负载、1/2/4/6 线程、冷暖缓存各 3 轮共 120 组，逐个验证 IMU、图像和点云计数，生成 40 行汇总表见 [性能表](PERFORMANCE.md)。此批小帧暖读 1 线程均最快，6 线程吞吐下降 25.4% 至 55.4%。冷读使用新建文件和非缓冲写入，未清空设备缓存。 [日志](evidence/cache-steady.log)

### stream-package · Windows 工作台

新建 dist/SensorStudio-Windows-Streaming，旧版不覆盖。附本机 VS 2022 的 x64 Release CRT，核对 44 个程序与动态库的依赖。中文及空格目录下只读样本的 CLI 指令完成，逐文件 SHA-256 不变。交付包的 PA-LVIO 输入适配器在真实文件上读回 61,680 条。 [日志](evidence/stream-package.log)

### stream-consumer · Windows 工作台

下游工程从交付包重建、迁移 SDK 的 5/5 测试和 Qt 隔离路径启动通过。GUI 与包内 CLI 转换结果逐条对照通过。 [日志](evidence/stream-consumer.log)

### bounded-hour · Windows 工作台

新版在 GTX 1050 Ti 隐藏原生窗口连续循环真实三路录制 3,600.082 秒。完成 112,199 次视图提交，100 次随机定位 P50/P95 为 35.12/49.14 ms。峰值工作集 381,161,472 字节，0 次解码错误。10 秒采样曲线见 bounded-memory.csv。 [日志](evidence/bounded-hour.log)

### endurance · Windows 工作台

分窗优化前的 Windows 基线连续回放 7,200.298 秒，224,896 次视图更新，零解码错误。新版另见 bounded-hour.log。A12 依据 §11 的实测和未执行项披露要求通过。未测 1080p、20 万点组合和 10 GB NVMe 首屏。A11、A15、S12 需要其他目标平台，A13 需要干净主机，A14 需带设备与场景信息的采集，S11 还需完整模糊输入与 UBSan、TSan 验证。 [日志](evidence/endurance.log)

### ui-final · Windows 工作台

按 reference/SensorStudio_V0.5.html 对照重排 Qt 6 Widgets。数据浏览含三视图、通道属性、分轨播放和折叠裁剪，原始数据分析为整页。导入与映射、诊断、格式转换、JPEG XL 拖动对比、导出均使用居中浮窗。初始状态遵循 §2.1，真实通道替换原型示例。映射、选区和保存动作按实际业务保留，未声明逐像素一致。

Windows Release 构建完成，CTest 30/30。首次 150% 缩放时分析页多出 19 个逻辑像素，调整图表最小尺寸后，125% 和 150% 的七个界面尺寸均通过。随包 Bag 整包 517 条与独立消费者逐条一致，归档区间 [0.5, 1) 秒五路 127 条。另测 [单相机、四相机、IMU、多雷达](evidence/ui-layouts.log) 和 1920×1080 原生 OpenGL 读取现场三路 field9.sbin。未安装新环境，未补作 Linux 或干净主机验收。

[导入](evidence/chooser.png) · [映射](evidence/import.png) · [工作台](evidence/viewer.png) · [分析](evidence/analysis.png) · [诊断](evidence/diagnostics.png) · [转换](evidence/conversion.png) · [试压](evidence/compare.png) · [导出](evidence/budget.png) [日志](evidence/ui-final.log)

### ui-package · Windows 工作台

SensorStudio-Windows-Visual 已在隔离 PATH 下从包内启动 Qt 并运行 CLI，独立安装消费端 5/5。现场 field9.sbin 通过适配示例读取 61,680 条记录，含 56,069 条 IMU、2,806 帧相机和 2,805 帧点云。未对接外部估计器。 [日志](evidence/ui-package.log)

### perf-final · Windows 工作台

Windows Release 31/31 通过，含新增的诊断切页、重启、区间变更、时序升级完整、损坏回退及文件时间变更测试。125% 与 150% 缩放、桌面导出与 517 条独立读取对照通过。ROS 1 Bag 目录先显示，复用本地源索引和时间线。诊断自动保存到会话和本地，来源、映射、时基、阈值及选区匹配时直接复用。时序检查与完整分析分别标明范围。点云首帧后默认锁定中心与比例，回放按源时间更新。

约 1.14 GB 的真实 Bag 在无应用缓存时 77 ms 可见目录，7.406 秒时间线就绪，重开为 160 ms。首次时序诊断 46 ms，切页返回 5 ms，重启复用 18 ms。field9.sbin 完整分析两次单测分别为 223.41 秒与 45.85 秒，357 条事件一致。系统文件缓存和负载未隔离。[时序与复用](evidence/perf-fresh-index.log) · [全量对照](evidence/perf-equivalence.log) · [显卡播放](evidence/perf-play.log) [日志](evidence/perf-final.log)

### perf-package · Windows 工作台

SensorStudio-Windows-Fast 包在隔离 PATH 下启动 Qt 工作台并完成命令行测试。随包 SDK 独立构建消费端 5/5 通过，桌面输出 517 条逐项一致。适配示例从现场 field9.sbin 读取 61,680 条，含 IMU 56,069 条、图像 2,806 帧、点云 2,805 帧。未安装额外环境，未验证其他平台或外部估计器。 [日志](evidence/perf-package.log)

### Windows Fast 需求核对

对照 V2.0 任务书、V0.5 原型和发布包，完成[差异报告与复现命令](AUDIT_FAST.md)及[八页截图对照](UI_AUDIT_FAST.html)。Edge 离线检查 8 个页面、16 张原尺寸图片与 3 个视图切换控件通过。[15 项 Windows 回归](evidence/audit-fast.log)全部通过，36.35 秒。[发布版命令行实测](evidence/audit-cli.log)复现相对时间起点、默认方案和任务书示例参数差异。A18 需补部分勾选后进入试压再返回的用例。保留原验收状态，未改程序和发布包。下一步先统一分析选区原点并保留导出草稿。未新增 Linux、干净主机或现场验收。

### range-ui · Windows 工作台

修复同一映射内单流与整包的相对分析起点，按选中时基或显式 Header / record 重新计算，复用 SlamBin 索引。CLI 直接转换默认无损归档，可显式用 --preset original。支持任务书 --distances 1,2,3 --include-reversible。试压保留原导出窗口及通道、区间、等级、采样数，应用时只改方案。

[旧版失败](evidence/range-baseline.log)使用更晚开始的 IMU 通道，30 ms 区间曾为 6 条和 2 条。cmake --build --preset windows 后 [核心 7 项](evidence/range-core.log) 通过，[真实三路文件](evidence/range-field.log)前 10 ms 所选时间均为 0 条、record 均为 2 条。ctest --preset windows -R ^desktop$ 实际操作试压取消与应用，导出两路 107 条。下一步改进 IMU 映射及界面。Linux 与跨机验证仍未执行。 [日志](evidence/range-ui.log)

### mapping-ui · Windows 工作台

新增 IMU 文本可视化映射和最近文件菜单，支持有表头按名称、无表头按列号、显式单位、模板载入与另存。ROS 图像可按原声明锁定尺寸、编码、步长与字节序。Windows 构建与 ctest --preset windows -R ^desktop$ 通过。Qt 实际输入 fixtures/imu.csv 输出与 imu_expected.bin 逐字节一致。无表头反序列测试从[旧版失败](evidence/imu-baseline.log)到[五项通过](evidence/mapping-core.log)。下一步调整诊断角标、字段与分析交互。 [日志](evidence/mapping-ui.log)

### detail-ui · Windows 工作台

点云预览增加字段名、类型、数量、偏移、样例与映射表。分析页增加选区与全段指标差、源图与灰度直方图、常用趋势快捷切换，诊断显示相对时刻和疑似缺失数。cmake --build --preset windows --target studio_test，desktop 和 desktop_cache 通过。trial.bag 中选区 97 条 IMU、全段 397 条。下一步优化区间处理及试压性能报告。 [日志](evidence/detail-ui.log)

### bench-core · Windows 工作台

SlamBin 区间提取按索引筛选，桌面单流提取、试压和容量估算直接复用本次工作台原点，避免每次为选区新建完整时间线。CLI compare 新增 --benchmark。Windows ctest --preset windows -R '^(windows_features|jobs|native|range_consistency)$' 4/4 通过。field9.sbin 相机 cam0 八帧，种子 17，单源四帧并行编码与校验，可逆及 D1、D2、D3 均处理 8 帧，日志末尾按档位、成功数、帧率、源帧随机读取 P95 毫秒及进程峰值 MiB 列出。未测四台独立相机并行试压。后续核对桌面批量记录、包内命令及 SDK 安装消费端。 [日志](evidence/bench-core.log)

### workflow-final · Windows 工作台

cmake --build --preset windows 及 ctest --preset windows --output-on-failure 在 Windows x64 通过 32/32，70.14 秒。新增批处理失败隔离、记录与脱敏统计检查，验证实际输出 517、127 和 107 条。python tests/desktop_scale.py 执行 125%、150% 缩放，七个界面均通过。tests/parity.py 对照独立消费者通过。[额外实测](evidence/workflow-extra.log)核对图像步长冲突、原样导出与选择试压档位。当前环境仍未验证 Linux、外部估计器、干净主机、两类指定现场。下一步验证便携包与 SDK 迁移。 [日志](evidence/workflow-final.log)

### workflow-package · Windows 工作台

python tools/package_win.py dist/SensorStudio-Windows-Workflow 后执行 verify-dlls.ps1、tests/package_cli.py、verify-package.ps1 与 tests/parity.py。25 条命令源文件哈希不变，独立 SDK 消费端通过 5/5，桌面导出 517 条逐条一致。算法输入读取 field9.sbin 61,680 条，2 帧缺前置 IMU 覆盖，没有等待末尾 IMU 的帧。仅验证输入接口。[GTX 1050 Ti 单独复测](evidence/workflow-gpu-repeat.log) 100 次定位 P95 62.81 ms，10 秒 583 次界面更新，零解码错误。后续在 Windows 继续补本地消息定义与通用字段映射、模板冲突分类及四路独立相机并行试压。 [日志](evidence/workflow-package.log)

### smooth-final · Windows 工作台

本地项目已接入公开源码仓库 [Torchmm/SensorStudio](https://github.com/Torchmm/SensorStudio)，实采、离线原型、构建产物及本机证据留在本地。全新源码目录用 tools/bootstrap_samples.py 生成测试输入。本机验证 ROS 1、ROS 2 各 518 条，重新生成的 CDR 参考全量 517 条与裁剪 127 条逐字节匹配。未安装 imagecodecs，完整生成器的 JXL 部分与远端 CI 尚未验证。

A09 增加按可见相机复用图像、合并超时刷新、ROS 1 Bag 最近数据块窗口，最多额外 8 块、12 MiB。cmake --build --preset windows 与 ctest --preset windows --output-on-failure 通过 32/32，54.65 秒。覆盖四画面同一时刻重复刷新不重新解码、六相机翻页、120 次切换与数据块淘汰字节核对。tests/desktop_scale.py 在 125%、150% 各通过七个界面，独立消费者一致性 517 条。Qt 离屏环境提示缺字体目录和部分窗口属性支持，未阻塞测试。

tests/view_speed.py 使用 Windows OpenGL、GTX 1050 Ti、真实 Bag 与同源 field9.sbin，分别随机定位 100 次再连续播放 20 秒。[改前](evidence/smooth-base.log) → [改后](evidence/smooth-gpu.log) Bag 工作台更新 P99 34.35 → 32.12 ms，最大 200.51 → 81.70 ms，平均 52.42 → 62.13 次/秒，超过 50 ms 仍为 2 次。SlamBin 更新 P99 35.49 → 27.91 ms，最大 50.31 → 49.25 ms。改后两次均无解码错误。新建应用缓存，未隔离操作系统文件缓存，指标为控件接收更新间隔，非硬件呈现帧率。冷启动首次画面 16.21 秒，仍需优化。使用 rosbags 独立检查[原始 Header](evidence/smooth-header.log)，20 秒内相机 200 条、194 个不同时刻，6 个约 200 ms 间隔与 [.sbin 索引](evidence/smooth-source.log) 一致。保留原始时间与重复记录。后续复测高负载及长时播放。 [日志](evidence/smooth-final.log)

### smooth-package · Windows 工作台

Windows 本地预览包 SensorStudio-Windows-Smooth 已核对主程序与 Release 的 SHA-256 一致。tools/verify-dlls.ps1、tests/package_cli.py、tools/verify-package.ps1、tests/parity.py 和隔离 PATH 下的 Qt 离屏启动通过。25 条命令未改变输入哈希，独立 SDK 消费者 5/5，S09 桌面、CLI 与独立程序 517 条一致。sbin_fusion 读取现场 61,680 条记录，2 帧缺前置 IMU，未改动 SDK 交付顺序。 [日志](evidence/smooth-package.log)

### ORBVI-4P · ROS 2 ImageGroup 与独立 SDK

- 以 Torchmm/orbvi-4p-driver 的 1f434fe67023c4943c37e39476cee53cc62f774d 版 ImageGroup.msg、ImageFrame.msg 和发布端为依据。按消息类型导入，单物理话题展开为四条独立相机通道。组内验证相机号、时间戳、编码、尺寸、步长和长度，保留组级时钟、序号、曝光和原始 NV12 填充。支持映射及单路导出、彩色和 Y 平面预览、组级分析。组消息回写 ROS 暂不支持。
- 协议 1.1 目录与索引不变。类型 2 增加 nv12 布局。新版独立 Reader 支持原始平面视图、RGB 解码、按源 ordinal 重组四路，以及按时间交付图像组和 IMU。映射不能混用时基。显式有损 JXL 保留原始布局，不能还原原平面。
- Windows Release 的 python tools/check_pack.py、cmake --build --preset windows、ctest --preset windows 全部 34 项和 125%/150% 缩放测试通过。另以 ORBVI_MSG_DIR 指定上游 .msg 重跑 orbvi 与 desktop_orbvi，2/2 通过。逐帧比对 12 组 48 帧与 240 条 IMU，覆盖 CDR 大小端、非紧凑行、无内嵌定义、重命名、损坏消息、重复及缺组、裁剪、别名和通道错序。详见 [回归日志](evidence/orbvi-regression.log)。
- 640×544、10 Hz 四路和 200 Hz IMU 的生成录包，100 次定位 P95 为 32.53 ms。6 秒播放 376 次界面更新，P95 为 26.80 ms，最长 34.33 ms。此处计数为界面刷新，图像源仍为每路 10 Hz。[播放日志](evidence/orbvi-gpu.log)
- SensorStudio-Windows-ORBVI 通过 DLL 依赖检查、命令行指南、隔离 PATH 启动和已安装 SDK 的独立工程测试 5/5。随包示例与重新编译的独立四目程序均读回 32 组、128 张 NV12 和 640 条 IMU，五通道共 768 条完整校验通过。[打包日志](evidence/orbvi-package.log)
- 本次只有按驱动原始定义独立序列化的 ROS 2 SQLite3 测试包。待有设备实录后复测实际采集频率、长录包和现场时钟状态。未新增 Linux 验收结论。

### SlamBin 1.2 · 时间块、全局与传感器索引

- 基线工作树 43fc03c。1.1 已有源序、传感器时间及全局时间索引，其负载按通道排列。依本次升级要求，1.2 改为时间交错负载、受 CRC 保护的块目录，每条时间索引显式记录块号。新写入使用 1.2，Reader 双版本读取。SDK CMake 包版本 1.2.0。使用 [迁移命令](GUIDE.md) 可从原文件无重编码复制，旧版 SDK 需要升级。
- Writer 先暂存各路负载，以所选时间、传感器 ID、原序号排序，分块复制后生成索引并完整校验。默认 1 秒或 64 MiB，单帧超限独占。源序号和未排序时刻仍可从原序索引取得。共享目录和两级时间索引相互核验。封存阶段需同时容纳暂存负载和最终文件，容量估计另列块表。详见 [1.2 协议](../sdk/docs/SlamBin_v1.2.md)。
- 基线 python tools/check_pack.py、SDK 3/3、独立消费者 5/5 通过。[基线](evidence/v12-baseline.log) 新版 cmake --build --preset windows、ctest --preset windows、125%/150% 缩放与标准库 C++ IMU 示例复测通过，Windows 共 35/35。单独 cmake -S sdk 构建测试 13/13。跨版本互读、物理字节、同刻跨块、未知块引用、破坏后重新封 CRC 等由 tests/chunks.py 和 sdk/tests/writer.cpp 覆盖。[全量](evidence/v12-final.log) · [独立 SDK](evidence/v12-standalone.log) · [互读](evidence/v12-installed.log)
- tests/field.py 对现场 ROS 1 录包 1,138,658,121 字节全量原样转换。输出 1,128,036,232 字节，281 块，56,069 条 IMU、2,806 帧 JPEG、2,805 帧 Livox 共 61,680 条。独立对照所有源负载、时间、原序号和 Livox timebase。纯 IMU 读取图像和点云解码为零。独立融合示例有两帧缺少前置 IMU，未补样。[转换与核验](evidence/v12-field.log)
- tests/view_speed.py 对同一 1.2 文件定位 100 次，P95 为 24.88 ms。约 10 秒播放的 625 次界面更新 P95 为 23.15 ms，最长 37.79 ms，无读取错误。这些是本机实测，不代表所有磁盘或采样率。[播放](evidence/v12-desktop.log)
- tests/large_offsets.py 的 1.1 和 1.2 稀疏文件均通过完整核验，末帧和索引均在 4 GiB 之后。[大文件](evidence/v12-large.log) Windows 包 SensorStudio-Windows-SlamBin12 含双版本样例、协议和安装版 SDK。45 个 PE 依赖、29 条指南命令、隔离 PATH 启动与重新编译的独立测试 6/6 通过。[发布验证](evidence/v12-package.log)
- 仅使用已有环境。额外的 tools/test_codecs.py 因缺少 Python imagecodecs 未运行，Windows C++ 编解码、JXL 裁剪和跨版互读测试已通过。Ubuntu 与 ARM64 本轮未实测，A15 等跨平台结论保留原状态。后续复测 Linux 双版本兼容、大录包长时间运行和现场 ORBVI 数据。

### 导出数据集 · 容量估算提速

- 在 08b0b28 的 estimate 路径复现。默认只试压 8 帧，但统计原始负载会逐帧解码所有选中的非 IMU 记录，并且重复读取时间。现场录包有 2,805 帧 Livox，合计 56,064,096 个点。工作台现在复用同一映射和时间基准的索引，建索引时同步记录常见 ROS 图像、PointCloud2 和 Livox 的实际负载长度。SlamBin 使用已存长度，四目消息共用组内长度。头部太长或布局不适用时保留解码回退。
- 估算结果按源文件指纹、映射和通道、区间及起点、压缩参数、样本数和源选项保存。重复估算和导出前检查可复用结果。试压仍按原算法选帧，正式导出保持完整校验。已有 ROS 定位和时间缓存首次升级时会重建，SlamBin 协议保持 1.2。
- 现场 ROS 1 工作台默认无损估算 291 ms，点击导出时读取估算 10 ms，重启后估算 15 ms。与旧版相同的全量、5 秒选区分别得到 567,900,530 和 10,087,100 B。独立检查已存 1.2 文件的估算用时 34 ms。详见 [测试口径和计时](PERFORMANCE.md)。
- Windows Release [36 项回归](evidence/estimate-regression.log) 全部通过，另测两档缩放和样本核验。[专项复测](evidence/estimate-cache.log) 覆盖 ROS 1、ROS 2、SlamBin、超长 CDR 头、缓存损坏、选项变化、四目序列化数据。没有 ORBVI 实机录包，本轮未在 Linux 执行。
- [Windows 预览包 SensorStudio-Windows-QuickEstimate](evidence/estimate-package.log) 已用隔离 PATH 检查 45 个 PE 文件、29 条命令、独立消费者 6/6 和桌面启动，并用包内 CLI 全量校验现场 61,680 条记录。保留原有 Windows 包。

### 导出数据集 · IMU 前右下转前左上

- 在 000b235 上新增逐路 IMU 换轴复选框。默认关闭，只作用于本次导出。关闭通道同步清除该项。支持从 ROS、文件、SlamBin 导出和裁剪，单流 BIN、CSV、TXT 也可选择。修正单流保存时隐藏的有损确认框对无损输出的拦截。直接 convert 和 clip 支持按输出名指定 `--imu-frd-to-flu`。
- 小端 56 B 记录仅翻转 ay、az、gy、gz 的符号位。时间、原序号和其他传感器不变。机体系绕 X 轴旋转 180°，世界系不变。同步更新可用的姿态、协方差及 frame_id。SlamBin 记录原 frame_id、imu_frame 和 imu_transform。禁止重复转换本软件已标记为 FLU 的数据，不合并标记不一致的同名 IMU。裸文件无轴标记，需由使用者确认来源。
- [现场核对](evidence/imu-axes-field.log) 通过工作台选中真实 ROS 1 录包的 IMU，导出 56,069 条。用独立 ROS 解析逐条检查六轴、Header、记录时间、选用时间和序号，Python 对照索引与 CRC，SDK 独立回放全部记录。此测试验证换轴运算，未判断实机安装方向。
- [Windows Release 回归](evidence/imu-axes-regression.log) 共 37/37 通过。tests/imu_axes.py 检查默认关闭、取消通道、双 IMU 分别选择、ROS 1/2、已压缩文件、单流按钮、裁剪、协方差不可用值及重复转换保护。另测 125% 和 150% 缩放。 [新版 Windows 包](evidence/imu-axes-package.log) SensorStudio-Windows-ImuFLU 已通过 31 条命令、独立消费者 6/6、现场文件完整校验与隔离 PATH 启动。SlamBin 仍为 1.2，SDK 接口未改。本轮仅在已有 Windows 环境实测。

### Windows 实测 · 导入与导出提速

- 对比 6dcc2fb。ROS 1 读取按段跟踪文件位置，合并顺序读取，校验常见消息头时直接解析字段，其他顺序保留通用解析器。Livox 小端紧凑点直接复制，CDR 补齐字节单独跳过，保留大端解码与点时刻溢出检查。
- 工作台按通道、时间来源和时钟域复用导入索引。未命中的通道按物理位置合并读取时间。导出仍核对入选帧的时间戳。图像与点云最多同时处理 4 个压缩任务，排队输入负载合计限制 64 MiB，超限单帧独占。此限额不包含编码库工作区、解码像素及暂存文件缓存。读源与写盘由同一线程管理，保持通道源序。
- Writer 暂存一次图像编码，整路不能获益或不支持时只重读受影响的通道。复用大帧 CRC 计算通道及时间块校验，最终文件仍独立完整校验。Windows 暂存文件使用短期缓存和关闭删除标记。SlamBin 1.2 协议及既有读取接口不变。
- 现场 1.14 GB ROS 1 录包，无应用缓存且系统文件缓存已预热，四轮导入中位数 1.178 s 降至 0.503 s。全量无损归档 102.82 s 降至 34.94 s。整包和前 20 秒、原样和无损共四组输出 SHA-256 均与旧版一致。详见 [环境、计时口径和结果](PERFORMANCE.md)。
- [Windows 回归](evidence/io-regression.log) 37/37、[独立 SDK](evidence/io-sdk.log) 13/13、[Windows 预览包 SensorStudio-Windows-FastIO](evidence/io-package.log) 31 条命令、6/6 消费端、隔离启动及 61,680 条完整读回通过。测试覆盖时间索引失配、压缩中取消、试压回退、两种字节序、极值和截断。Ubuntu 与 ARM64 本轮未实测。

### Windows 部署目录初始化

- `tools/stage-win.ps1` 在复制 DLL 前创建 `Release` 和 `platforms`、`imageformats`、`styles`。遇到同名文件立即停止并报告路径。脚本使用带 BOM 的 UTF-8，兼容 Windows PowerShell 5.1 的中文报错。
- Windows PowerShell 5.1 和 PowerShell 7.6 分别在含中文、空格的路径上验证。首次部署各复制 36 个 DLL 和 5 个 SDK 程序，重复部署后所有文件哈希一致。用文件占用 `Release` 时，两版均按预期报错，原文件哈希不变。
- 隔离 PATH 后，两份部署均读回 SlamBin 1.2 样本的 397 条 IMU、80 帧图像和 40 帧点云。样本检查、独立 SDK 13/13 和消费端 6/6 通过，见[回归记录](evidence/stage-win-readback.log)。S12 的干净主机验证仍待完成。

### Windows 实测 · Livox 逐点时间基准

- 导出数据集时，ROS 1、ROS 2 的 Livox CustomMsg 和已有 SlamBin 的 Livox 通道均可单独选择原始 timebase 或 ROS Header。默认保留已有模式。Header 模式按帧写入有效基准并保留原始值，重新打开可恢复。未改帧时间、逐点偏移、点云编码和 SDK 读取接口。
- 导出界面后台抽查首、中、末帧。写入时逐帧统计原始 timebase 与 Header、所选基准与帧时间的偏差，阈值为严格大于 1 秒。缺失、负数或不安全的 Header 不能用于逐点基准。混合基准的同名通道合并时会拒绝。见[时间用例](evidence/livox-time.log)。
- [现场数据](evidence/livox-field.log)分别从 ROS 1 录包和已有 1.2 文件导出前 3 秒。30 帧原始基准均比 Header 晚约 37 秒。改用 Header 后基准超差 0 帧。两个入口导出的点云存储字节、帧时间、原序号和原始 timebase 一致。
- Windows x64 Release [完整测试](evidence/livox-windows.log) 38/38、[独立 SDK](evidence/livox-sdk.log) 13/13、[包外消费者](evidence/livox-consumer.log) 6/6 通过。使用正常 Windows 临时目录，令 `QT_FORCE_STDERR_LOGGING=1` 供 Qt 日志断言读取。另测 [125% 和 150% 缩放](evidence/livox-scale.log)与[便携包依赖](evidence/livox-dlls.log)。此版本未新增 Ubuntu 实测。

### Windows 实测 · 导出封存并行校验

- Writer 封存分为排序、写时间块、生成索引、核验结构和索引、CRC 与逐帧解码、提交。导出状态栏显示当前阶段和可计数的进度。完整核验后才发布，取消和失败都清理未发布文件。
- 已有 SlamBin 的原样负载按时间顺序直接复制，复制时检查源 CRC。Livox 时间基准变更仍保留点云字节，IMU 轴向转换继续写入转换后的数值。封存核验对同一记录只取一次存储字节，按预算并行解码图像和点云。补充 CRC 正确但图像内容损坏、取消、源记录损坏、单次读取与进度回调测试。
- Windows x64 Release [应用回归](evidence/seal-windows.log) 38/38、[独立 SDK](evidence/seal-sdk.log) 13/13、[关闭图像、点云与 Replay](evidence/seal-min.log) 2/2、[包外消费者](evidence/seal-consumer.log) 6/6 通过。另测 [125% 和 150%](evidence/seal-scale.log)、[便携包依赖](evidence/seal-dlls.log)及[实际读回](evidence/seal-readback.log)。未新增 Ubuntu 验证。
- [交替实测](PERFORMANCE.md)同一份 5.5 秒双目、IMU 和 Livox 选区导出中位数从 12.005 秒降至 4.322 秒。全通道和两个子集的文件 SHA-256 分别相同。[桌面 60 秒选区](evidence/seal-gui.log)逐条核对 13,784 条记录和 ROS Header 逐点时间基准。未计时整份长录制。
