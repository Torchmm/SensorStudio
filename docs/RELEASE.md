# SensorStudio Windows x64 本地预览版

本次从 M0 顺序推进到 M9。核心导入、映射、转换、校验和独立读回已运行。验收矩阵 30 项中 24 项通过，4 项受阻，2 项未完成全部验证。当前仅供本地试用。

当前包为 SensorStudio-Windows-ParallelExport。请从新版 bin 目录启动 sensorstudio_gui.exe。旧包保留在原目录。

## 导出时并行校验

默认启用。导出过程中分阶段显示写块、索引和解码进度。封存时并行解码图像和点云，复用已核验的字节。裁剪已有 SlamBin 时直接复制未改变的负载。保留逐帧校验、错误中止、取消与拒绝覆盖。格式仍为 SlamBin 1.2。Windows 同一段 5.5 秒真实双目、IMU 和 Livox 数据三次导出的中位耗时从 12.005 秒降至 4.322 秒。[测量范围与限制](PERFORMANCE.md)

## Livox 逐点时间基准

在“导出数据集 → 导出通道”中，Livox 可逐通道选择原始 timebase 或 ROS Header。导出前抽查首中末帧，导出报告统计选区内逐帧偏差。原始数据只读，Header 模式另存每帧的原始基准，支持重新导出还原。详细行为见[操作指南](GUIDE.md)。

## 导入和导出提速

- 减少 ROS 1 Bag 扫描中的文件定位和消息头解析。Livox 的小端紧凑点可直接复制，ROS 2 对齐填充单独处理，保留大端路径与时间溢出检查。
- 工作台选区导出复用时间索引。图像和点云并行压缩，保留各路原序，图像试压成功后直接使用已校验的编码。整路回退、取消和最终完整校验仍然生效。
- 文件协议保持 SlamBin 1.2。旧文件可直接打开，现有读取程序无需重新编译。使用新增 Writer::resolveImageTrial 的程序请使用本版 SDK 头文件和库。详见 [实测记录](PERFORMANCE.md)。

## IMU 坐标系转换

- “导出数据集”支持按通道选择前右下 (FRD) 到前左上 (FLU)。默认关闭。选中后，加速度和角速度的 Y、Z 分量反号，X 和时间戳保持不变。
- 支持从原始输入导出、裁剪已有 SlamBin 文件以及单通道 BIN、CSV、TXT。回执及 SlamBin 通道标有转换信息。已标记为 FLU 的通道不可重复转换。完整约定见 [使用指南](GUIDE.md)。

## 导出容量估算

- 使用导入时建立的时间索引和消息长度，按所选范围核算载荷、索引和时间块。相同条件下，点击导出或重开程序会复用已完成的估算。首次使用新版时，旧的本地索引会重建一次。无需重新转换已有文件。
- 试压比例仍从实际抽样得出。原始数据、导出编码和 SlamBin 文件协议保持不变。详见 [性能记录](PERFORMANCE.md)。

## SlamBin 1.2

- 跨传感器负载按时间分块，保留各传感器独立时间索引和原序号索引。全局索引与磁盘顺序一致。Windows 包内附 1.1、1.2 示例和 SDK 1.2.0。
- 旧文件可直接读。所有写入均为 1.2，旧读取器需升级。默认每块 1 秒、64 MiB，遇到超大单帧时单独存放。CLI 与 SDK 支持自定义。参见 [操作与迁移](GUIDE.md)。
- Windows 现场 Bag 61,680 条记录经独立逐条核对，输出 281 块。1.1 和 1.2 均通过跨 4 GiB 稀疏文件测试。未新增 Ubuntu 或 ARM64 验收结论。

## ORBVI-4P 自定义 ROS 2 消息

- 直接读取 SQLite3 录包中的 ImageGroup，每条消息展开四路 NV12。支持四格预览、Y 平面显示、组序号及曝光分析和保留原始平面的 .sbin 导出。详见 [使用指南](GUIDE.md)。
- 随包提供 examples/orbvi.yaml、支持 NV12 的独立 SDK 和 sbin_orbvi.exe。读取原始四目可选同域 IMU。旧 SDK 需更新。
- 按驱动 1f434fe 的两份原始 .msg 生成 ROS 2 CDR 测试数据。尚无硬件实录可核验。本次范围为离线 ImageGroup 导入与 SlamBin 读写，不含在线订阅及自定义组消息回写 ROS。

## 上一版播放更新

