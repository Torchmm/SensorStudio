# SlamBin C++ SDK 0.1 · 离线 SLAM 接入指南

适用文件协议为 SensorStudio V1.2 开发包的 SlamBin 1.1。提供 64 位 C++17 只读库、CMake 静态库目标、顺序回放、并行预取示例及测试。未实现写入器、ROS 消息转换、完整性修复或传感器同步。仅在 Linux x86_64 实测。接口处于首版，请使用相同编译器和依赖从源码构建。

## 1　构建

基础依赖为 CMake 3.18+、C++17、nlohmann/json 3.11+ 头文件与 zlib。点云增加 Zstandard，图像增加 libjxl、带内存读取接口的 libjpeg、启用简化读取接口的 libpng 1.6。压缩库由开发环境提供。参考环境为 GCC 14、nlohmann/json 3.12、libjxl 0.11、libjpeg-turbo、libpng 1.6、Zstd 1.5。软件包名和版本随系统而变。Debian 系可从以下命令开始，缺少开发包时使用本机编译的依赖路径。

```sh
sudo apt-get install build-essential cmake nlohmann-json3-dev zlib1g-dev libzstd-dev libjxl-dev libjpeg-dev libpng-dev
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
ctest --test-dir build --output-on-failure
./build/sbin_replay fixtures/reference_compact.sbin --verify
./build/sbin_replay fixtures/reference_compact.sbin imu0 lidar0
./build/sbin_ordered fixtures/reference_compact.sbin 4 imu0 cam0 cam1 lidar0
```

- 纯激光惯性工程加 `-DSBIN_IMAGES=OFF`。纯 IMU 工程再加 `-DSBIN_CLOUD=OFF`。纯视觉惯性工程只关点云。精简版能读取完整目录，未编译的解码接口不会出现在头文件中。示例只传入已启用的通道名。
- 在 Windows VS2022 使用 x64 生成器、同架构的开发库和 DLL。按需指定 CMAKE_PREFIX_PATH、JSON_INCLUDE、JXL_INCLUDE、JXL_LIBRARY、ZSTD_INCLUDE、ZSTD_LIBRARY。多配置生成器构建加 --config Release，测试加 -C Release。Windows 映射分支与 ARM64 尚未实机验证。
- SDK 本身不需要 Qt、ROS、OpenCV、PCL 或 Python。tests/make_repeat.py 仅生成性能测试文件。

## 2　接入现有算法

解压后将 SDK 目录放入工程 third_party。使用 CMake 目标让包含路径、条件宏和依赖一起传递。先定义你的应用目标，再链接。

```cmake
set(SBIN_EXAMPLES OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/SlamBinSDK_0.1)
target_link_libraries(my_slam PRIVATE SlamBin::reader)
```

以下函数展示与具体估计器的边界。三个 on... 函数由你的算法适配层提供，可分别构造 Eigen、OpenCV 和算法点云对象。通道是示例 ID，实际项目先枚举 channels()，根据传感器角色配置映射。重复实验只改输入路径、选择和时间段。

```cpp
#include <slambin/reader.hpp>

template<class Estimator>
void replay(const slambin::Reader& file, Estimator& est,
            std::int64_t begin_ns, std::int64_t end_ns) {
    file.scan({"imu0", "cam0", "lidar0"}, [&](const slambin::Record& r) {
        switch (r.channel().kind) {
        case slambin::Kind::Imu:
            est.onImu(r.imu());
            break;
        case slambin::Kind::Image:
        case slambin::Kind::Jxl:
            est.onImage(r.t, r.image());
            break;
        case slambin::Kind::PointCloud2:
        case slambin::Kind::Livox:
            est.onCloud(r.t, r.timebase, r.cloud());
            break;
        }
        return true;
    }, begin_ns, end_ns);
}
```

| 场景 | 读取方式 | 注意事项 |
|---|---|---|
| VIO 视觉惯性 | scan 选 imu0 与实际相机 | 相机配对、曝光时间定义和积分边界由算法决定 |
| LIO 激光惯性 | scan 选 imu0 与雷达 | 校验逐点时间单位和参考时刻。Livox 使用 timebase 加 offset_time |
| LVIO 激光视觉惯性 | scan 选所需相机、IMU、雷达 | 可采用 examples/ordered.cpp 的有序并行模式 |
| 单传感器异常排查 | at(id,row) 逐行检查 | 这是源序，能保留时间回跳。时间排序后的 scan 不适合诊断源序回跳 |
| 定位裁剪前一帧 | atOrdinal(id,ordinal) | 不存在时抛异常。裁剪样本的 imu0 第 0 行对应原序号 100 |
| 截取某一时段 | scan(ids,callback,start,end) | 纳秒半开区间 [start,end)，省略 end 读取到末尾。回调返回 false 停止 |

**时间语义**　scan 使用 selected_ns，保留原始 header_ns 和 record_ns。单流二分流时间索引，多流二分全局时间索引并筛选通道，源索引行号直接定位。迭代支持相同时间的多条记录，排序键依次是时间、通道名、原序号。多流时检查 clock_id 一致，用户仍需确认时间来源是否可比。同一时刻 cam0 可早于 imu0。若算法需要帧时刻及之前的 IMU 或需要下一条插值样本，应用层要缓存相机或点云直到数据满足要求。禁止因为事件已按时间排序就直接认为已同步。纳秒用 int64_t，计算相对秒先做安全整数差再乘 1e-9。

