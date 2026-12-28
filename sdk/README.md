# SlamBin SDK 1.2.0 · 读取 1.1 与 1.2，写入 1.2

独立 C++17 库。源码接入用 add_subdirectory(sdk)。安装接入用 find_package(SlamBin 1 CONFIG REQUIRED)。默认编译 SlamBin::reader、SlamBin::writer 和 SlamBin::replay。可关闭 SBIN_REPLAY 或 SBIN_TESTS，通过 SBIN_EIGEN、SBIN_OPENCV、SBIN_PCL 开启各桥接。回放示例见 [有序交付](examples/ordered.cpp) 和 [算法输入](examples/algorithm.cpp)。详细接口、预算、时钟和验证范围见 [使用指南](../docs/GUIDE.md)。

只读链接 SlamBin::reader，写入链接 SlamBin::writer，后者公开传递读取库。构建开关 SBIN_IMAGES、SBIN_CLOUD、SBIN_EXAMPLES、SBIN_WRITER。读取示例见 [replay.cpp](examples/replay.cpp) 和 [原始接入指南](SlamBinSDK_接入指南.md)。Reader::nearest(id,t,tolerance) 返回可选记录，容差含边界，等距取较早时间，再取最小 ordinal。

Writer 使用示例见 [测试](tests/writer.cpp)。add 返回槽号，metadata 包含 source_topic、source_type、source_encoding、clock_id、time_source。append 传入严格递增的原始 ordinal、选择时间、可选 Header 和记录时刻、Livox timebase、原样字节和本帧完整 layout。字节只需在调用期间有效。finish 封存、校验、提交并返回总数，不覆盖目标。cancel 或析构清理未提交临时文件。单生产者使用，跨线程取消通过构造时传入的回调。关闭解码组件后不能封存需要该组件校验的流。

[构建、Windows 验收与限制](../docs/PROGRESS.md) · [1.2 磁盘协议](docs/SlamBin_v1.2.md) · [1.1 兼容规范](docs/SlamBin_v1.1.md)

使用整路图像试压的写入方可以先添加 Kind::Jxl 通道，并按源序 append 已编码的帧。完成该路试压后调用一次 `Writer::resolveImageTrial(slot, fallback, distance)`。fallback 为空字符串时保留已写入帧，distance 为 0 表示无损，1–3 表示已获授权的有损档。fallback 为非空原因时，清空该路暂存记录并把原槽位切换至 Kind::Image，调用方须从头追加选中的原始图像。该操作记录试压字节数及回退原因，其他通道不受影响。无需试压的写入方可沿用原调用流程。

## 时间块与传感器索引

旧版 SDK 项目请重新编译，安装接入可用 `find_package(SlamBin 1.2 CONFIG REQUIRED)`。1.2 按所选时间、ASCII 传感器 ID、原 ordinal 交错存放负载。库保留源序访问方式，IMU 和图像都通过索引取址。切勿依赖同一传感器的负载物理相邻。

```cpp
slambin::Reader db("run.sbin");
auto all = db.query({});                        // 全局时间索引
auto imu = db.query({"imu0"});                 // 独立传感器时间索引
auto raw = db.query({"imu0"}, slambin::Order::Source);
if (auto r = all.next()) {
    imu.seek(r->t);
    auto first = db.lowerBoundChunk(r->t);
    if (first < db.chunkCount()) {
        auto block = db.chunk(first);
        // block.offset / block.bytes 是连续负载范围
        // block.firstIndex / block.count 是全局时间索引范围
    }
}
```

`format()` 返回 slambin.v1.1 或 slambin.v1.2。1.1 的 chunkCount 为 0 且 chunkLimits 为空。lowerBoundChunk 返回首个末时间不早于目标的块号，无命中时返回 chunkCount。若目标落在时间空洞，返回下一个块。单帧位置用 Record::storedOffset 和 storedSize。读取内容仍用 stored 校验 CRC。