- 连续播放按相机分别复用当前画面。避免同一帧重复解码和重绘。IMU 曲线与当前图像或点云读取不同的 Bag 数据块时，额外保留最多 8 块、12 MiB。解码期间到期的刷新请求合并到最新位置。
- 在 GTX 1050 Ti 上对真实 Bag 与同源 .sbin 各随机定位 100 次，再播放 20 秒。Bag 界面更新最大间隔由 200.51 ms 降至 81.70 ms，仍有两次超过 50 ms。平均每秒更新 62.13 次。.sbin 最大间隔为 49.25 ms。两次测试均无解码错误。数据来自[更新前](evidence/smooth-base.log)和[本次复测](evidence/smooth-gpu.log)，衡量控件收到数据的间隔，未测显示器实际呈现时间。Windows 文件缓存状态和其他负载可能造成波动。
- 在[原始 Bag 的相机时间戳](evidence/smooth-header.log)中，前 20 秒有 6 处约 200 ms 的间隔，转换后时间戳一致。当前时间轴按真实时间推进，遇到此类间隔会保持上一帧。SDK 和导出保留所有选中记录。

## 上一版 Workflow 的 Windows 更新

- 统一单通道和整包分析的相对区间起点。真实 field9.sbin 前 10 ms 在选定时间下均为 0 条 IMU，record 下均为 2 条。[现场文件复测](evidence/range-field.log)
- 导出草稿在试压应用或取消时保留。两路 [0.5, 1) 秒 107 条，五路 127 条。[桌面回归](evidence/range-ui.log)
- 新增 [IMU 列映射](evidence/imu-editor.png)、[选区对照](evidence/imu-detail.png)、[相机与直方图](evidence/camera-detail.png)、最近数据集、任务记录和失败项重试。CLI 直接转换默认 archive，显式 --preset original 选原样模式。
- [试压加测](evidence/bench-core.log)使用现场单相机 8 帧，四任务并发编码校验。并非四台独立相机同步负载。系统缓存未隔离，随机读原文件与内存解码单独计时。
- [发布包回归](evidence/workflow-package.log)包含只读样本的 25 条命令、独立安装消费端 5/5、517 条跨程序核对与隔离 PATH 离屏启动。PA-LVIO 类输入接收器从 field9.sbin 读回 61,680 条，其中 56,069 条 IMU、2,806 张图像与 2,805 帧雷达。两帧起点早于首条 IMU，missing_before 为 2，末尾 awaiting_imu 为 0。未补帧或改写时间。
- Windows 原生 OpenGL 读取同一 .sbin，GTX 1050 Ti 两次 100 次随机定位及 10 秒回放均无解码错误。与其他回归并行时 [P95 为 198.79 ms](evidence/workflow-gpu.log)，[单独复测为 62.81 ms](evidence/workflow-gpu-repeat.log)，界面平均更新 58.25 次/秒，雷达仍按真实约 10 Hz 更新。机器负载影响测量。
- 尚未补齐任意自定义 .msg / .idl 依赖加载、通用嵌套字段编辑和全部模板冲突汇总。原型排版仍有差异。任务记录暂不支持任意单任务中间位置恢复。

界面参考 SensorStudio_V0.5.html，用 Qt 6 Widgets 实现。数据浏览和原始数据分析使用整页。导入、通道映射、诊断、转换、压缩对比与导出使用居中浮窗。首次启动按任务书 §2.1 显示空工作区，可显式打开随包示例。导入后，画面、通道、数据量、异常、压缩参数与可用操作取决于实际文件。保留真实转换、模板、定位、检验及保存功能，文字与演示版有相应差异。

## 导入、诊断与播放

约 1.14 GB 真实 ROS 1 Bag 在无应用缓存的一次测试中，77 ms 可见话题，7.29 秒完成源扫描，7.406 秒时间线就绪。重新打开后时间线就绪用时 160 ms。首次时序诊断 46 ms，切换到转换页面再返回 5 ms，重启后复用 18 ms。各耗时不含人工操作，系统文件缓存未清空。并行构建时首次时间线也曾耗时 36.205 秒。[切页与重启测试](evidence/perf-fresh-index.log) · [有负载时](evidence/perf-sequential.log)

首次时序诊断不解码传感器内容。点击“完整诊断”检查图像、点云及 IMU 内容。约 1.13 GB 的 field9.sbin 命令行完整分析单次计时从 223.41 秒降到 45.85 秒。两次系统负载和磁盘缓存不同。357 条事件的类型、源序号和时间戳一致。[原版](evidence/perf-before.log) · [新版](evidence/perf-after.log) · [结果对照](evidence/perf-equivalence.log)

点云默认固定首帧取景。GTX 1050 Ti 实测 100 次跳转与连续 10 秒播放零解码错误。每秒 53.68 次界面更新，雷达源约 10 Hz。[回放日志](evidence/perf-play.log)

