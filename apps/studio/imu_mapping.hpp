#pragma once
#include "source.hpp"
#include <QtWidgets>

namespace panels {
using namespace studio;

// Only preview the first rows here. Full indexing and validation run in Source::loose.
inline Json imuMapping(QWidget *owner, const QString &path, Json initial) {
    QFile input(path);
    require(input.open(QIODevice::ReadOnly), "无法读取 IMU 文本");
    QList<QStringList> rows;
    auto sample = QString::fromUtf8(input.read(65536));
    if (!sample.isEmpty() && sample.front() == QChar(0xfeff)) sample.remove(0, 1);
    for (auto line : sample.split('\n')) {
        line = line.section('#', 0, 0).trimmed();
        if (line.isEmpty()) continue;
        auto pos = line.indexOf(QRegularExpression("[,;]"));
        auto parts = pos < 0 ? line.simplified().split(' ') : line.split(line[pos]);
        for (auto &v : parts) v = v.trimmed();
        rows.append(parts);
        if (rows.size() == 5) break;
    }
    valid(!rows.isEmpty() && rows.front().size() >= 7 && rows.front().size() <= 512,
          "请确认时间与六轴列，预览需要 7 至 512 列");
    QDialog dialog(owner);
    dialog.setWindowTitle("IMU 字段映射    ·    " + QFileInfo(path).fileName());
    auto box = new QVBoxLayout(&dialog);
    box->setSpacing(10);
    auto top = new QHBoxLayout;
    box->addLayout(top);
    auto header = new QCheckBox("首行是表头");
    top->addWidget(header);
    top->addStretch();
    auto reset = new QPushButton("恢复建议");
    auto load = new QPushButton("载入模板");
    auto save = new QPushButton("保存模板");
    for (auto b : {reset, load, save}) top->addWidget(b);
    auto grid = new QTableWidget(7, 4);
    grid->setEditTriggers(QAbstractItemView::NoEditTriggers);
    grid->setHorizontalHeaderLabels({"目标字段", "原始列", "首条数据", "原始单位"});
    grid->verticalHeader()->hide();
    grid->verticalHeader()->setDefaultSectionSize(39);
    grid->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    grid->setMinimumHeight(314);
    box->addWidget(grid);
    const QStringList keys{"timestamp_ns","ax","ay","az","gx","gy","gz"};
    const QStringList names{"时间戳","加速度 X","加速度 Y","加速度 Z","角速度 X","角速度 Y","角速度 Z"};
    QVector<QComboBox *> cols, units;
    auto note = new QLabel;
    auto buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setText("确认映射");
    buttons->button(QDialogButtonBox::Cancel)->setText("取消");
    for (int i = 0; i < 7; ++i) {
        grid->setItem(i, 0, new QTableWidgetItem(names[i]));
        auto col = new skin::Combo;
        cols << col;
        grid->setCellWidget(i, 1, col);
        grid->setItem(i, 2, new QTableWidgetItem);
        if (i == 0 || i == 1 || i == 4) {
            auto unit = new skin::Combo;
            unit->addItem("请选择");
            unit->addItems(!i ? QStringList{"ns","us","ms","s"} :
                           i == 1 ? QStringList{"m/s^2","g"} : QStringList{"rad/s","deg/s"});
            units << unit;
            if (i) grid->setSpan(i, 3, 3, 1);
            grid->setCellWidget(i, 3, unit);
        }
    }
    box->addWidget(note);
    box->addWidget(buttons);
    auto refresh = [&] {
        QSet<int> used;
        bool ok = rows.size() > int(header->isChecked());
        auto values = rows.value(int(header->isChecked()));
        for (int i = 0; i < 7; ++i) {
            int k = cols[i]->currentIndex();
            if (k < 0 || values.value(k).isEmpty() || (header->isChecked() &&
                (rows[0].value(k).isEmpty() || rows[0].count(rows[0].value(k)) != 1))) ok = false;
            used.insert(k);
            grid->item(i, 2)->setText(values.value(k));
        }
        ok = ok && used.size() == 7;
        for (auto b : units) ok = ok && b->currentIndex() > 0;
        note->setText(ok ? "确认原始列顺序和单位后导入。SDK 输出为 ns、m/s² 和 rad/s。" :
                           "请选择七个不重复的有效列，并确认三种原始单位。");
        buttons->button(QDialogButtonBox::Ok)->setEnabled(ok);
        save->setEnabled(ok);
    };
    auto populate = [&](Json cfg, bool hasHeader) {
        QSignalBlocker block(header);
        header->setChecked(hasHeader);
        QStringList labels;
        for (int k = 0; k < rows[0].size(); ++k)
            labels << QString("%1  ·  %2").arg(k + 1).arg(rows[0][k]);
        auto names = cfg.value("columns", vector<string>{});
        auto indices = cfg.value("column_indices", vector<int>{});
        valid(names.empty() || names.size() == 7, "模板应包含时间和六轴");
        valid(indices.empty() || indices.size() == 7, "模板列号数量错误");
        for (int i = 0; i < 7; ++i) {
            QSignalBlocker guard(cols[i]);
            cols[i]->clear();
            cols[i]->addItems(labels);
            int k = indices.empty() ? i : indices[i];
            if (hasHeader) {
                auto name = names.empty() ? keys[i] : QString::fromStdString(names[i]);
                k = rows[0].indexOf(name);
                if (k < 0 && !i && names.empty())
                    k = rows[0].indexOf(QRegularExpression("^(time|timestamp|stamp|t)(_(ns|us|ms|s))?$",QRegularExpression::CaseInsensitiveOption));
            }
            cols[i]->setCurrentIndex(k);
        }
        auto u = cfg.value("units", Json::object());
        QStringList selected{
            QString::fromStdString(u.value(names.empty() ? "timestamp_ns" : names[0], "")),
            QString::fromStdString(u.value("acceleration","")),
            QString::fromStdString(u.value("angular_velocity",""))};
        if (selected[0] == "μs") selected[0] = "us";
        if (selected[2] == "°/s") selected[2] = "deg/s";
        for (int i = 0; i < 3; ++i)
            units[i]->setCurrentIndex(std::max(0, units[i]->findText(selected[i])));
        refresh();
    };
    auto config = [&] {
        Json cfg = {{"source_kind","imu_text"},{"version",1},{"header",header->isChecked()},
                    {"id",initial.value("id","imu0")},{"clock_id",initial.value("clock_id","source")},
                    {"columns",Json::array()}};
        for (int i = 0; i < 7; ++i) {
            int k = cols[i]->currentIndex();
            cfg["columns"].push_back((header->isChecked() ? rows[0].at(k) : keys.at(i)).toStdString());
            if (!header->isChecked()) cfg["column_indices"].push_back(k);
        }
        cfg["units"] = {{cfg["columns"][0].get<string>(),units[0]->currentText().toStdString()},
                        {"acceleration",units[1]->currentText().toStdString()},
                        {"angular_velocity",units[2]->currentText().toStdString()}};
        return cfg;
    };
    for (auto c : cols + units)
        QObject::connect(c,&QComboBox::currentIndexChanged,&dialog,refresh);
    bool numeric = false;
    rows[0][0].toDouble(&numeric);
    auto defaults = [&]{ populate(Json::object(), !numeric); };
    QObject::connect(reset,&QPushButton::clicked,&dialog,defaults);
    QObject::connect(header,&QCheckBox::toggled,&dialog,[&](bool on){populate(Json::object(),on);});
    QObject::connect(load,&QPushButton::clicked,&dialog,[&]{
        auto p=QFileDialog::getOpenFileName(&dialog,"载入列与单位模板",{},"YAML (*.yaml *.yml)");
        if (p.isEmpty()) return;
        try {
            auto cfg=yaml(fs::u8path(p.toStdString()));
            populate(cfg,cfg.value("header",true));
            initial=cfg;
        } catch(const std::exception &e) {
            QMessageBox::warning(&dialog,"模板错误",QString::fromUtf8(e.what()));
        }
    });
    QObject::connect(save,&QPushButton::clicked,&dialog,[&]{
        auto p=QFileDialog::getSaveFileName(&dialog,"另存列与单位模板",{},"YAML (*.yaml)");
        if (p.isEmpty()) return;
        QFile file(p);
        auto data=QByteArray::fromStdString(config().dump(2));
        if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly) ||
            file.write(data)!=data.size() || !file.flush())
            QMessageBox::warning(&dialog,"保存失败","请使用新的可写路径。");
    });
    QObject::connect(buttons,&QDialogButtonBox::accepted,&dialog,&QDialog::accept);
    QObject::connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
    dialog.resize(820,465);
    if (initial.contains("columns")) populate(initial,initial.value("header",true));
    else defaults();
#ifdef STUDIO_UI_TEST
    if (qEnvironmentVariableIsSet("STUDIO_IMU_EDITOR"))
        QTimer::singleShot(50,&dialog,[&]{
            for (auto c : units) c->setCurrentIndex(1);
            cols[2]->setCurrentIndex(cols[1]->currentIndex());
            if (save->isEnabled()) {dialog.reject();return;}
            cols[2]->setCurrentIndex(2);
            dialog.grab().save(qEnvironmentVariable("STUDIO_IMU_EDITOR") + "/imu-editor.png");
            buttons->button(QDialogButtonBox::Ok)->click();
        });
#endif
    if (!dialog.exec()) return nullptr;
    return config();
}
} // namespace panels
