# 开发起点与验证边界

本包基于 SensorStudio V1.2 开发资料、原型 V0.5、SlamBin 1.1 与 SDK 0.1 整合。当前状态对应参考工程，不代表目标桌面、正式 CLI 和 SDK 1.0 已完成。

| 项目 | 交付前验证范围 |
|---|---|
| 标准库自检 | 校验参考输入与原型、SQLite 计数、IMU 字节、异常、裁剪、错误拒绝和压缩索引 |
| C++ SDK | Linux x86_64、GCC 14、完整解码。reader 与 ordered 两项 CTest |
| 独立消费端 | 单独项目以 add_subdirectory 链接 SlamBin::reader，按传感器选取模式运行五项 CTest |
| CLI 验收工具 | --self-test 使用静态参考文件和错误对照。--exe 须由未来真实 CLI 完成 |
| 未作结论 | 目标产品、独立安装包、硬件吞吐、真实外场数据、SLAM 定位精度、Windows 与 ARM64 产品验证 |

tests/sdk_consumer 的 VIO、LIO、LVIO 代表所选的传感器组合。测试只验证选通、时序、数据和计数，没有调用实际估计器。原型和 SDK 历史性能数字只作参考。
