# SensorStudio 使用指南

## 开始

Windows x64 工作台预览包 SensorStudio-Windows-FastIO.zip 解压到本地目录，双击 bin/sensorstudio_gui.exe。程序目录随附 VS 2022 x64 Release 运行库。Qt 插件目录和 DLL 要与程序一起移动。转换请写入新路径，原始资料只读。无需 ROS。原生 ROS 回写另装下文指定的 Python 环境。卸载时保留需要的输出，移除解压目录即可。

1. 拖入 fixtures/trial.bag，或打开 fixtures/trial_db3 目录。ROS 2 亦可选 metadata.yaml 或单卷 .db3。目录下有多卷时通过 metadata.yaml 确定顺序。
2. “导入数据”打开五种入口。Bag 请选“ROS 1 / ROS 2 与多通道映射”。选好文件后，表格显示扫描到的真实话题，双击输出名修改 ID。选中行后点击“预览”查看源记录。“更多设置”可展开搜索、数量、状态、映射模板和逐帧预览。文本消息没有传感器适配。搜索后的全选、反选只改变可见行。加载 examples/mapping.yaml 验证布局、点时间字段和单位。试用模板只适合相应数据，不要直接套到其他设备。
3. 选用 Header 或记录时间。Livox 可选 timebase。使用同一 clock_id 前须确认可比。零时间不会自动替换。原始时刻与所选时刻都以整数纳秒保存。无时间的原始文件可以查看，写入前需提供明确时间。
4. 点击映射窗右下角“完成导入”。程序建立索引后进入“数据浏览”。带可用通道定义的 .sbin 直接进入浏览页。多通道浏览按各路所选时间取当前或更早的最近记录，逐路显示真实时间，无插值。点击时间或“区间裁剪”展开定位、主通道与选区工具。按 I 和 O 标记起止，点击“应用选区”后，分析、估算和导出才会使用该区间。浏览显隐与导出选择独立。快速拖动会丢弃过期预览结果。点云拖动旋转，滚轮缩放，绘制抽样仅影响显示。
5. 原始数据分析按源序比较相邻时间。缺失时间切断间隔。典型周期取正间隔的下中位数，默认大于 1.5 倍周期视为可疑间隔，按最近整数周期数减一估算缺样。重复、回跳分别计数。估计缺样不能证明发生过删帧。双击事件返回对应记录。在桌面使用默认时基时，分析、试压和导出共用所有启用通道的最早时刻。单通道和整包分析按同一组启用通道的共同起点选取相对区间。切换时基会按新时基重算共同起点。导出时只勾部分通道不会改变该起点。请核对报告中的 origin_ns。
6. 选择导出配置。原样保留有效载荷，无损归档尝试 JXL 和点云逐行字节重排加 Zstd。JPEG 可逆路径核对原压缩字节，其他受支持的无损图像核对像素，不能获益或无法编码时报告回退。D1、D2、D3 都是有损档，需显式确认。重开 .sbin 后裁剪直接复制已存字节。不要把有损版本作为原始采集分析的基准。

## SlamBin 1.2 时间分块

新导出、裁剪、合并和批量转换均写入 1.2。打开旧文件不会改写原件。桌面打开 1.1 后，选中全部通道、不设区间，裁剪导出到新路径即可升级。默认保留原始时间、ordinal 和存储字节。已压缩图像与点云不进行二次压缩。旧版 SDK 需要更新后才能读 1.2。

跨传感器回放按全局时间索引访问。每路另有源序和时间索引，单独读取 IMU 无需解码图像或点云。每块从首条记录起算，达到 1 秒或下一条会令总和超过 64 MiB 时开启新块。单帧超过目标则独占一块。同一时刻的样本可能跨块。可直接打开 Windows 包内 fixtures/reference_v12.sbin 查看五路数据。

在解压目录执行下列命令可迁移和检查随包旧版样本。最后一条演示自定义 500 毫秒和 32 MiB。