## 支持范围

| 目标 | 本轮状态 |
|---|---|
| Windows x64，MSVC 19.44，Qt 6.8.1 | C++17 Release 实测。Qt offscreen 和 Windows 原生 OpenGL 已实测，GTX 1050 Ti 着色器启动并显示真实数据，[125% 与 150% 离屏窗口尺寸](evidence/smooth-final.log) 通过，长时循环回放通过，跨屏待验收 |
| 独立 CMake SDK 1.0.0，协议 1.1 | 四种构建均已测试。Windows 预览包含 Reader、Writer、Replay、算法输入示例和依赖的 Release 导入库 |
| 可选桥接 | Eigen、OpenCV、PCL 1.15.1 独立构建 15/15。保留原始字段或显式投影 XYZI。详见 [桥接与算法输入](evidence/stream-bridges.log) 和 [安装后独立消费](evidence/win-bridge-consumer.log) |
| Ubuntu 22.04 / 24.04 | 已提供 Ninja 预设和 CI 配置。当前机器没有 WSL 发行版或 Docker，未运行 Linux 构建 |
| ARM64、无人机和管道 | 缺少指明设备和场景的获准数据以及目标环境，未做现场结论 |
| 原生输出 | rosbags 独立适配器。两个方向的标准类型已回读。未用原生 rosbag info 或 ros2 bag info 复核 |

## 可复核的实测

| 验证 | 期望和结果 | 证据 |
|---|---|---|
| Windows 全量测试 | 本轮 32/32，54.65 秒。含读取、写入、回放、六种输入、导入、转换、布局、批处理、原生输出、损坏、诊断和 Qt | [最新 Release](evidence/smooth-final.log) · [跨 4 GiB](evidence/stream-final.log) |
| A01–A07、S09 | 两种 Bag 输入各发现 6 个话题。5 个选中流各输出 517 条，半秒选区各 127 条。GUI 和 CLI 按源序、时刻、字节和布局一致 | [独立校验](evidence/accept9.log) · [独立消费者](evidence/parity.log) |
| A06 | Header 检出 1 次重复、1 次回跳、3 个可疑间隔，估计缺 6 条。记录时刻只检出 1 个可疑间隔，估计缺 3 条 | [Header](evidence/header.csv) · [记录时间](evidence/record.csv) |
| A08、A09、A16、A17 | 四图像路用临时数据库复制实际样本的两个图像通道，合计 597 条。逐档验证时间、序号、二次裁剪和有损授权，另测填充、NaN、损坏输入 | [边界输入](evidence/images.log) · [多路布局](evidence/final9.log) |
| S03、S04、S07、S09 | 2 个并发随机游标、32 轮关闭、慢消费者、定步、取消和回调异常。源码和移动后的消费者工程在 IMU、VIO、LIO、完整构建通过 | [构建矩阵](evidence/stream-matrix.log) · [单独接入](evidence/portable-sdk.log) · [交付包独立构建](evidence/win-consumer.log) |
| M8 | 批处理故障隔离、恢复、257 条来源对照。ROS 1 同代全量 517、ROS 2 同代裁剪 127，标准类型跨代各 497 | [原生输出](evidence/native.log) · [批任务](evidence/m8.log) |
| M9 | 真实录制共 61,680 条。独立解析源 Bag，核对每条原序号、Header、record、IMU 六轴字节、JPEG 字节、Livox 原始点及 timebase | [转换](evidence/field9.log) · [逐条复测与试压](evidence/win-data.log) |

额外录制输入 1,138,658,121 字节，原样输出 1,128,020,448 字节。首次转换 84.791 秒。元数据解析改为有界预检后直接构建 JSON，减少大量覆盖项的重复扫描。相同输出的纯 IMU 整个进程从 20.486 秒降到 0.253 秒，56,069 条 IMU，图像和点云均零次解码。四线程全流新进程耗时 3.803 秒，含图像 2,806 帧、Livox 2,805 帧。峰值工作集约 1.16 GB，包含映射驻留页。缓存和系统负载未隔离，不作速度承诺。原始录制及对应导出均未打包。

首帧相机和雷达各早于首条 IMU 21.210194 ms 和 20.726442 ms。LVIO 输入接口报告两条缺前置覆盖，末尾未等待后继样本。仅验证输入接口，未计算轨迹、精度或跟踪成功率。

