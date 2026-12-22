#pragma once
#include <QtWidgets>
#include "export.hpp"
namespace panels {
using namespace studio;
inline void acceptButtons(QDialog &d, QFormLayout *form) {
    auto ok = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    QObject::connect(ok, &QDialogButtonBox::accepted, &d, &QDialog::accept);
    QObject::connect(ok, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    form->addRow(ok);
}
inline void saveJson(QWidget *parent, const Json &report) {
    auto path = QFileDialog::getSaveFileName(parent, "报告", "", "JSON (*.json)");
    if (path.isEmpty())
        return;
    QFile file(path);
    auto bytes = QByteArray::fromStdString(report.dump(2));
    require(file.open(QIODevice::NewOnly | QIODevice::WriteOnly) &&
                file.write(bytes) == bytes.size() && file.flush(),
            "报告写入失败");
}
inline Json relative(Source &s, const Json &plan, Json range, const AnalysisIndex *index=nullptr) {
    if (!range.is_null() && !range.contains("origin_ns")) {
        if (index && !index->stamps.empty()) {
            range["origin_ns"]=to_string(index->origin);
            return range;
        }
        viewport::Timeline time;
        time.build(s, plan);
        range["origin_ns"] = to_string(time.times.front());
    }
    return range;
}
inline Json processRos(Source &s, const Json &plan, QString fmt, QString file, const Json &range,
                       bool accept) {
    auto config = validate(s, plan);
    QStringList ids;
    for (auto &c : config.at("channels"))
        ids << QString::fromStdString(c.at("id").get<string>());
    QTemporaryDir temp;
    require(temp.isValid(), "临时目录不可用");
    QFile mapping(temp.filePath("mapping.yaml"));
    auto data = QByteArray::fromStdString(plan.dump());
    require(mapping.open(QIODevice::WriteOnly) && mapping.write(data) == data.size() &&
                mapping.flush(),
            "临时映射写入失败");
    mapping.close();
    QDir dir(QCoreApplication::applicationDirPath());
    QString adapter;
    for (auto path : {"../apps/adapters/ros_export.py", "../../../apps/adapters/ros_export.py",
                      "../../../../apps/adapters/ros_export.py"})
        if (QFile::exists(dir.filePath(path))) {
            adapter = dir.absoluteFilePath(path);
            break;
        }
    require(!adapter.isEmpty(), "找不到 ROS 回写适配器");
    auto binary = dir.absoluteFilePath(
#ifdef Q_OS_WIN
        "sensorstudio.exe"
#else
        "sensorstudio"
#endif
    );
    QStringList args = {"-X",         "utf8",
                        adapter,      QString::fromStdString(fs::absolute(s.path).u8string()),
                        "--exe",      binary,
                        "--mapping",  mapping.fileName(),
                        "--format",   fmt,
                        "--output",   file,
                        "--channels", ids.join(',')};
    if (accept)
        args << "--accept-header-seq-change";
    if (!range.is_null()) {
        valid(range.contains("end_exclusive"), "ROS 选区需要终点");
        args << "--relative-ns" << QString::fromStdString(range.at("start").get<string>())
             << QString::fromStdString(range.at("end_exclusive").get<string>());
    }
    QProcess proc;
    proc.start(qEnvironmentVariable("SENSORSTUDIO_PYTHON", "python"), args);
    require(proc.waitForStarted(), "需要 Python 和 rosbags 0.11.3");
    while (!proc.waitForFinished(150) && proc.state() != QProcess::NotRunning) {
        if (s.cancel && s.cancel()) {
            proc.kill();
            proc.waitForFinished();
            checkpoint(s.cancel);
        }
    }
    if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode())
        throw Error(5, "ros", proc.readAllStandardError().right(1800).toStdString());
    return Json::parse(proc.readAllStandardOutput().toStdString());
}
} // namespace panels
