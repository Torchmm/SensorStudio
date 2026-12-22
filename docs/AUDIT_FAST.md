# SensorStudio Windows Fast 与 V2.0 任务书核对

**结论为部分符合。** Windows 已能走通真实 Bag、映射、导出、独立 SDK 读回。单通道分析的相对时间起点、试压返回后的导出选择、默认存储方案和字段映射仍影响日常使用。当前版本不能按全部需求签收。

核查对象为 dist/SensorStudio-Windows-Fast。工作区和工程目录内两份[任务书](../SensorStudio_SlamBin_Codex开发总任务书_V2.0.md)的 SHA-256 相同。发布包内 GUI、CLI 与当前 Windows Release 构建逐一比对一致。本次只核查和记录，未改产品、已发布文件或原始输入。

[八页离线截图对照](UI_AUDIT_FAST.html) · [发布版 CLI 实测](evidence/audit-cli.log) · [本轮回归](evidence/audit-fast.log) · [原验收矩阵](ACCEPTANCE.csv)

## 一、优先处理的差异

| 任务书 | 核查结果与影响 | 修复后怎样验收 |
|---|---|---|
| §2.2、§4、§6、A11 | **实测相对区间起点不同。** 真实 field9.sbin 的前 10 ms，CLI 整包分析中 imu0 为 0 条，单独分析 imu0 为 2 条。整包从最早通道开始，单通道从自身首个有效时刻开始。桌面默认用工作台共同起点，改时基时也有独立起点路径。这个差异会改变入选记录，未发现源数据丢失。 | 在同一映射、时基和全局原点下，用错开首帧的多路数据比较桌面、CLI、整包、单流的选中 ordinal。若支持通道相对时间，显式选择并写出有效 origin_ns。 |
| §2.1、§7.5、A18 | **静态代码确认导出草稿没有贯穿试压。** 导出浮窗每次重建都勾选全部启用通道。点击“压缩对比”会替换原浮窗，“应用到导出”只更新方案。仅在浮窗里改过、尚未提交的起止时间和 Zstd 等级也有重置风险。主窗口已应用的选区走另一条路径。 | 仅勾两路，在导出窗改区间和等级，未点估算前进入试压。应用及取消各走一次，检查返回时的选择，再核对实际文件通道、源序号、时间与压缩方式。 |
| §1.1、§7.3、§9.2 | **实测同一 Bag 的默认方案不一致。** 桌面发行版初始化为无损归档，CLI 直接转 sbin 返回 original，显式 archive 任务返回 archive。两条 CLI 路径都写入 517 条。差异是存储策略与体积，未发生静默有损。 | 默认统一使用 archive，保留明确选择 original 的能力。对比每流实际编码和回退原因。 |
| §3.1–3.3、§5.1 | **桌面字段映射不完整。** PointCloud2 可选逐点时间、单位及参考时刻，语义需编辑 JSON。其他通道点“字段映射”只把配置写入隐藏详情控件。IMU 文本依赖外部 YAML，图像没有对应的逐字段编辑。未找到本地 .msg/.idl 及依赖加载、最近数据集和分类汇总模板差异的完整入口。 | 在 GUI 内完成六轴和单位、图像布局、嵌套字段与数组映射，支持查看样例、恢复及首中末验证。用缺定义、自定义依赖、缺失与新增话题验证冲突分类。 |

相关实现位置见 [工作台](../apps/studio/main.cpp) 第 175–201、628–637、855–999、1344–1433、2434–2443、2882–2890、2908–2917、3434–3446、3509–3512 行，[分析](../libs/analysis.cpp) 第 340–393 行，[命令行](../apps/cli/main.cpp) 第 78–98 行和[转换](../libs/convert.cpp) 第 51 行。A18 原有自动化在试压后设置区间，并验证全部五路，未覆盖先取消部分通道再试压的顺序。

## 二、其他尚未对齐的要求