[回放指标](evidence/benchmark.csv) 的 40 行记录来自五种负载 × 1、2、4、6 线程 × 两次新进程。ms 是回放阶段，cpu_ms 为进程 CPU 时间，Windows 计数分辨率可能导致短任务为零。p95_gap_us 是相邻交付间隔分位数。peak_rss 包含映射页。样本很小，第二次四线程全流 25.61 ms、六线程 25.24 ms，但 CPU 从 109.38 ms 增至 203.13 ms。两次运行未清空系统缓存。

## 大文件与数据保真

- 读写沿用 SlamBin 1.1。[四线程读回](evidence/window-reader.log) 覆盖 256 次跨窗口定位、取消、借用字节跨 Reader 析构存活和聚合校验。3.2 GB 分卷转换的峰值工作集从 3,213,115,392 字节降至 [151,003,136 字节](evidence/volume-after.log)。
- [压力测试](evidence/volume-endurance.log) 将 2,805 帧实测 Livox 的每点 19 字节无损封装到 ROS 2 PointCloud2，复用记录得到 17 个物理分卷，共 18,165,108,736 字节，大于 16,959,062,016 字节物理内存。原样完整转换 47,685 帧，输出 18,114,578,608 字节，峰值工作集 161 MiB。94 个逻辑分卷合计 100,442,365,952 字节，1 秒选区输出 1,034 帧，峰值 147 MiB。两组均逐帧核对原始点字节、Header、record 和源序号。逻辑分卷通过临时硬链接复用前 17 个文件，不能代表 100 GB 独立采集。
- [时间索引优化后复测](evidence/volume-stream.log) 重新构造 17 份物理分卷与 94 份逻辑分卷。全量 577.344 秒，峰值 169,377,792 字节。裁剪 19.797 秒，峰值 153,858,048 字节。此前裁剪用时 1,085.579 秒。两次系统负载和缓存未完全控制。
- [本次现场录制复验](evidence/stream-source.log) 转换 226.124 秒。独立读取器逐条核对 61,680 条，适配器收到 56,064,096 点。并发大文件压力期间四线程全流 SDK 回放 55.85 秒，仅 IMU 读取 54.12 ms，未解码图像或点云。
- [磁盘写满](evidence/disk-retry.log) 使用临时 32 MiB FAT16 卷，剩余 20 KiB 时开始写入。空间耗尽返回 5，可用字节为 0，未发布不完整文件，重试完整读回 517 条。独立验证临时卷已卸载。
- [SDK 冷暖缓存表](PERFORMANCE.md) 给出 5 种负载、4 种线程数与 2 种缓存状态共 40 组结果。小帧的并行开销需结合应用实测。
- [可逆 JPEG 实测](evidence/scene-recording.log) 从现场 2,806 帧中选取 6 帧，逐帧校验原 JPEG，独立记录复原和像素解码时间。图像候选按相对特征筛选，实际运动、场景和设备噪声需结合记录背景判断。
- [界面回归](evidence/channel-switch.log) 使用随包两个相机话题复制成六路，验证翻页、选中相机导出目标、IMU 点击定位与连续 120 次切换。桌面报告可从上次导出报告入口保存。

## 工作台性能与操作

- 点击源序间隔曲线的峰谷可以回到发生异常的具体源行。分析使用每组极值各自的实际位置。时间异常可按中文名称或原始事件代码筛选。[验证记录](evidence/speed-rows.log)
- 点云首帧按绘制范围自动取景。可切换俯视、正视、侧视以及固定中心和比例。图例、视角、抽稀均只影响显示。
- 真实 ROS 1 Bag 约 1.14 GB，Qt 离屏启动、扫描、进入工作台、跳转、显隐、截图和退出的总耗时，从旧版单次 36.168 秒变为新版单次 20.958 秒。紧接着再次打开，首个工作台绘制用时 1.644 秒。缓存和其他任务未隔离，三者的测试口径见 [旧版](evidence/speed-base.log) 与 [新版](evidence/speed-bag.log)。
- 纯 IMU 在 397 条记录的裁剪文件上随机跳转 100 次，P95 为 9.48 ms，峰值工作集 47,804,416 字节，图像和点云读取计数均为 0。[IMU 验证](evidence/speed-final.log)

### 真实 SlamBin 图形回放

以下均为本机 GTX 1050 Ti，以 Qt 原生隐藏窗口运行。跳转从发出请求计至窗口抓图完成。连续播放统计视图提交次数，实际显示器刷新率未测。输入 1,128,020,448 字节，三路录制时长 280.606 秒。每轮 100 次随机定位，系统负载与文件缓存未隔离。

