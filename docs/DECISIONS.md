# 工程决策记录

| 编号 | 决策 | 来源与验证约束 |
|---|---|---|
| D01 | 单一多传感器容器 SlamBin 1.1 | 保持独立 C++ 访问和现有文件互读 |
| D02 | 图像独立帧 JPEG XL，点云逐行 Byte Shuffle 再逐帧 Zstd，IMU 原始 56 B | 保留帧序、时间和点云字段。默认无损归档 |
| D03 | 专注于原始数据分析与转换 | 取消标定和时间修正。算法配对和估计器行为归下游决定 |
| D04 | 应用与 SDK 共用一份底层实现，SDK 独立 CMake 构建 | 现有 sdk/ 为起点，源码消费和安装消费分别验收 |

新增记录请注明影响模块、兼容性、选择依据、迁移方案及测试路径。

## M0–M2 新增

| 编号 | 决策 | 验证和边界 |
|---|---|---|
| D05 | C++ 直接解析 ROS 1 v2 物理块和 ROS 2 只读 SQLite，Qt 与 CLI 共用 studio_core | 依照 §04 保留原序。测试 tests/containers.py 包含 BZ2、LZ4、未建索引和分卷 ID 变化。Python 仅用于离线验证和构建准备 |
| D06 | Writer 复用 Reader 的完整校验，暂存文件与目标同卷，禁止覆盖 | Windows 沙箱不允许硬链接，改用不带替换标志的 MoveFileExW。其他系统采用创建硬链接后清理暂存文件，协议不变 |
| D07 | 映射保存为 YAML 1.2 兼容的 JSON，保留 stream_key 和实际 PointCloud2 布局 | 对显式模板按精确类型及话题匹配，有指纹则额外校验。未知点时不推断。tests/import.py 和 tests/desktop.py 验证模板及冲突 |

## M3–M9 决策

| 编号 | 方案与理由 | 兼容性与验证 |
|---|---|---|
| D08 | §07 以帧为单位压缩，按流评估图像回退，首先保留数据语义。点云按行重排，保留填充 | 协议 1.1 不变，原样或已压缩记录可复制。codec_jobs.py 和 layouts.py |
| D09 | §09 条件编译独立 Reader、Writer、Replay、桥接。SDK 静态库导出 CMake 目标，OpenCV 仅应用指标及可选桥接使用 | 原读取接口继续可用，安装包须重新链接。test-sdk.ps1 与 verify-package.ps1 |
| D10 | §08 的 rosbags 路径只用于可选原生回写。输入、分析和 .sbin 仍使用 C++，无 Python 链接依赖 | 独立进程传输有限长 JSON 行及原始消息，不经 shell。native.py 验证重新导入及不支持场景 |
| D11 | §09 元数据深度和分隔符数预检后用普通 JSON 解析器。回调解析在大量覆盖项上耗时过高 | 深度小于 64，每通道最多四百万个结构分隔符。超限提供通道和偏移。mutations.py 及 field-fast.log |
| D12 | §12 使用独立目录打包 Windows 动态运行库、SDK 导入库和头文件，便于移动和离线 A/B 核对 | CMake 消费端只用指定安装前缀重建。仅本地预览，跨平台和现场验收仍需独立证据 |

## Windows 增量实现

| 编号 | 决策 | 验证 |
|---|---|---|
| D13 | 将字节序、字段个数、逐点时间和有损投影规则集中到独立 SDK 的 CloudFields。应用使用帧内借用，SDK 在回调外保留负载所有权 | win-pcl-full.log、win-trials.log |
| D14 | 交互点云使用 Qt OpenGL 顶点缓冲和深度测试。无上下文、离屏或明确要求时采用带深度缓冲的软件绘制 | win-plus.log、win-release.log |
| D15 | 单独保留诊断的时间事件和数值候选。汇总界面组合两类，CLI 单流 events 字段保持兼容 | analysis、windows_features |
| D16 | 在范围选取、估算和导出子集前保留全部启用通道的共同起点。试压与下载使用独立帧编码器 | trial_export、desktop |
| D17 | 导入草稿与已接受的映射分离。确认后创建工作台，取消回到原数据集。已定义通道的 SlamBin 可直接打开。浏览页时长按所选通道时间索引计算，源记录不变 | desktop、desktop_scale.py |
| D18 | 按任务书 §2、§10，浏览时间索引按物理顺序合并各路读取请求，每路仍以来源顺序编号。ROS 使用统一 Header.stamp 解析，Livox 另读 timebase。索引不对全部载荷做解码验证，转换时仍做逐帧校验。显示缓存仅保留最近一帧相机、点云和 301 条 IMU 样本，切换数据集时销毁 | speed-rows.log、speed-index.log |
| D19 | 按 §6，保留 interval_envelope_ns，分析报告补充 interval_extrema_rows、帧 row 与每秒 first_row。用源行精确回跳，保留裁剪前的 ordinal 语义。SlamBin 磁盘协议仍为 1.1 | analysis、desktop |
| D20 | 大于 256 MiB 的输入采用共享所有权的 16 MiB 负载窗口，缓存最多 8 个。借出的 Bytes 可延长映射寿命，单条超大记录单独映射。索引和元数据使用整文件虚拟地址视图。校验先逐帧核对，再按连续次序合并各帧 CRC，另验索引次序和目录 CRC | window-reader.log、volume-endurance.log |
| D21 | ROS 2 未压缩 SQLite3 区间索引按真实 rowid 部分读取。显式同名列、无隐式 rowid 或读取接口不可用时回退到列读取。保留 record、Header、Livox timebase 各自来源，逐条解码入选消息，未入选负载不作完整性背书 | trial_export、stream-asan.log |
| D22 | 试压保持原随机模式，另加最多 128 帧的有界候选集。比较同一组输入上的四档，分别计量 JPEG 复原和像素解码。按帧差、亮度、梯度和高频残差相对排序，不能单凭图像指标断言载体角速度或噪声强度 | scene-recording.log、windows_features |
| D23 | 用 Qt 主线程定时读取后台计数，每 120 ms 更新当前阶段。非线性的封存与校验阶段不估算百分比。仅发布成功时更新最近报告 | stream-ui.log、trial_export |
| D24 | 用户要求升级 1.2。物理负载按选定时间交错存放，同时保留每传感器源序和时间索引，全局时间索引与磁盘顺序一致。首条记录锚定时间块，默认 1 秒、64 MiB，超限单帧独占。1.1 只读兼容，所有新输出为 1.2，旧任务格式在回执中明示。详见 [协议](../sdk/docs/SlamBin_v1.2.md) | v12-installed.log、v12-field.log、v12-large.log |