```powershell
$cli = ".\bin\sensorstudio.exe"
& $cli convert fixtures/reference.sbin --format sbin --output out/upgraded.sbin
& $cli inspect out/upgraded.sbin --chunks
& $cli verify out/upgraded.sbin --full
& $cli clip out/upgraded.sbin --chunk-ns 500000000 --chunk-bytes 33554432 --output out/short-blocks.sbin
```

任务文件使用 `"format": "slambin.v1.2"`，可增加 `"chunking": {"span_ns":"500000000","max_bytes":"33554432"}`。旧任务文件 slambin.v1.1 自动按新版输出，回执的 requested_format 和 format 分别表示请求与实际版本。从录包转换时，请留出暂存负载和新文件同时存在所需的空间。完整性核验使用 verify --full。字段定义见 [磁盘协议](../sdk/docs/SlamBin_v1.2.md)。

## 导入和导出速度

打开 ROS 1 Bag 时，工作台会先显示话题目录，再校验数据块和建立索引。再次打开未改变的文件会自动复用可用索引。首次打开的耗时仍受存储介质、数据块压缩方式、录包大小和系统文件缓存影响。

导出选区会复用当前工作台相同通道、时钟和时间来源的索引。没有匹配索引时，程序按源文件顺序读取所需时间。无损归档会并行处理图像和点云，保留通过校验的 JPEG XL 编码。若某路图像需保留原始编码，只重读相应相机通道。从已有 .sbin 导出选区时，原样保留的通道会按时间顺序直接复制到待校验文件，省去整份负载的暂存读写。只改 Livox 逐点时间基准也可直接复制点云。若选择 IMU 前右下转前左上，需要额外预留转换后 IMU 的暂存空间。请保持源文件可读且内容不变。所有导出都在完成前重新打开文件，核验索引、CRC 并逐帧解码。

## Livox 逐点时间基准

打开“导出数据集 → 导出通道”，在每个 Livox 通道下选择逐点时间基准。只影响本次导出的 SlamBin。取消勾选通道后，该通道的选择不生效。已有 SlamBin 再导出时默认沿用文件中的基准。

| 选择 | 逐点绝对时间（ns） | 适用情况 |
|---|---|---|
| 原始 timebase | 设备 timebase + offset_time | ROS 输入默认使用此项，保留设备计时 |
| ROS Header | 当前帧 header.stamp + offset_time | 已确认 Header 对应扫描起点，且和算法使用的帧时间属于同一时钟域 |

界面抽查全通道首、中、末帧，显示绝对差最大的一帧的有符号差值。正值表示 timebase 晚于 Header。偏差严格超过 1 秒时提示，只有另一种基准更贴近帧时间且未超差时才建议切换。抽查不能排除其他帧异常。导出时只对实际写入的帧逐条检查，“上次导出报告”显示两种超差计数和无效 Header 数。可保存 JSON 查看各通道的 `livox_time`、首个异常源序号和最大偏差。

例如帧时间已映射到 Header，界面提示 timebase 晚约 37 秒，确认 Header 代表扫描起点后可选 ROS Header。若所选基准仍与帧时间相差超过 1 秒，请复查导入时的帧时间来源。检测只比较时间基准，不验证点偏移分布、跨传感器同步或扫描起止语义。

两种模式都保留帧时间、记录时间、Header 和逐点偏移。Header 模式逐帧保留原始 timebase，重开后可切回原始模式。Header 缺失、为负或无法安全加上 uint32 偏移时，选择 Header 会终止导出并报告通道与源序号。时间零值按原值处理。不会按固定秒数补偿，也不会自动切换选项。

## 导出时转换 IMU 坐标系

在“导出数据集 → 导出通道”中勾选对应通道的“IMU 坐标系转换 · 前右下 (FRD) → 前左上 (FLU)”。每个 IMU 单独选择，默认关闭。取消勾选导出通道时也会清除其换轴选项。单通道导出 BIN、CSV、TXT 时，在“格式转换”中勾选同一选项。仅在确认数据源为 FRD 时使用，不会通过静止重力自动判断。

| 量 | 输入 FRD | 输出 FLU |
|---|---|---|
| 加速度 | ax, ay, az | ax, −ay, −az |
| 角速度 | gx, gy, gz | gx, −gy, −gz |