Writer 第四个参数可传 `slambin::ChunkLimits{500000000, 32ull << 20}` 设置 500 ms 和 32 MiB。默认 1 秒和 64 MiB。单帧超过字节目标时独占一块。按每路源序 append 时，finish 排序、流式复制暂存负载、生成索引并验证。finish 后 Writer::chunkCount 返回发布的块数。封存期间暂存负载与最终文件会同时占用磁盘。

裁剪已有文件时，`Writer::linkStored(slot, reader, row, layout, timebase)` 按目标通道 ID 引用同类型的源记录，row 是源行号。通常传入 `reader.at(id, row).layout()`，可省略 timebase 以沿用源值。Writer 持有共享 Reader，直到封存时按时间顺序检查源记录 CRC 并直接复制字节。请保持源文件只读且内容不变。同一槽位只能引用同一个 Reader 的记录，不能混用 append、appendStored 或图像试压回退。需要立即复制或改名时仍可用 appendStored。

`finishWithProgress(callback)` 与 `finish()` 做相同的完整性检查。回调在调用线程上收到 `(SealStage, done, total)`，total 为 0 表示该阶段没有计数。Blocks 和 Decode 以记录计，Index 以通道索引和全局索引计。抛出异常或收到取消请求会终止发布。

`Reader::verifyFull()` 和封存复核共用已通过 CRC 的数据进行解码，每条记录只计一次 storedBytes。IMU 在当前线程检查，图像和点云按硬件并发数的一半调度，最少 1 路，最多 8 路。待处理任务最多为并发数的两倍，存储、临时及解码数据的合计估算预算为 256 MiB。尺寸未知或超预算的帧单独解码。该预算不包括文件映射、解码库内部工作区和用户持有的数据。


## ORBVI-4P 四目读取

链接 `SlamBin::reader` 并包含 `<slambin/orbvi.hpp>`。示例 [orbvi.cpp](examples/orbvi.cpp) 可用 `sbin_orbvi FILE [cam0 cam1 cam2 cam3 [imu0]]` 运行。程序报告组数、图像数、NV12 帧数、首组像素值和 IMU 样本数。完整示例需 SBIN_IMAGES=ON，原始平面和元数据读取无需 Qt、ROS 或 OpenCV。

```cpp
slambin::Reader db("four.sbin");
slambin::orbvi::scan(db, [](const slambin::orbvi::Group &g) {
    for (const auto &frame : g.frames) {
        if (frame.codec() == "nv12") {
            auto planes = slambin::orbvi::planes(frame);
            // 第 r 行从 planes.y.pixels.data() + r * planes.y.stride 开始。
            // UV 每两行共用一行，使用 planes.strideUV 独立寻址。
        }
    }
    return true;
}, slambin::orbvi::defaultCameras, "imu0", [](const slambin::Imu &imu) {
    // 按选定时刻 imu.t 接收实测加速度 imu.accel 和角速度 imu.gyro。
    return true;
});
```

- `orbvi::scan(db, onGroup)` 只读取四路。带 IMU 时要求同一时钟域，按所选时刻顺序回调，任一回调返回 false 即终止。相机数组按 camera_id 0 至 3 排列。组装按原始 ordinal 精确匹配，同步检查组元数据、来源话题、相机号、时基和记录时间。保留重复组号，缺路或不一致时抛出异常。随机访问使用 `orbvi::atOrdinal(db, ordinal, ids)`。单路可用 `Reader::atOrdinal`。
- SlamBin 1.1 和 1.2 的类型 2 布局以 `codec=encoding=nv12` 标识，width 和 height 为正偶数，stride_y、stride_uv 均至少为 width。逐行 Y 后接交错 UV，字节数为 `stride_y * height + stride_uv * (height / 2)`。平面视图共享原缓冲区所有权。开启图像模块后 `Record::image()` 返回 RGB8。旧版 SDK 需更新才能解码 NV12。
- 每路通道记录原话题、消息类型和 camera_id。帧布局含相机 frame_id、camera_id、两种步长和 `orbvi` 组字段。组字段含组 frame_id、group_sequence、boot_id、session_id、同步状态、时钟域、各时间来源、同步代次和年龄、估计误差、时间有效性、各路原始及同步时间、曝光微秒及有效位。uint64 以十进制字符串存储。组和子帧共用的 Header 时刻在 `Record::header_ns`。显式有损 JXL 的来源布局通过 `orbvi::sourceLayout(frame.layout())` 读取，无法恢复原始 Y/UV。