## 3　编码识别与数据所有权

| 目录类型 | 判断与接口 | 输出 |
|---|---|---|
| 1 | imu() | int64 时间、三轴加速度 m/s²、三轴角速度 rad/s，六个 double |
| 2 | layout.codec 决定 raw、jpeg、png | raw 保留步长及顺序。JPEG/PNG 输出 mono8 或 rgb8 |
| 6 | layout.mode 决定 jpeg_restore、pixel_lossless、lossy | 独立 JXL 解码。可逆 JPEG 尝试先重建原 JPEG 再按 JPEG 解码 |
| 3 / 4 | 每条记录 flags 与 0x60 按位与 | 0 直接映射，0x60 先 Zstd 后逐行逆 Byte Shuffle，单个位非法 |

- codec() 返回当前帧编码。stored() 提供带所有权的原始存储字节，读取前校验记录 CRC。image()、cloud()、imu() 自动选择路径。未支持的格式明确抛异常。图像接口限 8 位，RAW 支持 mono8、rgb8、bgr8，压缩图支持单色或 RGB，不支持透明、动画、16 位、Bayer 的像素解码。遇到这些输入可依据布局使用 stored() 自行扩展。
- 文件按只读方式映射，打开时校验头尾、目录、元数据和区域范围。需保持文件稳定，禁止在读取期间截断或原地覆盖。未压缩图像和点云通过共享指针引用映射。压缩帧返回解码后内存。Record、Image、Cloud、Bytes 可按值进入异步队列。不要只保存 data() 的裸指针。channel() 和 channels() 返回引用，须保有 Reader 或相应 Record。不要改写 Record 公共字段。
- 与 OpenCV 对接时，使用 height、width、encoding 和 stride 构造视图，mono8 用 CV_8UC1，rgb8/bgr8 用 CV_8UC3。映射只读，算法原地修改时先复制。跨线程使用时同时持有 Image 或深拷贝矩阵。RGB 和 BGR 必须明确区分。
- PointCloud2 的 layout.fields 每项为名字、偏移、ROS 字段类型、元素个数。逐帧解析或按布局缓存，point(i) 自动跳过行尾 padding。考虑字节序，用 memcpy 读取未对齐字段。Livox 紧凑记录每点 19 B，见 docs/SlamBin_v1.1.md。不要直接强转为 PCL 点类型。SDK 保留原始字段和布局，由每个算法转换为自身点结构。
- verify() 全扫 CRC、边界和索引顺序，适合首次验收与排错，日常回放按需读即可。verify() 不会逐图解码，可配合 sbin_replay --verify 进行全量解码检查。错误通过异常上报，损坏记录不自动跳过。当前按可信离线数据集设计，最多 4096 个通道、单通道元数据 64 MiB、元数据合计 128 MiB、单帧存储或输出 512 MiB。元数据初始化会整体解析，带大量 overrides 的工程须单独测试。
- 示例线程池仅限制在途记录数为工作线程数的三倍，未按解码后字节数限流。大分辨率多相机应按实际机器加内存预算。调用者线程按原 scan 顺序消费，后台只做独立解码。回调顺序稳定，算法本身的并行与可复现性需另测。

## 4　已做验证与性能边界

完整、只读 IMU、IMU + 点云三个配置均在 Linux x86_64 构建并通过 CTest。原样、归档、压缩、裁剪四份合成数据另加 mixed.sbin，测试覆盖可逆 JPEG、无损像素、PNG、JPEG、JXL 有损、点云混合编码、行填充、原序号、重复时间、时间回跳、并发只读与损坏负载。SDK 未对接真实 PA-LVIO、VINS 或 FAST-LIO 工程，未做现场轨迹验收。

```sh
python3 tests/make_repeat.py repeat.sbin
./build/sbin_ordered repeat.sbin 1
./build/sbin_ordered repeat.sbin 4
./build/sbin_ordered repeat.sbin 6
```

每次处理 4 路 × 30 帧，重复使用同一张 1250×703 RGB 隧道示意图的 JXL D2 负载，独立执行 120 次解码。计时含扫描、按帧 CRC、解码、线程调度与有序取出，不含打开文件、创建线程和 SLAM。未控制缓存与调度，非冷盘测试。三次总吞吐中位数见下表，原始输出存于 docs/benchmark.txt。

| 工作线程 | 总帧/秒中位数 | 三轮范围 |
|---:|---:|---:|
| 1 | 36.3 | 34.0–38.5 |
| 4 | 120.1 | 112.3–122.1 |
| 6 | 201.8 | 178.2–215.1 |

四路各 30 Hz 需要合计每秒 120 帧。四线程有一轮低于需求，不能据此承诺实时运行。实际机器先分别测 IMU、雷达、单目、四目、全流以及加载算法后的端到端耗时。离线回放可尽快处理全部记录，慢时使用背压，不能默默丢帧。示例只计数，接入时在 examples/ordered.cpp 的 deliver 函数替换为算法输入队列。