| 阶段 | 首次工作台绘制 | 定位 P50 / P95 | 播放时长 | 更新次数 | 峰值工作集 |
|---|---:|---:|---:|---:|---:|
| [索引与缓存修改后](evidence/speed-preview.log) | 2.572 s | 124.56 / 249.66 ms | 120.030 s | 3,210 | 670 MiB |
| [点云取景调整后](evidence/speed-playback.log) | 0.515 s | 26.45 / 33.28 ms | 300.028 s | 9,276 | 1.22 GiB |
| [分窗前基线](evidence/endurance.log) | 1.520 s | 67.57 / 119.27 ms | 7,200.298 s | 224,896 | 1.24 GiB |
| [新版分窗读取](evidence/bounded-hour.log) | 1.123 s | 35.12 / 49.14 ms | 3,600.082 s | 112,199 | 363.50 MiB |

工作集包括文件映射驻留页。各轮均未记录预览解码错误。第二次跨越文件末尾，平均每秒约 30.9 次更新。各次耗时差异不能直接归因于取景改动。测试包含真实 720 × 540 相机和约 200 Hz IMU，未覆盖指定的 1080p、20 万点组合和 10 GB NVMe 首屏，超内存转换见大文件测试。

[分窗前基线采样](evidence/endurance-memory.csv) 共运行约两小时，首次定位 92.88 ms，平均每秒 31.23 次更新。读取 1,468,816 条 IMU、70,958 帧图像和 71,902 帧点云。基线和新版的运行时长与系统负载均不同。

新版 [工作集与私有内存采样](evidence/bounded-memory.csv) 每 10 秒一行。首次定位 49.33 ms，平均每秒 31.17 次视图更新。计入定位过程共读取 749,557 条 IMU、35,546 帧图像和 36,025 帧点云。重复循环，所以读取计数超过源记录数。并发负载包含基线回放和阶段性大文件处理。

## Windows 新增功能

- 桌面提供数据浏览、原始数据分析、数据诊断、格式转换、压缩对比。支持双击放大、点云查点、五种着色、IMU 模长、时间轨和循环播放。单流增加 PCD、XYZI 和 JPEG。可从桌面发起标准 ROS 回写，须单独配置 Python 适配环境。
- A18 的 [载荷核验](evidence/win-trials.log) 使用同一选区 127 条记录，原样、无损、D2、D3 负载分别为 18959、11125、8987、8567 B，索引均为 14224 B。全采样时四组数值与实际负载相同。默认抽样不保证精确，目录和对齐另计。[导出选项](evidence/budget.png)
- SDK 按通道角色向 VINS-Fusion、FAST-LIO 和 PA-LVIO 类接收器输入数据，示例允许替换接收器。未连接外部估计器。核心安装包无可选桥接依赖。

## 尚未通过的验收

- A13 未在干净物理机验证。S11 已通过 [MSVC AddressSanitizer 25/25 和跨窗并发读取](evidence/stream-asan.log) 及 61 组确定性变异。完整模糊输入、UBSan 与 TSan 尚未验收。
- A11、A14、A15、S12 受平台、设备和场景资料限制。未将试验样本当作无人机或管道现场数据。
- 当前分析复用内存和本地磁盘缓存，超大输入分析的峰值仍需单独测量。16 位和 Bayer 保留原样，不做有损试压。外部 SLAM 仅验证输入接口。
- 批量任务使用 JSON 清单，桌面任务菜单和 CLI 均可运行。检查点按成功作业恢复，中断的单作业从头重试。原生适配器只从 Bag 回写已知类型，QoS 等连接属性不迁移。

在含空格的中文临时目录将源副本设为只读，按使用指南执行 25 条命令，全部成功，见 [CLI 运行记录](evidence/smooth-package.log)。

## 交付内容

[操作与接入](GUIDE.md) · [阶段进度](PROGRESS.md) · [验收矩阵](ACCEPTANCE.csv) · [导入](evidence/import.png) · [别名冲突](evidence/conflict.png) · [五路浏览](evidence/viewer.png) · [四相机](evidence/four.png) · [分析](evidence/analysis.png) · [诊断](evidence/diagnostics.png) · [转换](evidence/conversion.png) · [试压](evidence/compare.png) · [导出](evidence/export.png) · [导出报告](evidence/receipt.png) · [线程和缓存](PERFORMANCE.md)

[Qt 离屏部署](evidence/stream-consumer.log) 和 [命令行部署](evidence/stream-package.log) 已在限制 PATH 的条件下运行。预览包内 SHA256SUMS 校验包内文件。第三方许可文本在 licenses，Qt 动态库版本与上游下载地址见 tools/windows-lock.json。仅做本地验证，外发前还需审查运行库、依赖许可和源码提供方式。