## 传感器与算法输入

[字段访问](include/slambin/fields.hpp) 提供 CloudFields，构造时保留 Cloud.points 的所有权。get 按字段及元素读取未对齐或大端数据，absoluteTime 返回可选纳秒值和不可用原因。Livox 使用 `record.timebase + offset_time`。SensorStudio 在显式选择 ROS Header 后将有效 timebase 写成该帧的 header_ns，并在通道元数据中标记 `livox_point_time_base = "header"`。此时通过 `record.layout().at("livox_original_timebase_ns")` 取得设备原始值的十进制字符串。toPcl 保留原始 PCLPointCloud2 字段和填充，projectXYZI 返回类型化点云及损失清单。将 reflectivity 用作第四列需要显式传名。

[融合输入接口](include/slambin/estimators.hpp) 与 [独立示例](examples/fusion.cpp) 按 Roles 配置 IMU、相机 ID 和 LiDAR。deliver 在回放前校验通道类型、时钟和相机 ID，按模板参数选择需要的通道。VinsFusion 调用 inputIMU、inputImage，FastLio 调用 inputIMU、inputScan，PaLvio 调用三者。摄像头分别交付，立体配对、初始化、标定和队列由接收器管理。回调返回 false 可停止。异步消费应保存带 owner 的图像或点云。

coverPointTimes 默认关闭。仅当点时间与通道共享时钟、字段语义明确时启用。示例开启此项并读取全部有效点时间边界，缺少逐点时间时拒绝运行。区间仅表明点覆盖，无物理扫描起止推断。队列按源事件入队顺序交付，默认预算 256 MiB、上限 4096 条。缺前置 IMU 的条目计数并交付，末尾缺后继的条目仍等待，调用方按算法策略处理。仅验证输入接口。

## Windows 可选桥接

发行包默认的 CMake 目标不依赖 PCL、Eigen 或 OpenCV。使用源码工程开启 SBIN_PCL、SBIN_EIGEN、SBIN_OPENCV，链接 SlamBin::pcl、SlamBin::eigen、SlamBin::opencv。PCL 使用点类型和容器头文件，需提供 Boost、Eigen3 与 PCL 的包含目录。tools/prepare_pcl.py 校验并提取已锁定的 Windows PCL 1.15.1 头文件。对应包使用 SBIN_PCL_EIGEN_ALIGNMENT=32，其他发行版按自身 Eigen 对齐要求配置。配置示例中的 CMAKE_PREFIX_PATH 还需包含工程编解码库依赖。

```powershell
cmake -S sdk -B build/sdk-plus -A x64 -DSBIN_PCL=ON -DSBIN_PCL_EIGEN_ALIGNMENT=32 -DSBIN_EIGEN=ON -DSBIN_OPENCV=ON "-DCMAKE_PREFIX_PATH=$env:CMAKE_PREFIX_PATH;$PWD/build/pcl/Library"
cmake --build build/sdk-plus --config Release
ctest --test-dir build/sdk-plus -C Release --output-on-failure
```


## 大文件与取消

Reader 对超过 256 MiB 的文件使用负载窗口，内部保留最多 8 个 16 MiB 窗口，索引独立寻址。外部持有的 Bytes 可在窗口淘汰及 Reader 销毁后继续使用。持有大量借用对象或超大帧时，进程工作集可以超过缓存大小。独立游标可并发取数，复用同一个游标需由调用者串行化。Reader::verifyInterruptible(full, cancelled) 在检查点调用取消回调，返回 true 中止并抛出异常。full 为 true 时包含语义解码。无回调的 verify 和 verifyFull 继续可用。

开启图像支持后，Record::restoredJPEG() 可取得原始 JPEG 或从可逆 JXL 恢复的 JPEG 字节。restoreJPEG(bytes, layout) 只接受 jpeg_restore 模式的 JXL，不分配像素图。需要检查像素时另用 image() 或 decodeImage。以上接口不改变磁盘格式。

