# SensorStudio 工程入口

本目录的开发总任务以 [SensorStudio_SlamBin_Codex开发总任务书_V2.0.md](SensorStudio_SlamBin_Codex开发总任务书_V2.0.md) 为准。接到开发任务时先读 §01、§12 及当前阶段涉及的章节。检查现有工作树，再从 docs/PROGRESS.md 记录的可执行项继续。

1. 先复测 SDK、样本和独立消费者。复用 sdk/，保持 SlamBin 文件协议 1.1。补齐写入和安装能力。
2. 执行 M0–M9，交付桌面、CLI、独立 SDK、可选桥接、测试和文档。优先打通真实数据输入至独立程序读回。参考工具与 HTML 演示不能代替产品。
3. 原始数据只读。禁止静默有损、删帧、改时刻或更改源文件。禁止添加视频压缩、MCAP、标定与时间同步。已选通道与显示显隐分开。
4. 每阶段更新 docs/PROGRESS.md、docs/ACCEPTANCE.csv 和证据路径。测试须在实际环境复核，原型与样本结果不能标成产品通过。
