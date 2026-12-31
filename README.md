# SensorStudio

基于 C++17、Qt 6 Widgets 和 CMake 的多传感器数据工作台。支持导入 ROS 1 Bag、ROS 2 SQLite3 和独立传感器文件，映射话题、联动浏览、分析时间质量、比较压缩效果并导出 SlamBin 1.2。独立 C++ SDK 提供 Reader、Writer、Replay 和算法适配接口。

![SensorStudio 数据浏览界面，联动显示三维点云、相机画面、IMU 曲线和多通道时间轴](docs/images/sensorstudio-workbench.png)

[使用指南](docs/GUIDE.md) · [SDK](sdk/README.md) · [实测与限制](docs/RELEASE.md) · [验收矩阵](docs/ACCEPTANCE.csv) · [开发进度](docs/PROGRESS.md)

支持 ORBVI-4P 的 ROS 2 `orbvi_usb_msgs/msg/ImageGroup`，可直接导入四路 NV12 与 IMU、按组分析和转为 .sbin。参见 [映射模板](examples/orbvi.yaml) 及 [独立 C++ 四目示例](sdk/examples/orbvi.cpp)。启用 STUDIO_ROS_EXPORT_TESTS 后运行 `ctest --preset windows -R orbvi --output-on-failure`。可设置 ORBVI_MSG_DIR 指向驱动的 orbvi_usb_msgs/msg 目录，使用上游定义生成 CDR 测试包。此测试不需要设备。

本仓库只维护源码、构建配置和技术文档。测试样本可在全新检出目录生成，生成器会拒绝覆盖现有数据。

## Windows 源码构建

使用 Visual Studio 2022 x64 的 C++ 工具链、CMake 3.21+、Python 3.12 和 vcpkg。先将 VCPKG_ROOT 指向 vcpkg 根目录并确保 vcpkg 在 PATH 中。以下 PowerShell 命令会下载构建依赖。

```powershell
git clone https://github.com/Torchmm/SensorStudio.git
Set-Location SensorStudio
vcpkg install zlib libpng libjpeg-turbo zstd bzip2 lz4 sqlite3 opencv4 --triplet x64-windows
python -m pip install numpy Pillow imagecodecs zstandard lz4 -r apps/adapters/requirements.txt
python tools/bootstrap_samples.py
python tools/check_pack.py
python tools/prepare_win.py
$env:PATH = "$PWD/build/deps/Library/bin;$PWD/build/deps/6.8.1/msvc2022_64/bin;$env:VCPKG_ROOT/installed/x64-windows/bin;$env:PATH"
$env:PYTHONUTF8 = "1"
cmake --preset windows -DSTUDIO_ROS_EXPORT_TESTS=ON
cmake --build --preset windows
./tools/stage-win.ps1
ctest --preset windows
./build/windows/Release/sensorstudio_gui.exe
```

打开 `fixtures/trial.bag` 或 `fixtures/trial_db3` 可体验导入和导出。生成的图像为测试图，不能用于现场性能验收。实采数据、构建目录、发布包和本机运行日志不入库。进度和验收表中的部分证据路径对应本地测试产物。Ubuntu 构建与独立 SDK 测试命令见 [CI 配置](.github/workflows/test.yml)。

## 从这里开始

- [全项目开发指导书](SensorStudio_SlamBin_Codex开发总任务书_V2.0.md) 为唯一产品任务入口。各章自带接口约束、测试与优先级。
- 原始 HTML 原型和随包样本仅在离线开发包中提供。
- [SlamBin 1.2 文件协议](contracts/SlamBin_v1.2.md) 采用时间分块、全局时间索引与每传感器独立索引。[SDK](sdk/README.md) 同时读取 [1.1](contracts/SlamBin_v1.1.md)。用 `sensorstudio convert old.sbin --format sbin --output new.sbin` 无重编码升级，`sensorstudio inspect new.sbin --chunks` 查看时间块。
- [参考工具说明](docs/REFERENCE_TOOLS.md) 列出 Python 环境、合成 Bag、静态图像与 .sbin 示例。
- [交付基线](docs/BASELINE.md) 记录交付前的工具和参考测试，生产软件仍需开发。

```sh
python tools/check_pack.py
python tools/accept_product.py --self-test
```

两条命令仅需 Python 3.10+ 标准库。完整 SDK 构建依赖请见指导书 §09.8。构建 CLI 后可运行 `python tools/accept_product.py --exe <实际可执行路径>`。

源码版生成的 SHA256SUMS 用于校验本地生成的输入、模板、协议和 SDK 样本。开发过程中的源码和进度表可编辑。独立 SDK 保留自己的 fixtures 目录，便于单独构建和发布。