| 范围 | 已有能力 | 剩余差异 |
|---|---|---|
| 桌面与 HTML，§2、§6 | 深色工作台、三视图、多轨、分析整页和居中浮窗 | 字体、间距、控件排布和状态呈现有差异。诊断数在报告生成后写成按钮文字，扫描进度在状态栏或浮层，未按要求在导航角标呈现。趋势切换使用下拉框。诊断卡片按源序号定位，缺原型的相对时刻。应保留真实数据和新增功能。 |
| 分析与诊断，§6 | 切页及重启可复用匹配结果，支持选区、全量时序、完整内容检查和报告导出 | 快速时序不覆盖图像、点云和 IMU 数值，完整检查需另点。此行为有范围标记，不能用快检耗时或事件数代替完整分析。未见 IMU 选区与全段并排对照、相机选帧原图与直方图联动的完整流程。 |
| 压缩对比，§7.5 | 同帧可逆和 D1–D3、热力图、抽样、编码与解码分位数 | 发布版四帧试压摘要缺每档四路并发吞吐、随机读取、峰值内存及冷暖环境记录。S10 的 SDK 回放测试不能覆盖试压。详见 [试压汇总](../libs/inspection.cpp) 第 304–390 行。 |
| CLI 与发布包，§9.2、§12.2 | 现有 compare 支持选话题、逐帧和批量采样 | 任务书示例的 --distances 和 --include-reversible 未支持，首个参数即报错并返回 2。包内缺示例命令使用的 fixtures/reference.sbin 和 fixtures/tunnel_demo.jpg，源码树内有这两个文件。 |
| 任务与报告，§8、§9.9 | 运行 JSON 批量任务、续作、合并、查看最近成功导出 | 缺统一历史任务清单、按失败项重试和脱敏任务导出。批量结果弹窗截取 1400 字符。直接转换报告缺 job_id、dataset_id、generation，通道结果未完整列出选中、跳过、失败及实际编码。详见 [任务入口](../apps/studio/main.cpp) 第 769–785 行与 [批处理](../libs/jobs.cpp)。 |
| 原生 ROS 回写，§8、M8 | 独立适配器已回读两个方向的标准类型 | 需额外 Python 环境，QoS 等连接属性未迁移。缺原生 rosbag info 与 ros2 bag info 复核。 |
| SDK，§9.6–9.7、M6 | Reader、Writer、Replay 和三类输入适配测试通过 | 仅验证输入接口。未运行真实估计器，跟踪和轨迹影响未知。任务书将 SLAM 求解列为延后，不作缺少求解器的判定。 |

## 三、可复现的检查

从工程根目录在已有 Windows 开发环境执行。以下命令中的 field9.sbin 为本地录制转换结果，不随发行包分发。实际探测将输出写入独立临时目录，用后清理。复跑时请选新目标路径。

```powershell
$cli = ".\dist\SensorStudio-Windows-Fast\bin\sensorstudio.exe"
& $cli analyze out/field9.sbin --sensor all --relative-ns 0 10000000
& $cli analyze out/field9.sbin --sensor imu0 --relative-ns 0 10000000
& $cli compare fixtures/tunnel_demo.jpg --distances 1,2,3 --include-reversible --json out/quality-audit.json
& $cli compare fixtures/trial.bag --topic /front/mono --samples 4 --seed 17
& $cli convert fixtures/trial.bag --format sbin --mapping examples/mapping.yaml --output out/audit-direct.sbin
& $cli convert --job examples/archive.json --output out/audit-archive.sbin
ctest --preset windows --output-on-failure -R '^(reader|writer|replay|import|analysis|trial_export|desktop|desktop_cache|view_layouts|desktop_playback|channel_switch|windows_features|adapter_.*)$'
```

本轮 15 项回归全部通过，用时 36.35 秒。另用发布版对 ROS 2 trial_db3 的 imu0 按 Header 分析，得到 3 处可疑间隔、1 次相邻重复、1 次回跳。上轮 [31 项全量回归](evidence/perf-final.log)、[独立消费者](evidence/perf-package.log) 和 [缓存实测](evidence/perf-fresh-index.log) 是既有证据，本轮没有重跑所有发布场景。

## 四、尚未签收的范围

原矩阵 30 项中 24 项 PASS、4 项 BLOCKED、2 项 NOT_RUN。这个计数描述已记录的用例，不能换算为功能完成百分比。本轮另发现 A18、A11 需要扩大复测范围。没有改动历史状态。

- A11、A15、S12 仍缺跨平台执行或安装迁移证据，Windows 已有独立读取和跨 4 GiB 测试。
- A13 缺干净 Windows 主机。A14 缺能确认设备和场景的无人机及管道两组回归。
- S11 部分检查已做，缺完整模糊输入、UBSan 与 TSan。按用户要求未新增系统环境。
- §10 的 10 GB NVMe 首屏和 20 万点、1080p、200 Hz 同时播放的输入延迟未测。已有 GTX 1050 Ti 的 [100 次跳转与 10 秒回放](evidence/perf-play.log) 不能证明所有场景都流畅。

建议先修区间原点与导出草稿，补错峰采样和部分勾选回归，再统一默认方案、补字段编辑、压缩指标与桌面交互。保留任务书明确排除的时间修正、标定、视频编码和 MCAP 边界。