这相当于绕机体 X 轴旋转 180°，时间、单位、采样顺序和其他传感器不因换轴改变。世界坐标系保持不变，不会执行 NED 到 ENU 的转换。使用外参时请确保算法端采用同一套机体轴。裸 BIN 和文本不含轴标记，重新导入时需自行确认。

SlamBin 导出回执和对应通道元数据包含 `imu_frame = FLU` 以及 `imu_transform` 的来源、目标和轴符号。重开带此标记的文件会禁止重复转换。SDK 直接读出转换后的六轴，不能再翻转一次。包含 ROS 姿态时，按机体到世界的 xyzw 四元数右乘绕 X 轴 180° 的旋转。三组可用协方差按 R C Rᵀ 更新，R = diag(1,−1,−1)。保留不可用标志及未提供的姿态，原非空 frame_id 记入 source_frame_id，新 frame_id 追加 _flu。传感器标定和其他话题保持原样。

## ORBVI-4P 四目与 IMU

1. 选择 ROS 2 SQLite3 录包目录、metadata.yaml 或单卷 .db3。按 [ImageGroup 定义](https://github.com/Torchmm/orbvi-4p-driver/blob/1f434fe67023c4943c37e39476cee53cc62f774d/host/ros2_ws/src/orbvi_usb_msgs/msg/ImageGroup.msg) 识别 `orbvi_usb_msgs/msg/ImageGroup`。每条消息含四个 [ImageFrame](https://github.com/Torchmm/orbvi-4p-driver/blob/1f434fe67023c4943c37e39476cee53cc62f774d/host/ros2_ws/src/orbvi_usb_msgs/msg/ImageFrame.msg)。导入窗口中同一话题显示 Cam0 至 Cam3 四行，可分别预览、改名和勾选。
2. 默认话题为 `/orbvi/image_group`。映射用的 `/frames/0` 至 `/frames/3` 是工作台添加的路径后缀，录包中只需一个组话题。话题改名后也能自动识别。标准话题搭配 `/orbvi/imu0` 可用 [映射模板](../examples/orbvi.yaml)。无 IMU 或话题改名时直接使用自动映射。同组各路使用相同的 Header 或记录时间与时钟域。
3. 完成导入后默认四格显示。点“灰度”查看原始 NV12 的 Y 平面。切回彩色按 BT.601 有限范围显示。完整的相机分析包含组序号缺口、重复、回退、组内时间跨度和曝光有效性。曝光寄存器的有效标志不能证明精确曝光起点。
4. 按原样或默认无损归档导出，保留 Y、UV 的独立步长、行填充、完整组时钟及曝光字段。可单独导出 .nv12 或 PNG。选择有损 JPEG XL 后只能读回有损图像，保留来源布局。四目算法请勾选四路并使用随包新版 SDK。仅选部分通道时可通过普通 Reader 读取。暂不支持将组消息回写为 ROS 包。

在解压目录运行下列命令。将 `$bag` 指向录制目录，输出路径须尚不存在。

```powershell
$bag = '.\recording'
.\bin\sensorstudio.exe preview $bag --topic /orbvi/image_group --ordinal 0
.\bin\sensorstudio.exe preview $bag --topic /orbvi/image_group/frames/2 --ordinal 0
.\bin\sensorstudio.exe analyze $bag --sensor cam0
.\bin\sensorstudio.exe convert $bag --format sbin --output .\four.sbin
.\bin\sensorstudio.exe verify .\four.sbin --full
.\bin\sbin_orbvi.exe .\four.sbin cam0 cam1 cam2 cam3 imu0
```

仅有图像时省略最后的 imu0。若改过输出名，请按 camera_id 从 0 到 3 传入四个实际别名。消息字段、时钟来源和示例代码见 [SDK 文档](../sdk/README.md)。

## 本版操作变化

- Windows 工作台与 CLI 直接从源文件转成 .sbin 默认使用无损归档。若需原样存储，使用 --preset original。任务清单按显式 compression 处理。已有 SlamBin 仍直接复制所选存储负载。
- CSV 与 TXT 打开后直接选择表头、时间列、六轴及三种源单位。无表头可手动重排列，另存模板用从 0 开始的 column_indices。带表头按列名匹配。导入前请对照第一条原始值，避免错误单位。点“字段映射”可再次修改。重复列或必需值为空会报错。
- ROS 图像可勾选锁定首帧布局，校验现有编码、尺寸、字节序和步长。压缩图像按已声明的编码检查。PointCloud2 字段表提供首点样例、类型、数量、偏移和语义，逐点时间由用户单独设置。标注语义保存在映射中，源字段不重命名。
- 在 IMU 原始数据分析页点“选区对照”查看六轴与模长的选区、全段、差值。在相机页点“原图与直方图”，输入源行或点击清晰度、灰度均值趋势的样本。仅 8 位帧展示 256 级直方图。
- 导出窗口进入试压后，取消或关闭可回到原窗口，保留未提交的勾选、时间边界、抽样数和 Zstd 等级。应用只改变图像方案。导出通道在本次导入会话内独立保存，重新导入后重置。
- 区间试压可选择加测，至少 4 帧。CLI 加 --benchmark。每档最多同时编码同一通道的四个真实帧，计入启动和验证，随机读取源帧和内存压缩帧解码单独计时。进程峰值是累计高水位。系统文件缓存未清空。样本过少、部分失败或四帧输入预算超过 128 MiB 时跳过该档额外测试。耗时较长，默认关闭。
- 从导入窗口进入“批量转换”或“任务记录”。保留最近 20 个批量、合并和成功导出结果。批量重试前会要求确认当前清单，再校验已完成项和检查点。导出脱敏统计只保留状态、数量和耗时等数据。原始任务记录保存在用户应用数据目录下的 task-history.json，可能包含本地路径。最近数据集记录最多 8 条，保存在用户设置中。可在各自菜单清空，清空记录不删除源数据和产物。

## Windows 工作台

- 首页可单独打开随包示例 trial.bag。完成新导入后会重建通道、清除选区。点击左上角文件名旁的设置按钮重新检查映射，取消后恢复原来的浏览会话和导出范围。左侧按通道查看属性、源记录和分析入口。文件信息栏的时长按工作台当前所选时间计算。导入页显示记录跨度，两者可能不同。
- 包含三类传感器时，中间是点云，右侧是相机和 IMU。只有某类数据时，视图会按通道类型分配空间。使用各面板的下拉框切换通道，点击“多画面”并排查看相机。纯多相机输入默认展开多画面。超过四路时按可见通道每页四路，单击画面切换当前相机，选中条以青色标明。导出原帧前请核对相机名。拖动面板分隔条可调整大小。
- 右上角“导出数据”可单独选择导出通道和存储方案。SlamBin 输入使用“裁剪导出”。试压和转换对当前文件执行。通过“格式转换”内的“多通道任务配置”运行批处理、恢复、合并或 ROS 回写。
- 数据浏览支持双击放大及 Esc 恢复。首帧按可见点自动取景。左键旋转点云，右键平移，滚轮以鼠标指向的位置为中心缩放，按住 Shift 单击点显示原始序号、字段和绝对时间。导入页的“查点”按原始点索引精确读取。可切换复位、俯视、正视和侧视。“适应窗口”保留当前角度重算取景。点云设置中的“固定中心和比例”默认开启，播放时保持取景稳定。关闭后会随每帧的空间范围重新取景。图例范围按当前帧绘制的有效样本计算。颜色可取高度、强度、反射率、线号、距离或单色。单帧默认最多绘制 20 万个抽样点，可继续抽稀。无 OpenGL 环境可设置 SENSORSTUDIO_SOFTWARE=1。IMU 可切换六轴、加速度、角速度或模长，分别开关 X、Y、Z，显示当前附近最多 301 条记录。横轴按源样本位置展开，单击曲线定位具体记录，滚轮缩放后可拖动。选区内的源序号可不连续。下方横轨按真实时间绘制，橙色标出时间异常。点击定位、滚轮缩放、双击恢复。可输入相对秒或绝对整数纳秒进行定位，游标停在不晚于该时刻的最近时间点。左右键按主通道步进，Home / End 定位到首尾。I 设起点，O 设排他终点，拖动绿色边线微调。前后 5 或 15 秒预设在数据边界截断。若要包含最后一帧，请将导出浮窗的终点留空。导出窗口可以按秒输入最多九位小数，直接换算为整数纳秒。
- 顶部“原始数据分析”打开当前通道报告。“设置时基和阈值”可重新计算。单通道分析支持全段、选区、当前帧。数据诊断按启用通道汇总，点击异常卡片中的定位按钮可以返回源行。更多事件可在“详细报告”中筛选或双击定位。IMU 详情包含前后各至多 3 条。曲线悬停显示读数，滚轮缩放，按住左键水平拖动可平移，双击恢复。点击源序间隔曲线中的峰或谷可定位到产生该间隔的后一条记录。按秒统计定位到该秒入选的第一条源记录，逐帧指标定位到对应帧。直方图只显示分布。直方图间隔单位为毫秒。每秒统计按绝对时间整秒分桶，只列有记录的秒。不同 clock_id 或时间来源不输出共同覆盖。窗口缺样推断可选标称周期，变频时关闭。
- 数据事件为候选。六轴连续 32 次相同值标记一次，点数低于前帧一半标记骤降，暗部或亮部超过 90% 标记曝光异常。分别报告帧字节和有效像素重复。清晰度为四邻域拉普拉斯响应的总体方差。同一通道、区间、分辨率和编码内有至少 10 个有效值时，若 P10 低于中位数，标记不高于 P10 的帧。可筛选“清晰度较低”和曝光候选，再用上一处、下一处查看。该值受纹理影响，不能直接判定失焦。16 位图像不计算 8 位曝光比例。原始反射率与强度分别统计，每桶宽度为 1。
- 相机通道的“压缩对比”可以拖动图像中的分界线，切换帧、差异热力图和档位，保存原帧负载或 JXL，并应用可用档位。区间试压用相同随机种子和源帧横向比较，提供 JSON 和 CSV。选择“场景特征优先”会按种子筛查最多 128 个候选帧，再依次选取帧差大、帧差小、较暗、弱纹理、高残差的不同源帧，剩余名额随机补足。帧差只比较区间内相邻且尺寸相同的帧，亮度变化会影响它。高残差也可能来自纹理。CLI 使用 --samples 6 --seed 42 --scenes，省略 --scenes 保持随机抽样。原 JPEG 可逆档分别报告复原和像素解码时间。各分位数独立统计，不能直接相加。
- 导出状态栏会依次显示按时间排序、写入时间块、生成传感器和全局索引、核验文件结构与索引、校验 CRC 与逐帧解码、提交已校验文件。写块与解码显示已完成记录数，生成索引显示已完成索引数。进度按阶段重新计数。高分辨率图像通常比 IMU 校验慢，同样数量的记录所需时间会有差异。完成后点击底部“上次导出报告”，可将鼠标移至文件名查看完整位置，或点击“复制输出路径”。可核对耗时、吞吐、各通道输入和过滤数量、已存负载、回退原因与不可逆项，再保存 JSON。报告只保留文件名。取消或失败不会替换上一次成功记录。
- 导入后首次估算使用工作台的时间索引和帧长度。默认无损归档每路图像或点云试压 8 帧。希望更快得到粗估值时，可以调小“抽样帧数”。原样保留无需试压。超长消息头、特殊布局或压缩源仍可能需要额外读取、解压或解码。
- 完成估算后直接点“导出”可复用结果，重开相同数据也可复用。改变源文件、映射、勾选的通道、区间、压缩设置或样本数会重新核算。缓存不可用时程序会正常重算。实际导出仍逐帧读取和校验，估算成功不能代替完整性校验。
- “容量估算”和“导出 .sbin”都能二次勾选通道。每路按区间等距抽取最多 N 帧，按抽样编码前后总字节比乘该通道原始负载。已存 .sbin 裁剪直接累计已存负载。以最晚和最早所选时间差计算 GB/h，计入每条 112 B 索引和预计的时间块目录，未计元数据、文件头尾、目录、对齐和临时空间。抽样估计可能偏离实际，尤其在编码器逐路回退时。裁剪已有 .sbin 时，只有显式勾选坐标系转换的 IMU 会换轴，其他通道复制已有负载。
- 单流格式转换可按源序、稳定时间序输出，使用全段、当前帧或当前选区。PCD 采用 binary，保留字段及组织结构，移除点内和行末填充。XYZI 为四个小端 float32，需授权丢弃额外字段。使用反射率作为强度需显式指定，逐帧损失见 manifest.jsonl。JPEG 需选择质量并允许有损。IMU 文本源可按原数值单位输出，时间仍为 ns。
- ROS 回写只处理 ROS 输入，需要本机 Python 与指定 rosbags。可用 SENSORSTUDIO_PYTHON 指定解释器路径。跨代 Header.seq 变化需确认。选择区间时须填写终点。默认拒绝覆盖目标。

## 命令行

以下命令从预览包目录执行。源码构建请将 bin 换成 build/windows/Release。输出文件名须未占用。作业中的相对路径以 JSON 所在目录为准。区间左闭右开，单位为 ns。

```powershell
$cli = ".\bin\sensorstudio.exe"
& $cli inspect fixtures/trial.bag
& $cli inspect fixtures/reference.sbin
& $cli compare fixtures/tunnel_demo.jpg --distances 1,2,3 --include-reversible --json out/quality.json
& $cli compare fixtures/trial.bag --topic /front/mono --samples 4 --benchmark --json out/parallel.json
& $cli estimate fixtures/trial.bag --mapping examples/mapping.yaml
& $cli analyze fixtures/trial.bag --mapping examples/mapping.yaml --sensor all --json out/all.json --events out/all-events.csv
& $cli analyze fixtures/trial.bag --mapping examples/mapping.yaml --sensor imu0 --period-ns 5000000
& $cli compare fixtures/reference_compact.sbin --topic cam0 --samples 3 --seed 42 --csv out/trials.csv
& $cli preview fixtures/reference_compact.sbin --topic lidar1 --point 1
& $cli convert fixtures/reference_compact.sbin --topic lidar0 --format pcd --output out/pcd
& $cli convert fixtures/reference_compact.sbin --topic lidar1 --format xyzi --intensity-field reflectivity --allow-lossy --output out/xyzi
& $cli convert fixtures/reference_compact.sbin --topic cam0 --format jpeg --quality 95 --allow-lossy --output out/jpeg
& $cli preview fixtures/trial.bag --topic /front/mono --ordinal last
& $cli validate-map fixtures/trial.bag --mapping examples/mapping.yaml --save-map out/validated.yaml
& $cli convert fixtures/trial.bag --mapping examples/mapping.yaml --format sbin --output out/from_ros1.sbin
& $cli convert --job examples/export.json --output out/from_ros2.sbin
& $cli verify out/from_ros2.sbin --full
& $cli clip out/from_ros2.sbin --output out/cut.sbin --relative-ns 500000000 1000000000
& $cli analyze fixtures/trial.bag --mapping examples/mapping.yaml --sensor imu0 --time header --events out/events.csv --json out/header.json
& $cli compare fixtures/trial.bag --topic /front/mono --samples 8 --seed 17 --json out/metrics.json
& $cli convert fixtures/imu.csv --mapping examples/imu.yaml --format imu-bin --output out/imu.bin
& $cli convert fixtures/trial.bag --format sbin --preset original --imu-frd-to-flu imu0 --output out/imu-flu.sbin
& $cli verify out/imu-flu.sbin --full
& $cli convert out/from_ros2.sbin --topic cam0 --format png --output out/png
& $cli batch --job examples/batch.json
& $cli batch --job examples/batch.json --resume
& $cli merge --job examples/merge.json
```

- 直接使用 convert 或 clip 时，`--imu-frd-to-flu imu0,imu1` 指定需要转换的 IMU 输出名。单流只填写该通道的输出名。此选项不用于 --job。
- 单路格式支持 IMU 的 csv、txt、imu-bin，图像的 original、png、jpeg，点云的 original、pcd、xyzi 及逐帧清单。IMU 二进制为小端 int64 ns 后跟三轴加速度及三轴角速度共六个 double，每条 56 字节。文本列名和单位见 examples/imu.yaml。BIN 需指定 source_kind 为 imu_bin 或 xyzi。单帧用 timestamp_ns，序列可用 timestamps_ns 文件名表，或文件主名末尾至少 16 位的纳秒值。重名时刻用 ordinal 区分。
- 试压输入为同一帧，输出独立于原始分析。8 位灰度 PSNR 零误差时 JSON 为 null 且 psnr_infinite 为 true。SSIM 使用 11×11 高斯窗，σ=1.5。差值图按 RGB 绝对差均值放大 8 倍。ORB 最多 1000 点，汉明距离交叉检查，位置差不超过 2 像素为内点，无匹配时比例为 null。多帧 CLI 报告样本行号、计时分位数和总字节。编码计时包含验证。容量粗估含每条 112 字节索引，不含全部元数据。
- 批量检查点是输出旁的 .done.json，包含任务、输入和输出大小与 CRC、映射。恢复前再次完整校验。CRC 仅用于检测意外变化。坏项独立报错并返回 5。既有结果无有效检查点时须改用新的输出名。合并要求显式共同 clock_id，兼容的同名通道按所选时间、输入清单顺序、原序号合并。新 ordinal 连续，layout.source_id 和 layout.source_ordinal 保存原定位。嵌套合并或映射冲突拒绝。
- 报错先看 JSON 的 stage、reason、topic、ordinal。类型指纹或布局变化先重新预览并生成映射。空间不足时输出卷要能同时放下暂存负载、索引和封装文件。超出内存时缩小时间范围、减少线程与预取。不要将 .part 当作完成品。

## 原生回写

独立适配器使用 Python 3.12 和固定的 rosbags 0.11.3。按列表参数调用 C++ 输入程序，通过有界二进制消息传递真实数据。只处理明确选中的流。保留原始 record 时刻。同代保留消息字节，连接级 QoS、callerid、latching 不迁移。自定义 Livox 仅同代，要求有兼容定义和指纹。跨代仅支持 Imu、Image、CompressedImage、PointCloud2。ROS 1 转 2 移除 Header.seq，反向初始化为零。跨代遇到无法表示的时间、大端 CDR 或未授权的字段变化会拒绝。

```powershell
python -m pip install -r apps/adapters/requirements.txt
python apps/adapters/ros_export.py fixtures/trial.bag --exe bin/sensorstudio.exe --mapping examples/mapping.yaml --channels imu0,cam0,cam1,lidar0,lidar1 --format ros1 --output out/filtered.bag
python apps/adapters/ros_export.py fixtures/trial.bag --exe bin/sensorstudio.exe --mapping examples/mapping.yaml --channels imu0,cam0,cam1,lidar0 --format ros2 --output out/ros2 --accept-header-seq-change
```

## C++17 SDK

预览包最小消费者在 tests/sdk_consumer。VS 2022 x64 Release 示例不需要 Qt、ROS 或 Python。

```powershell
$env:PATH="$PWD/bin;$env:PATH"
cmake -S tests/sdk_consumer -B build/consumer -A x64 -DCONSUME_INSTALLED=ON "-DCMAKE_PREFIX_PATH=$PWD/sdk"
cmake --build build/consumer --config Release
ctest --test-dir build/consumer -C Release --output-on-failure
bin/sbin_replay.exe fixtures/reference_compact.sbin --verify
bin/sbin_ordered.exe fixtures/reference_compact.sbin 4 imu0 cam0 lidar0
bin/sbin_input.exe fixtures/reference_compact.sbin lvio imu0 cam0 lidar0
bin/sbin_fusion.exe fixtures/reference_compact.sbin vins imu0 cam0 lidar1 cam1
bin/sbin_fusion.exe fixtures/reference_compact.sbin fastlio imu0 cam0 lidar1
bin/sbin_fusion.exe fixtures/reference_compact.sbin palvio imu0 cam0 lidar1
```

在下游 CMakeLists.txt 中接入安装包。源码接入用 add_subdirectory 指向 SDK 路径代替 find_package。

```cmake
find_package(SlamBin 1 CONFIG REQUIRED)
target_link_libraries(my_estimator PRIVATE SlamBin::replay)
```

```cpp
#include <slambin/replay.hpp>
slambin::Reader db(path);
auto cursor = db.query({"imu0","cam0"});
auto report = slambin::replay(cursor, {4,8}, input);
```

input 是返回 bool 的可调用对象，参数为 const Record& 和 const Payload&。返回 false 停止，异常向上抛出。也可用 AlgorithmInput 设置类型化回调。样例见 sdk/examples/algorithm.cpp。

- Reader::query 默认按所选时间、通道 ID、ordinal 排序。Order::Source 只能选一个通道。seek 使用时间下界，seekOrdinal 要求原序号存在。游标位置位于两条记录之间。previous 后的 next 取回同条。游标按值传入回放，新定位应先结束本次回放。不同游标可并发访问同一只读文件。跨线程持有数据应保留 Image、Cloud 或 Bytes 的 owner。
- Options 中 workers、maxInFlight 和 budget 限制预取。预算估算负载和解码工作区，不含文件映射页、第三方库内部申请和调用方保留的对象。超限单帧报错。需要节拍时为 playback 设置共享 Playback(rate)，通过 pause、step、resume、cancel 控制。未设置时全速。以 Reader::stats 查看访问计数。
- sbin_input 支持 inertial、visual、lidar、vio、lio、lvio。VINS-Fusion 类接 inputIMU 和 inputImage，FAST-LIO 类接 inputIMU 和 inputScan，PA-LVIO 类接三者。由调用方指定真实角色 ID、标定、初始化窗口和点时间基准。融合示例等待 IMU 覆盖所选时间，同戳先到图像时入队。需要扫描末时刻的算法应在 feed 传入经过验证的结束时刻。missing_before 表示前置覆盖不足，awaiting_imu 为末尾仍缺后继样本的数量。没有自动补样或外推。仅验证输入接口。
- SDK 的 CMake 包版本为 1.2.0。Reader 支持 1.1 和 1.2，随包旧版参考文件仍可直接使用。读旧文件先 verifyFull，不认识的版本或损坏布局应保留原件并终止。写入新文件用 SlamBin::writer，先 add 再按原序 append，最后 finish 校验后发布。appendStored 可无重编码复制。


## 诊断复用与点云播放

- 打开有目录索引的 ROS 1 Bag 时可先看到话题和消息计数。首次导入核对源记录后开放映射，后续打开相同文件可复用本地索引。首次耗时仍受磁盘、压缩和系统负载影响。
- 进入“数据诊断”先检查选定范围内所有启用通道的时间戳。显示“全量时序 · 未分析内容”时，图像清晰度、点云字段和传感器数值还未检查。点“完整诊断”执行内容分析。较长的图像与点云通道也可在原始数据分析页点“完整分析”。命令行分析保持完整模式。
- 诊断成功后自动缓存。看到“已复用”表示已读取此前结果。切换页面或重新打开文件时，文件、映射、时基、选区和阈值等条件匹配即可复用，完整结果优先。切换选区后再恢复原选区也能复用。“重新诊断”可主动重算。自定义参数在当前会话保留，重启后需用相同参数才能命中对应缓存。
- 本地缓存位于 Qt 用户缓存目录下的 SensorStudio/v3，含话题、索引、时间戳与报告指标。缓存不写入原始数据文件。单项上限 96 MiB，按 512 MiB 预算清理旧项。缓存写入失败时会话内仍可复用最近的诊断。需长期留存时请另存报告。关闭程序后可清除该目录，下次自动重建。分析期间请勿修改源文件。
- 连续播放时，工作台会复用当前可见相机的已解码画面，以及 ROS 1 Bag 中最近读取的数据块。暂停后拖动时间轴，仍按所选时刻查找源记录。若多画面播放负担较大，可关闭多画面或隐藏暂时不用的通道，导出选择保持不变。
- 点云在收到下一帧时更新。10 Hz 的雷达每帧约间隔 100 毫秒，播放不会插入虚构的中间点。若某帧视野不合适，可暂停后点“适应窗口”。
