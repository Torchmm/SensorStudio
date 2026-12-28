#include "codecs.hpp"
#include <slambin/orbvi.hpp>
#include "points.hpp"
#include "analysis.hpp"
#include "export.hpp"
#include <QtWidgets>
#include <QtConcurrent>
#include "viewer.hpp"
#include "workcache.hpp"
#include "sheets.hpp"
#include "dialogs.hpp"
#include "charts.hpp"
#include "imu_mapping.hpp"
#include "imu_axes.hpp"
#include "livox_time.hpp"
using namespace studio;
namespace {
QString q(const string &v) { return QString::fromUtf8(v.data(), qsizetype(v.size())); }
Path pathOf(const QString &s) { return fs::u8path(s.toUtf8().toStdString()); }
QString pretty(const Json &j) { return q(j.dump(2)); }
QString livoxLabel(LivoxBasis basis) {
    return basis == LivoxBasis::Header ? "ROS Header" : "原始 timebase";
}
QString livoxHint(const Json &preview, LivoxBasis basis, bool &warning) {
    warning = true;
    if (preview.contains("error"))
        return "抽查未完成 · " + q(preview.at("error"));
    const auto &check = preview.at("check");
    if (check.at("invalid_header") != 0)
        return "抽查发现无效 Header · 这些帧不能使用 ROS Header";
    auto delta = q(check.at("peak_timebase_minus_header_ns")).toDouble() / 1e9;
    auto hint = QString("抽查 %1 帧 · timebase − Header 最大偏差 %2%3 s")
                    .arg(check.at("checked").get<u64>())
                    .arg(delta > 0 ? "+" : "").arg(delta, 0, 'f', 9);
    bool raw = check.at("original_scan_mismatch") != 0;
    bool header = check.at("header_scan_mismatch") != 0;
    bool mismatch = basis == LivoxBasis::Header ? header : raw;
    warning = check.at("timebase_header_mismatch") != 0 || mismatch;
    if (mismatch && !header)
        return hint + " · 基准异常，建议 ROS Header";
    if (mismatch && !raw)
        return hint + " · 基准异常，建议原始 timebase";
    if (mismatch)
        return hint + " · 与帧时间相差超过 1 s，请检查映射";
    return warning ? hint + " · 所选基准与帧时间偏差在 1 s 内" : hint;
}
struct TaskMeter {
    QMutex mutex;
    QString stage;
    u64 done = 0, total = 0;
};
struct Result {
    Progress report;
    Json info;
    QImage image;
    std::array<QImage, 4> variants, heat;
    std::shared_ptr<Source> source;
    QString error, meta;
    QByteArray identity;
    bool hit = false;
};
QImage thumbnail(Frame &f, bool full = false, bool luma = false) {
    auto &a = f.layout;
    QImage im;
    if (a["codec"] == "jxl" || a["codec"] == "nv12") {
        auto x = luma && a["codec"] == "nv12"
                     ? orbvi::planes(borrow(f.data), a).y
                     : decodeImage(borrow(f.data), a);
        im = QImage(x.pixels.data(), x.width, x.height, x.stride,
                    x.encoding == "mono8" ? QImage::Format_Grayscale8 : QImage::Format_RGB888)
                 .copy();
        if (luma && a["codec"] == "jxl")
            im = im.convertToFormat(QImage::Format_Grayscale8);
    } else if (a["codec"] != "raw")
        im = QImage::fromData(f.data.data(), int(f.data.size()));
    else {
        string e = a["encoding"];
        auto fmt = e == "rgb8"   ? QImage::Format_RGB888
                   : e == "bgr8" ? QImage::Format_BGR888
                                 : (e.find("16") != string::npos ? QImage::Format_Grayscale16
                                                                 : QImage::Format_Grayscale8);
        if (fmt == QImage::Format_Grayscale16 && a.at("big_endian")) {
            for (unsigned row = 0; row < a["height"].get<unsigned>(); row++)
                for (unsigned col = 0; col < a["width"].get<unsigned>(); col++) {
                    auto p = f.data.data() + row * a["step"].get<unsigned>() + 2 * col;
                    std::swap(*p, p[1]);
                }
        }
        im = QImage(f.data.data(), a["width"].get<int>(), a["height"].get<int>(),
                    a["step"].get<int>(), fmt);
    }
    if (full)
        return a["codec"] == "raw" ? im.copy() : im;
    return im.scaled(420, 170, Qt::KeepAspectRatio, Qt::SmoothTransformation).copy();
}
QImage plot(Source &src, const Topic &t, size_t row) {
    QImage img(400, 175, QImage::Format_RGB32);
    img.fill(QColor("#0e131a"));
    QPainter p(&img);
    p.setPen(QColor("#253340"));
    for (int x = 0; x < 400; x += 25)
        p.drawLine(x, 0, x, 175);
    for (int y = 0; y < 175; y += 25)
        p.drawLine(0, y, 400, y);
    if (t.kind == Kind::Imu) {
        auto first = row > 48 ? row - 48 : 0, last = std::min(t.rows.size(), first + 97);
        std::array<QPolygonF, 6> lines;
        QColor colors[] = {QColor("#44e5bc"), QColor("#ffb660"), QColor("#899dff")};
        for (size_t i = first; i < last; i++) {
            auto f = decode(src, t, i, Json::object());
            for (int k = 0; k < 6; k++) {
                double x;
                std::memcpy(&x, f.data.data() + 8 * (k + 1), 8);
                if (std::isfinite(x))
                    lines[k] << QPointF(8 + (i - first) * 4, 0.0 + x);
            }
        }
        for (int k = 0; k < 6; k++) {
            auto bounds = lines[k].boundingRect();
            double scale = 16 / std::max(1e-8, bounds.height());
            for (auto &pt : lines[k])
                pt.setY(17 + 26 * k - (pt.y() - bounds.center().y()) * scale);
            p.setPen(colors[k % 3]);
            p.drawPolyline(lines[k]);
            p.drawText(374, 21 + k * 26, QStringList{"ax", "ay", "az", "gx", "gy", "gz"}[k]);
        }
        p.setPen(Qt::white);
        p.drawLine(int(8 + (row - first) * 4), 0, int(8 + (row - first) * 4), 175);
    } else {
        auto f = decode(src, t, row, Json::object());
        PointView v(f);
        int x = v.index("x"), y = v.index("y"), z = v.index("z");
        QPolygonF points;
        for (u64 i = 0; i < v.width * v.height; i += std::max<u64>(1, v.width * v.height / 40000)) {
            double a = v.get(i, x), b = v.get(i, y), c = v.get(i, z);
            if (std::isfinite(a + b + c))
                points << QPointF(a - .4 * b, .3 * b - c);
        }
        auto bounds = points.boundingRect();
        auto scale =
            std::min(372 / std::max(.1, bounds.width()), 143 / std::max(.1, bounds.height()));
        p.setPen(QPen(QColor("#44e5bc"), points.size() < 200 ? 4 : 1));
        for (auto pt : points)
            p.drawPoint((pt - bounds.center()) * scale + QPointF(200, 88));
        p.setPen(Qt::white);
        p.drawText(6, 16, QString("XZ  ·  %1 / %2").arg(points.size()).arg(v.width * v.height));
    }
    return img;
}
class Studio : public QWidget {
    QVBoxLayout *mainLayout = new QVBoxLayout(this);
    QLabel *empty = nullptr;
    QWidget *workspace = new QWidget, *toolsRow = new QWidget, *pageBody = nullptr;
    QStackedWidget *deck = new QStackedWidget;
    QVector<QPushButton *> tabs;
    QPushButton *finish = new QPushButton("完成导入");
    viewport::View *view = nullptr;
    std::shared_ptr<Source> committed;
    std::shared_ptr<QMutex> io = std::make_shared<QMutex>();
    Json accepted;
    QString dataset, metadata, draftName, draftMeta;
    QLabel *message = new QLabel("等待导入  ·  ROS 1 Bag   /   ROS 2 SQLite3");
    QLabel *title = new QLabel("尚未选择数据源");
    QLabel *count = new QLabel;
    QLabel *image = new QLabel;
    QLineEdit *search = new QLineEdit;
    QLineEdit *start = new QLineEdit;
    QLineEdit *end = new QLineEdit;
    QTableWidget *table = new QTableWidget(0, 7);
    QPlainTextEdit *details = new QPlainTextEdit;
    QComboBox *preset = new skin::Combo;
    QTimer *timer = new QTimer(this);
    QSlider *track = new QSlider(Qt::Horizontal);
    QPushButton *play = nullptr;
    QCheckBox *visible = new QCheckBox("显示预览");
    QSpinBox *ordinal = new QSpinBox;
    QPushButton *cancel = new QPushButton("取消任务");
    QPushButton *exportBtn = nullptr, *badge = nullptr;
    QProgressBar *activity = new QProgressBar;

    skin::Shade *shade = new skin::Shade(this);
    skin::Sheet *mapSheet = nullptr;
    QPointer<skin::Sheet> floating, exportReturn;
    QSet<QString> excludedExports;
    std::function<Json()> draftInterval;
#ifdef STUDIO_UI_TEST
    int draftStep = 0;
    std::function<void()> checkDraft;
#endif
    void applyTrial(int k) {
        if (exportReturn)
            exportReturn->findChild<QComboBox *>("exportPolicy")->setCurrentIndex(k);
        else
            preset->setCurrentIndex(k);
    }
    QLabel *summaryRow = nullptr;
    QComboBox *clockChoice = nullptr;
    QMenu *jobsMenu = nullptr;
    int importType = 0;
    QVector<QPushButton *> inputTabs;
    QString selectInput(int k) {
        auto filters = QStringList{"ROS 1 Bag (*.bag)", "ROS 2 Bag (*.db3 metadata.yaml)",
                                   "图像序列 (*.png *.jpg *.jpeg *.bmp)",
                                   "IMU 文本 (*.csv *.txt *.bin)", "点云文件 (*.bin *.pcd)"};
        return QFileDialog::getOpenFileName(this, "选择文件", "",
                                            filters.value(k, "SlamBin (*.sbin)"));
    }
    void syncInputType() {
        if (!src || src->topics.empty())
            return;
        auto &first = src->topics.front();
        importType = src->sbin                   ? 5
                     : first.encoding == "ros1"  ? 0
                     : first.encoding == "cdr"   ? 1
                     : first.kind == Kind::Image ? 2
                     : first.kind == Kind::Imu   ? 3
                                                 : 4;
        for (int j = 0; j < inputTabs.size(); ++j)
            inputTabs[j]->setChecked(j == importType);
    }
    void closeSurface() {
        if (busy) {
            *stop = true;
            return;
        }
        if (exportReturn) {
            if (floating) floating->deleteLater();
            floating = exportReturn;
            exportReturn = nullptr;
            shade->showSheet(floating);
            return;
        }
        bool mappingOpen = shade->current() == mapSheet;
        shade->dismiss();
        if (floating) {
            floating->deleteLater();
            floating = nullptr;
        }
        if (mappingOpen)
            abandon();
        else if (view && deck->currentWidget() == view) {
            view->setFocus();
            view->sendSelection();
        }
    }
    skin::Sheet *surface(QString caption, int w = 660, int h = 640) {
        auto next = new skin::Sheet(caption, w, h);
        if (floating)
            floating->deleteLater();
        floating = next;
        connect(next->closeButton, &QPushButton::clicked, this, [this] { closeSurface(); });
        if (view)
            view->halt();
        shade->showSheet(next);
        return next;
    }
    void importChooser() {
        auto sheet = surface("导入数据");
        auto entries = sheet->body;
        QStringList headings = {"SlamBin 1.1 / 1.2 · 本地目录预览", "IMU 文本 · 本地分析",
                                "点云 BIN · 本地分析", "图像 · 本地分析",
                                "ROS 1 / ROS 2 与多通道映射"};
        QStringList notes = {
            "查看 .sbin 通道、记录数和负载大小", "CSV / TXT / BIN，按原始顺序检查六轴数据和时间戳",
            "单帧 XYZI，每点 4 个小端 Float32，支持 PCD", "单张 PNG / JPEG / BMP，查看灰度和清晰度",
            "选择话题、通道命名和单位设置"};
        for (int k = 0; k < headings.size(); ++k) {
            auto b = button(entries, "", [this, k] {
                if (!k) {
                    auto f =
                        QFileDialog::getOpenFileName(this, "打开 SlamBin", "", "SlamBin (*.sbin)");
                    if (!f.isEmpty()) {
                        closeSurface();
                        open(f);
                    }
                } else
                    chooseInput(QList<int>{0, 3, 4, 2, 0}[k]);
            });
            b->setObjectName("entry");
            b->setAccessibleName(headings[k]);
            b->setFixedHeight(74);
            auto row = new QHBoxLayout(b);
            row->setContentsMargins(18, 0, 12, 0);
            row->setSpacing(16);
            auto glyph =
                skin::icon(QStringList{"db", "pulse", "box", "camera", "db"}[k], QColor("#44e5bc"));
            glyph->setFixedSize(23, 23);
            glyph->setScaledContents(true);
            row->addWidget(glyph);
            auto copy = new QVBoxLayout;
            copy->setSpacing(4);
            copy->setAlignment(Qt::AlignVCenter);
            copy->addWidget(skin::text(headings[k], "section"));
            copy->addWidget(skin::text(notes[k], "muted"));
            row->addLayout(copy, 1);
            for (auto l : b->findChildren<QLabel *>())
                l->setAttribute(Qt::WA_TransparentForMouseEvents);
        }
        entries->addWidget(skin::text("本地分析仅读取源文件，不上传数据。", "muted"));
        auto tasks=button(sheet->foot,"任务记录",[this]{history();});
        tasks->setObjectName("flat");
        auto batch=button(sheet->foot,"批量转换",[this]{jobs(0);});
        batch->setObjectName("flat");
#ifndef STUDIO_UI_TEST
        auto paths = QSettings("SensorStudio","Workbench").value("recent").toStringList();
        if (!paths.isEmpty()) {
            auto recent = button(sheet->foot, "最近数据集", []{});
            auto menu = new QMenu(recent);
            recent->setMenu(menu);
            for (auto &p : paths) {
                auto a = menu->addAction(QDir::toNativeSeparators(p).replace("&","&&"), this, [this,p]{
                    if (!QFileInfo::exists(p)) { error("文件已移动或删除，请重新选择"); return; }
                    closeSurface();
                    open(p);
                });
                a->setToolTip(p);
            }
            menu->addSeparator();
            menu->addAction("清空最近记录",this,[recent]{
                QSettings("SensorStudio","Workbench").remove("recent");
                recent->hide();
            });
        }
#endif
        sheet->foot->addStretch();
        button(sheet->foot, "关闭窗口", [this] { closeSurface(); });
    }
    void chooseInput(int index) {
        auto sheet = surface("通道映射", 660, 500);
        auto tabsLayout = new QHBoxLayout;
        sheet->body->addLayout(tabsLayout);
        auto types = QStringList{"ROS 1 Bag", "ROS 2 Bag", "图像序列", "IMU 文本", "点云文件"};
        auto filters = QStringList{"*.bag", "*.db3 metadata.yaml", "*.png *.jpg *.jpeg *.bmp",
                                   "*.csv *.txt *.bin", "*.bin *.pcd"};
        for (int i = 0; i < types.size(); ++i) {
            auto b = button(tabsLayout, types[i], [this, i] { chooseInput(i); });
            b->setCheckable(true);
            b->setChecked(i == index);
        }
        tabsLayout->addStretch();
        auto drop = button(sheet->body, "", [=] {
            auto f = selectInput(index);
            if (!f.isEmpty()) {
                closeSurface();
                open(f);
            }
        });
        drop->setObjectName("drop");
        drop->setFixedHeight(125);
        auto lines = new QVBoxLayout(drop);
        lines->addWidget(skin::icon("import", QColor("#44e5bc")), 0, Qt::AlignCenter);
        lines->addWidget(skin::text("选择文件或拖放到此处"), 0, Qt::AlignCenter);
        lines->addWidget(skin::text(filters[index], "muted"), 0, Qt::AlignCenter);
        for (auto l : drop->findChildren<QLabel *>())
            l->setAttribute(Qt::WA_TransparentForMouseEvents);
        sheet->body->addWidget(skin::text("通道映射预览", "section"));
        sheet->body->addWidget(skin::muted("选择文件后，自动读取输入源、消息类型和可用通道。"));
        sheet->body->addStretch();
        button(sheet->foot, "打开目录", [this] {
            auto dir = QFileDialog::getExistingDirectory(this, "打开 ROS 2 或图片目录");
            if (!dir.isEmpty()) {
                closeSurface();
                open(dir);
            }
        });
        sheet->foot->addStretch();
        button(sheet->foot, "返回", [this] { importChooser(); });
        button(sheet->foot, "取消", [this] { closeSurface(); });
    }
    void syncTopic() {
        int row = table->currentRow();
        if (row < 0 || !src || !clockChoice)
            return;
        auto combo = qobject_cast<QComboBox *>(table->cellWidget(row, 5));
        if (!combo)
            return;
        QSignalBlocker quiet(clockChoice);
        clockChoice->clear();
        for (int i = 0; i < combo->count(); ++i) {
            auto value = combo->itemText(i);
            clockChoice->addItem(value == "header"     ? "消息头时间"
                                 : value == "record"   ? "记录时间"
                                 : value == "timebase" ? "设备时间"
                                 : value == "file"     ? "文件时间"
                                                       : "已选时间",
                                 value);
        }
        clockChoice->setCurrentIndex(combo->currentIndex());
        clockChoice->setEnabled(combo->isEnabled() && combo->count() > 1);
        auto &topic = src->topics[idx(row)];
        summaryRow->setText(QString("%1   ·   %2 条   ·   %3")
                                .arg(q(topic.name))
                                .arg(topic.rows.size())
                                .arg(table->item(row, 6)->text()));
        summaryRow->setToolTip(q(topic.name + "\n" + topic.original));
    }
    void clearBadge() {
        if (badge)
            badge->setText("数据诊断");
    }
    QWidget *controls = new QWidget;
    std::function<void(bool)> compactHeader;
    void resizeEvent(QResizeEvent *e) override {
        QWidget::resizeEvent(e);
        if (shade)
            shade->setGeometry(rect());
        if (compactHeader)
            compactHeader(width() < 1190);
    }
    std::shared_ptr<Source> src;
    std::shared_ptr<std::atomic_bool> stop = std::make_shared<std::atomic_bool>(false);
    Json mapping;
    QByteArray draftIdentity, identity;
    std::shared_ptr<AnalysisIndex> analysisIndex;
    workcache::Store store;
    QByteArray reportKey;
    Json lastDiagnosticOptions, lastDiagnosticInterval;
    std::shared_ptr<Json> savedReport;
    bool busy = false;
#ifdef STUDIO_UI_TEST
    QString testDir;
    bool viewOnly = false;
    QElapsedTimer loading;
#endif
    using Done = std::function<void(Result)>;
    template <class F> void task(QString stage, F work, Done done) {
        if (busy)
            return;
        busy = true;
        *stop = false;
        if (shade->isVisible()) {
            shade->current()->setEnabled(false);
            shade->notice(stage, true);
        }
        if (view)
            view->halt();
        deck->setEnabled(false);
        toolsRow->setEnabled(false);
        controls->setEnabled(false);
        cancel->show();
        activity->setRange(0, 0);
        activity->setTextVisible(false);
        activity->show();
        message->setText(stage);
        message->setToolTip(stage);
        auto watcher = new QFutureWatcher<Result>(this);
        auto meter = std::make_shared<TaskMeter>();
        auto timer = new QTimer(watcher);
        bool diagnostic = stage.startsWith("检查采样时序") || stage.startsWith("全量分析");
        auto before = badge->text();
        if (diagnostic) badge->setText("数据诊断  …");
        connect(timer, &QTimer::timeout, this, [this, meter, diagnostic] {
            QMutexLocker lock(&meter->mutex);
            if (*stop) {
                message->setText("正在取消，等待当前操作结束…");
                return;
            }
            if (meter->stage.isEmpty())
                return;
            auto label = meter->stage;
            if (meter->total) {
                if (diagnostic && width() > 1060)
                    badge->setText(QString("数据诊断  %1%").arg(int(100. * meter->done / meter->total)));
                activity->setRange(0, 1000);
                activity->setValue(int(1000. * meter->done / meter->total));
                label += QString("   %1 / %2   ·   %3%")
                             .arg(meter->done)
                             .arg(meter->total)
                             .arg(100. * meter->done / meter->total, 0, 'f', 1);
            } else
                activity->setRange(0, 0);
            message->setText(label);
            if (shade->isVisible())
                shade->notice(label, true);
            message->setToolTip(label);
        });
        timer->start(120);
        connect(watcher, &QFutureWatcher<Result>::finished, this, [=] {
            timer->stop();
            if (diagnostic) badge->setText(before);
            auto r = watcher->result();
            watcher->deleteLater();
            busy = false;
            if (shade->isVisible()) {
                shade->current()->setEnabled(true);
                shade->notice({});
            }
            deck->setEnabled(true);
            toolsRow->setEnabled(true);
            controls->setEnabled(true);
            cancel->hide();
            activity->hide();
            if (shade->isVisible() && shade->current()->property("scanning").toBool())
                closeSurface();
            if (!r.error.isEmpty()) {
                if (*stop)
                    message->setText("任务已取消 · 本次结果未完成");
                else
                    error(r.error);
                return;
            }
            try {
                done(std::move(r));
            } catch (std::exception &e) {
                error(QString::fromUtf8(e.what()));
            }
        });
        watcher->setFuture(QtConcurrent::run([work, meter, lock = io]() mutable {
            QMutexLocker guard(lock.get());
            Result r;
            r.report = [meter](const string &stage, u64 done, u64 total) {
                QMutexLocker lock(&meter->mutex);
                if (!done || meter->stage.isEmpty())
                    meter->stage = q(stage);
                meter->done = done;
                meter->total = total;
            };
            try {
                work(r);
            } catch (const Error &e) {
                r.error = q(e.topic + " " + e.ordinal + " " + e.what());
            } catch (const std::exception &e) {
                r.error = QString::fromUtf8(e.what());
            }
            return r;
        }));
    }
    void error(QString s) {
        message->setText("需处理  ·  " + s);
        message->setToolTip(s);
        if (shade->isVisible())
            shade->notice(s);
#ifdef STUDIO_UI_TEST
        qWarning() << s;
        QCoreApplication::exit(1);
#endif
    }
    template <class F> QPushButton *button(QBoxLayout *box, QString name, F act) {
        auto b = new QPushButton(name);
        box->addWidget(b);
        connect(b, &QPushButton::clicked, this, [=] {
            try {
                act();
            } catch (std::exception &e) {
                error(QString::fromUtf8(e.what()));
            }
        });
        return b;
    }
    int idx(int row) const { return table->item(row, 1)->data(Qt::UserRole).toInt(); }
    bool checked(int row) const { return table->item(row, 0)->checkState() == Qt::Checked; }
    void status() {
        clearBadge();
        int n = 0;
        QMap<QString, int> freq;
        for (int i = 0; i < table->rowCount(); ++i)
            if (checked(i)) {
                ++n;
                freq[table->item(i, 4)->text().toLower()]++;
            }
        bool ok = true;
        QSignalBlocker blocker(table);
        for (int i = 0; i < table->rowCount(); ++i) {
            auto &t = src->topics[idx(i)];
            auto id = table->item(i, 4)->text();
            auto &c = mapping.at("channels").at(idx(i));
            QString label = q(t.reason);
            QColor color("#8896a5");
            if (t.reason.empty()) {
                label = t.orbvi ? QString("四目 · %1").arg(t.camera) : "可导入";
                color = QColor("#44e5bc");
                if (t.kind == Kind::PointCloud2 && !c.contains("point_time")) {
                    label = "点时未确认";
                    color = QColor("#ffb660");
                }
                if (checked(i) &&
                    (freq[id.toLower()] > 1 ||
                     !QRegularExpression("^[A-Za-z][A-Za-z0-9_]{0,30}$").match(id).hasMatch())) {
                    label = "别名冲突或非法";
                    color = QColor("#ff776f");
                    ok = false;
                }
            }
            auto cell = table->item(i, 6);
            cell->setText(label);
            cell->setForeground(color);
            cell->setToolTip(label);
        }
        count->setText(QString("已选  %1 / %2").arg(n).arg(table->rowCount()));
        finish->setEnabled(n && ok);
        table->setColumnHidden(6, ok && table->isColumnHidden(3));
        syncTopic();
    }
    void filter() {
        for (int i = 0; i < table->rowCount(); i++)
            table->setRowHidden(i,
                                !(table->item(i, 1)->text() + " " + q(src->topics[idx(i)].original))
                                     .contains(search->text(), Qt::CaseInsensitive));
    }
    void select(int op) {
        QSignalBlocker b(table);
        for (int i = 0; i < table->rowCount(); i++)
            if (!table->isRowHidden(i) && src->topics[idx(i)].reason.empty())
                table->item(i, 0)->setCheckState(
                    (op == 1 || (op == 2 && !checked(i))) ? Qt::Checked : Qt::Unchecked);
        status();
    }
    Json current() {
        auto m = mapping;
        for (int i = 0; i < table->rowCount(); i++) {
            auto &c = m["channels"][idx(i)];
            c["enabled"] = checked(i);
            if (!src->topics[idx(i)].reason.empty())
                continue;
            c["id"] = table->item(i, 4)->text().toStdString();
            c["time_source"] =
                static_cast<QComboBox *>(table->cellWidget(i, 5))->currentText().toStdString();
        }
        return m;
    }
    void populate() {
        QSignalBlocker b(table);
        table->setSortingEnabled(false);
        table->setRowCount(0);
        for (int i = 0; i < int(src->topics.size()); i++) {
            auto &t = src->topics[i];
            auto &c = mapping.at("channels").at(i);
            table->insertRow(i);
            auto cell = [&](int col, QString text) {
                auto it = new QTableWidgetItem(text);
                it->setToolTip(text);
                it->setFlags(Qt::ItemIsSelectable | Qt::ItemIsEnabled);
                table->setItem(i, col, it);
                return it;
            };
            auto check = cell(0, "");
            bool enabled = t.reason.empty();
            if (enabled)
                check->setFlags(check->flags() | Qt::ItemIsUserCheckable);
            check->setCheckState(enabled && c.at("enabled") ? Qt::Checked : Qt::Unchecked);
            auto name = cell(1, t.orbvi ? QString("Cam%1  %2").arg(t.camera).arg(q(t.groupTopic))
                                         : q(t.name));
            name->setData(Qt::UserRole, i);
            name->setToolTip(q(t.name + "\n" + t.key + "\n" + t.sources.dump()));
            cell(2, q(t.original).section('/', -1))->setToolTip(q(t.original));
            cell(3, QString::number(t.rows.size()));
            auto id = cell(4, q(c.value("id", "")));
            if (enabled)
                id->setFlags(id->flags() | Qt::ItemIsEditable);
            auto time = new skin::Combo;
            if (src->sbin || t.encoding == "file") {
                time->addItem(src->sbin ? "selected" : "file");
                id->setFlags(id->flags() & ~Qt::ItemIsEditable);
            } else
                time->addItems({"header", "record"});
            if (t.kind == Kind::Livox && !src->sbin)
                time->addItem("timebase");
            time->setCurrentText(q(c.value("time_source", "header")));
            time->setEnabled(enabled);
            connect(time, &QComboBox::currentIndexChanged, this, [this] { clearBadge(); });
            table->setCellWidget(i, 5, time);
            cell(6, "");
        }
        table->setSortingEnabled(true);
        table->horizontalHeader()->setSortIndicatorShown(false);
        table->sortItems(1, Qt::AscendingOrder);
        filter();
        status();
    }
    void previewDirectory(QString file, const Json &rows) {
        if (!busy || *stop || shade->isVisible())
            return;
        auto d = surface("导入数据", 660, 460);
        d->setProperty("scanning", true);
        d->body->addWidget(skin::text(QFileInfo(file).fileName() + "   ·   ROS 1 Bag", "section"));
        d->body->addWidget(skin::muted("已读取文件目录。正在核对消息索引，完成后可选择通道。"));
        auto items = new QTableWidget(int(rows.size()), 3);
        items->setObjectName("details");
        items->setEditTriggers(QAbstractItemView::NoEditTriggers);
        items->verticalHeader()->hide();
        items->setShowGrid(false);
        items->setHorizontalHeaderLabels({"输入源", "类型", "目录消息数"});
        items->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
        items->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        items->setColumnWidth(1, 158);
        int n = 0;
        for (auto &r : rows) {
            items->setItem(n, 0, new QTableWidgetItem(q(r.at("topic"))));
            items->setItem(n, 1, new QTableWidgetItem(q(r.at("type")).section('/', -1)));
            items->setItem(n, 2, new QTableWidgetItem(QString::number(r.at("count").get<u64>())));
            ++n;
        }
        d->body->addWidget(items, 1);
        d->foot->addWidget(skin::text("目录计数尚未完成校验", "muted"));
        d->foot->addStretch();
        shade->notice("建立索引…", true);
#ifdef STUDIO_UI_TEST
        qInfo() << "DIRECTORY_MS" << loading.elapsed() << "connections" << rows.size();
#endif
    }
    void open(QString file, bool sample = false, Json initial = Json::object()) {
        if (file.isEmpty())
            return;
        Json options = Json::object();
        auto suffix = QFileInfo(file).suffix().toLower();
        if (suffix == "bin") {
            bool ok = false;
            auto kind = QInputDialog::getItem(this, "确认原始布局", "小端 BIN",
                                              {"IMU · 56 B", "XYZI · 16 B"}, 0, false, &ok);
            if (!ok)
                return;
            options["source_kind"] = kind.startsWith("IMU") ? "imu_bin" : "xyzi";
        } else if (suffix == "txt" || suffix == "csv") {
            try {
                options = panels::imuMapping(this, file, initial);
                if (options.is_null()) return;
            } catch (const std::exception &e) {
                error(QString::fromUtf8(e.what()));
                return;
            }
        }
        if (timer->isActive())
            togglePlay();
        auto token = stop;
        task(
            "扫描  ·  " + file,
            [=](Result &r) {
                auto directory = store;
                QByteArray bagId;
                r.source = std::make_shared<Source>(
                    pathOf(file), [token] { return token->load(); }, options,
                    [&](Source &s) {
                        bagId = workcache::fingerprint(s.path);
                        r.hit = directory.restoreBag(s, bagId);
                        if (!r.hit)
                            s.bagProgress = [this, file, progress = r.report](
                                                const Json &rows, u64 current, u64 total) {
                                if (!rows.empty())
                                    QMetaObject::invokeMethod(
                                        this, [this, file, rows] { previewDirectory(file, rows); },
                                        Qt::QueuedConnection);
                                progress("核对消息块", current, total);
                            };
                        return r.hit;
                    });
                auto &source = *r.source;
                source.bagProgress = {};
                r.identity = workcache::fingerprint(source.path, source.files, source.cancel);
                if (!bagId.isEmpty()) {
                    valid(bagId == r.identity, "扫描期间文件已改变，请重新打开");
                    if (!r.hit)
                        directory.saveBag(source, bagId);
                }
                r.info = suggestion(*r.source);
                auto &data = *r.source;
                u64 total = 0;
                std::error_code ec;
                auto measure = [&](const Path &path) {
                    auto n = fs::file_size(path, ec);
                    if (!ec)
                        total += n;
                };
                if (!data.files.empty())
                    for (auto &f : data.files)
                        measure(f);
                else
                    measure(data.path);
                ns first = INT64_MAX, last = INT64_MIN;
                for (auto &t : data.topics)
                    for (auto &v : t.rows) {
                        first = std::min(first, v.record);
                        last = std::max(last, v.record);
                    }
                if (total)
                    r.meta = QString("  ·  %1 MB").arg(total / 1e6, 0, 'f', 2);
                if (last > first)
                    r.meta += QString("  ·  %1 s").arg(double(u64(last) - first) / 1e9, 0, 'f', 3);
            },
            [=](Result r) {
                src = r.source;
                draftIdentity = r.identity;
#ifdef STUDIO_UI_TEST
                qInfo() << "SOURCE_MS" << loading.elapsed() << "cached" << r.hit;
#endif
                mapping = r.info;
                draftName =
                    (sample ? QString("随包示例   ") : QString()) + QFileInfo(file).fileName();
                auto format = src->sbin                           ? (src->sbin->chunkCount()
                                      ? QString("SlamBin 1.2 · %1 块").arg(src->sbin->chunkCount())
                                      : QString("SlamBin 1.1"))
                              : src->topics.empty()               ? QString("文件")
                              : src->topics[0].encoding == "ros1" ? QString("ROS 1 Bag")
                              : src->topics[0].encoding == "cdr"
                                  ? QString("ROS 2 SQLite")
                                  : QFileInfo(file).suffix().toUpper();
                draftMeta = format + r.meta;
                title->setText(draftName + "    " + draftMeta);
                title->setToolTip(file);
                title->setMaximumWidth(555);
                title->setMinimumWidth(80);
                search->clear();
                details->clear();
                image->hide();
                ordinal->setValue(0);
                populate();
                configure();
                if (src->sbin && finish->isEnabled()) {
                    browse();
                    return;
                }
                if (table->rowCount()) {
                    int first = 0;
                    for (int n = 0; n < table->rowCount(); ++n)
                        if (checked(n)) {
                            first = n;
                            break;
                        }
                    table->selectRow(first);
                    showRow();
                }
            });
    }
    void advance(int value) {
        if (busy || !src || table->currentRow() < 0)
            return;
        ordinal->setValue(value);
        showRow();
    }
    void togglePlay() {
        if (timer->isActive()) {
            timer->stop();
            play->setText("播放");
        } else {
            if (ordinal->value() == ordinal->maximum())
                advance(0);
            timer->start();
            play->setText("暂停");
        }
    }
    Json interval() const {
        if (start->text().isEmpty() && end->text().isEmpty())
            return nullptr;
        Json range = {{"mode", "relative_ns"},
                      {"start", start->text().isEmpty() ? "0" : start->text().toStdString()}};
        valid(integer(range.at("start")) >= 0, "起点不能为负");
        if (!end->text().isEmpty()) {
            range["end_exclusive"] = end->text().toStdString();
            valid(integer(range.at("end_exclusive")) > integer(range.at("start")),
                  "终点必须晚于起点");
        }
        return range;
    }
    QString historyFile() const {
#ifdef STUDIO_UI_TEST
        return testDir + "/task-history.json";
#else
        auto folder = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
        if (folder.isEmpty() || !QDir().mkpath(folder)) return {};
        return folder + "/task-history.json";
#endif
    }
    Json loadHistory() const {
        QFile file(historyFile());
        if (file.fileName().isEmpty() || !file.open(QIODevice::ReadOnly) || file.size()>32*1024*1024)
            return Json::array();
        auto list=Json::parse(file.readAll().toStdString(),nullptr,false);
        if (!list.is_array()) return Json::array();
        for (const auto &item:list)
            if (!item.is_object() || !item.contains("path") || !item.at("path").is_string() ||
                !item.contains("mode") || !item.at("mode").is_number_integer() ||
                !item.contains("date") || !item.at("date").is_string() ||
                !item.contains("report") || !item.at("report").is_object()) return Json::array();
        return list;
    }
    bool saveHistory(const Json &list) {
        auto path=historyFile();
        if (path.isEmpty()) return false;
        QSaveFile file(path);
        auto data=QByteArray::fromStdString(list.dump());
        return data.size()<=32*1024*1024 && file.open(QIODevice::WriteOnly) &&
               file.write(data)==data.size() && file.commit();
    }
    bool remember(int mode,const QString &path,const Json &report) {
        auto list=loadHistory();
        while (list.size()>=20) list.erase(list.begin());
        list.push_back({{"mode",mode},{"path",QFileInfo(path).absoluteFilePath().toStdString()},
                        {"date",QDateTime::currentDateTime().toString("yyyy-MM-dd hh:mm:ss").toStdString()},
                        {"job_id",QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString()},
                        {"report",report}});
        return saveHistory(list);
    }
    // Share only result counts and statuses. Keep local paths and raw errors local.
    Json shareResult(const Json &entry) {
        auto sanitize=[](const Json &value) {
            Json out=Json::object();
            for (auto k:{"index","written","bytes","elapsed_ms","failed","count","filtered","selected"})
                if(value.contains(k) && (value.at(k).is_number() ||
                   (value.at(k).is_string() && QRegularExpression("^[0-9]+$").match(q(value.at(k))).hasMatch())))
                    out[k]=value.at(k);
            if (value.contains("status"))
                for (auto tag:{"complete","failed","partial","verified","cancelled"})
                    if (value.at("status")==tag) out["status"]=tag;
            return out;
        };
        const auto &report=entry.at("report");
        Json out=sanitize(report);
        out["version"]=1;
        out["mode"]=entry.at("mode");
        if (report.contains("items"))
            for (auto &item:report.at("items")) {
                auto row=sanitize(item);
                if (item.contains("result")) row["result"]=sanitize(item.at("result"));
                out["items"].push_back(row);
            }
        return out;
    }
    void history(Json transient=nullptr) {
        auto list=loadHistory();
        if (!transient.is_null()) list.push_back(std::move(transient));
        if (list.empty()) {message->setText("暂无历史任务");return;}
        QDialog dlg(this);
        dlg.setWindowTitle("任务记录");
        auto box=new QVBoxLayout(&dlg);
        auto pick=new skin::Combo;
        for (auto it=list.rbegin();it!=list.rend();++it) {
            auto type=QStringList{"批量转换","断点续作","合并","导出"}.value(it->at("mode").get<int>());
            pick->addItem(q(it->at("date"))+"    "+type+"    "+QFileInfo(q(it->at("path"))).fileName());
        }
        box->addWidget(pick);
        auto log=new QPlainTextEdit;
        log->setReadOnly(true);
        box->addWidget(log,1);
        auto row=new QHBoxLayout;
        box->addLayout(row);
        auto chosen=[&]() -> const Json & {return list.at(list.size()-1-pick->currentIndex());};
        auto retry=button(row,"校验已完成项并重试",[&]{dlg.done(2);});
        auto refresh=[&]{
            const auto &entry=chosen();
            log->setPlainText(pretty(entry.at("report")));
            retry->setEnabled((entry.at("mode")==0 || entry.at("mode")==1) &&
                              QFileInfo(q(entry.at("path"))).isFile());
        };
        connect(pick,&QComboBox::currentIndexChanged,&dlg,refresh);
        refresh();
        button(row,"导出脱敏统计",[&]{panels::saveJson(&dlg,shareResult(chosen()));});
        button(row,"清空记录",[&]{
            if (saveHistory(Json::array())) dlg.reject();
            else QMessageBox::warning(&dlg,"清空失败","无法写入本地任务记录");
        });
        row->addStretch();
        button(row,"关闭",[&]{dlg.reject();});
        dlg.resize(810,495);
#ifdef STUDIO_UI_TEST
        if (qEnvironmentVariableIsSet("STUDIO_HISTORY_TEST"))
            QTimer::singleShot(80,&dlg,[&]{
                if (!retry->isEnabled() || shareResult(chosen()).dump().find("private")!=string::npos)
                    dlg.done(9);
                else dlg.reject();
            });
#endif
        auto action=dlg.exec();
        if (action==2) {
            auto path=q(chosen().at("path"));
            if(QMessageBox::question(this,"重试任务","将按当前清单校验已完成项并处理未完成项。\n"+path,
                                     QMessageBox::Yes|QMessageBox::No,QMessageBox::No)==QMessageBox::Yes)
                jobs(1,path);
        }
#ifdef STUDIO_UI_TEST
        if (qEnvironmentVariableIsSet("STUDIO_HISTORY_TEST")) QCoreApplication::exit(action==9?1:0);
#endif
    }
    void jobs(int mode, QString path = {}) {
        if (path.isEmpty()) path = QFileDialog::getOpenFileName(this,"选择任务清单",{},"JSON (*.json)");
        if (path.isEmpty()) return;
        auto token=stop;
        task(mode==2?"合并并校验…":"批量转换…",
             [=](Result &r) {
                 auto cancel=[token]{return token->load();};
                 try {
                     r.info=mode==2?mergeJob(pathOf(path),cancel):batchJob(pathOf(path),mode==1,cancel);
                     if (mode!=2)
                         r.info["status"]=r.info.value("failed",0)?"partial":"complete";
                 } catch(const std::exception &e) {
                     r.info={{"status",cancel()?"cancelled":"failed"},{"reason",e.what()}};
                 }
             },
             [=](Result r){
                 auto state=q(r.info.at("status"));
                 message->setText(state=="complete"?"任务完成":state=="partial"?"部分完成":
                                  state=="cancelled"?"任务已取消":"任务失败");
                 if (remember(mode,path,r.info)) history();
                 else {
                     message->setText("任务记录未写入磁盘，请另存统计");
                     history({{"date","当前"},{"path",path.toStdString()},{"mode",mode},{"report",r.info}});
                 }
             });
    }
    void native() {
        auto s = src;
        auto plan = current();
        auto range = interval();
        QDialog d(this);
        d.setWindowTitle("ROS 原生回写");
        auto f = new QFormLayout(&d);
        auto format = new skin::Combo;
        format->addItems({"ros1", "ros2"});
        f->addRow("已启用的 ROS 通道", format);
        auto accept = new QCheckBox("允许标准消息跨版本转换时删除或补入 Header.seq");
        f->addRow(accept);
        f->addRow(new QLabel("使用本机 Python 和 rosbags 0.11.3，完成后逐话题回读。"));
        panels::acceptButtons(d, f);
        if (!d.exec())
            return;
        auto fmt = format->currentText();
        auto file =
            QFileDialog::getSaveFileName(this, fmt == "ros1" ? "输出 BAG" : "新建 ROS 2 目录", "",
                                         fmt == "ros1" ? "Bag (*.bag)" : "*");
        if (file.isEmpty())
            return;
        auto allow = accept->isChecked();
        task(
            "回写 ROS 并验证…",
            [=](Result &r) { r.info = panels::processRos(*s, plan, fmt, file, range, allow); },
            [=](Result r) {
                details->setPlainText(pretty(r.info));
                message->setText("已回读校验   " + file);
            });
    }
    void point() {
        int row = table->currentRow();
        valid(row >= 0, "选择点云");
        auto s = src;
        auto i = idx(row);
        auto k = s->topics[i].kind;
        valid(k == Kind::Livox || k == Kind::PointCloud2, "请选择雷达通道");
        bool ok = false;
        int p =
            QInputDialog::getInt(this, "原始点属性", "点序号（从 0 开始）", 0, 0, INT_MAX, 1, &ok);
        if (!ok)
            return;
        auto n = ordinal->value();
        auto c = current().at("channels").at(i);
        task(
            "读取点字段…",
            [=](Result &r) {
                auto &t = s->topics[i];
                auto f = decode(*s, t, n, c);
                auto record = s->sbin                ? s->sbin->at(t.name, n).record_ns
                              : t.encoding == "file" ? std::optional<ns>{}
                                                     : std::optional<ns>(t.rows.at(n).record);
                r.info = inspectPoint(f, p, record);
            },
            [=](Result r) {
                details->setPlainText(pretty(r.info));
                message->setText("原始字段和逐点时间   ·   #" + QString::number(p));
            });
    }
    int zstdLevel = 3;
    Json policy() const {
        int k = preset->currentIndex();
        return profile(!k       ? "original"
                       : k == 1 ? "archive"
                       : k == 4 ? "compact"
                                : "balanced",
                       k > 1 ? k - 1 : 0, k >= 2, zstdLevel);
    }
    QCheckBox *imuAxisOption(const Source &s, const string &topic, const QString &id,
                             QCheckBox *include = nullptr) {
        const bool converted = hasFluAxes(s, topic);
        auto box = new QCheckBox(converted
            ? QString("  %1 已是前左上 (FLU)，无需再次转换").arg(id)
            : QString("  IMU 坐标系转换 · %1    前右下 (FRD) → 前左上 (FLU)").arg(id));
        box->setObjectName("imuFrdToFlu_" + id);
        box->setToolTip("仅用于前右下的源数据。加速度、角速度绕 X 轴旋转 180°，时间和单位不变。");
        box->setEnabled(!converted && (!include || include->isChecked()));
        if (include && !converted)
            connect(include, &QCheckBox::toggled, box, [box](bool checked) {
                if (!checked)
                    box->setChecked(false);
                box->setEnabled(checked);
            });
        return box;
    }
    void budget(bool exporting) {
        auto plan = current();
        auto s = src;
        for (const auto &c : plan.at("channels")) {
            if (!c.at("enabled") || s->find(c.at("topic"), c.at("type"),
                                            c.value("stream_key", "")).kind != Kind::Livox)
                continue;
            task("抽查 Livox 逐点时间基准…",
                 [=](Result &r) { r.info = previewLivox(*s, plan); },
                 [=](Result r) {
                     message->setText("Livox 时间基准抽查完成");
                     exportSheet(exporting, plan, r.info);
                 });
            return;
        }
        exportSheet(exporting, plan, Json::object());
    }
    void exportSheet(bool exporting, const Json &plan, const Json &previews) {
        auto m = plan;
        auto s = src;
        auto d = surface("导出数据集", 680, previews.empty() ? 726 : 835);
        d->setObjectName("exportDraft");
        auto form = d->body;
        auto header = new QHBoxLayout;
        form->addLayout(header);
        auto target = new skin::Combo;
        target->addItem("SlamBin 1.2 (.sbin)");
        target->addItem("单通道格式转换");
        connect(target, &QComboBox::activated, d, [this](int k) {
            if (k)
                single();
        });
        skin::field(header, "目标格式", target);
        auto choice = new skin::Combo;
        choice->setObjectName("exportPolicy");
        for (int i = 0; i < preset->count(); ++i)
            choice->addItem(preset->itemText(i));
        choice->setCurrentIndex(preset->currentIndex());
        if (s->sbin) {
            choice->clear();
            choice->addItem("保留已有编码");
            choice->setEnabled(false);
        }
        skin::field(header, "存储方案", choice);
        auto scheme = skin::block();
        form->addWidget(scheme);
        auto grid = new QGridLayout(scheme);
        grid->setContentsMargins(14, 14, 14, 14);
        grid->setVerticalSpacing(9);
        grid->addWidget(skin::text("图像 · 单帧独立", "muted"), 0, 0);
        grid->addWidget(skin::text("点云 · 逐帧", "muted"), 0, 1);
        grid->addWidget(skin::text("IMU · 小端", "muted"), 0, 2);
        auto imageMode = skin::text("", "section"), cloudMode = skin::text("", "section");
        grid->addWidget(imageMode, 1, 0);
        grid->addWidget(cloudMode, 1, 1);
        auto imuMode = skin::text("六轴 · 56 B", "section");
        grid->addWidget(imuMode, 1, 2);
        auto controls = new QHBoxLayout;
        controls->setSpacing(9);
        grid->addLayout(controls, 2, 0, 1, 3);
        auto level = new skin::Combo;
        level->addItems({"1", "3", "6", "9"});
        level->setCurrentText(QString::number(zstdLevel));
        controls->addWidget(skin::text("Zstd 等级"));
        controls->addWidget(level);
        auto update = [=](int k) {
            imageMode->setText(QStringList{"原样保留", "JXL 可逆 / 像素无损", "JXL 有损 D1",
                                           "JXL 有损 D2", "JXL 有损 D3"}
                                   .value(k));
            cloudMode->setText(k ? "Byte Shuffle + Zstd" : "原样保留");
            level->setEnabled(k != 0);
        };
        connect(choice, &QComboBox::currentIndexChanged, d, update);
        update(choice->currentIndex());
        auto samples = new QSpinBox;
        samples->setRange(1, 4096);
        samples->setValue(8);
        controls->addWidget(skin::text("抽样帧数", "muted"));
        controls->addWidget(samples);
        controls->addStretch();
        auto compareButton = button(controls, "压缩对比", [this] { trial(); });
        compareButton->setObjectName("small");
        form->addWidget(skin::text("导出通道", "section"));
        auto channels = skin::block();
        auto cells = new QGridLayout(channels);
        cells->setContentsMargins(16, 12, 16, 12);
        cells->setVerticalSpacing(12);
        form->addWidget(channels);
        QVector<QCheckBox *> list;
        QMap<QString, QCheckBox *> rotations;
        QMap<QString, skin::Combo *> bases;
        QMap<QString, QCheckBox *> includes;
        for (auto &c : m.at("channels"))
            if (c.at("enabled")) {
                auto check = new QCheckBox("  " + q(c.at("id")));
                check->setToolTip(q(c.at("topic")));
                auto id = q(c.at("id"));
                check->setChecked(!excludedExports.contains(id));
                connect(check, &QCheckBox::toggled, d, [this, id](bool include) {
                    if (include) excludedExports.remove(id);
                    else excludedExports.insert(id);
                });
                auto type = q(c.at("kind"));
                check->setIcon(skin::symbol(type == "imu"     ? "pulse"
                                            : type == "image" ? "camera"
                                                              : "box",
                                            QColor(type == "imu"     ? "#ffb65c"
                                                   : type == "image" ? "#61a4ff"
                                                                     : "#44e5bc")));
                cells->addWidget(check, list.size() / 2, list.size() % 2);
                if (type == "imu")
                    rotations.insert(id, imuAxisOption(*s, c.at("topic").get<string>(), id, check));
                if (previews.contains(id.toStdString()))
                    includes.insert(id, check);
                list << check;
            }
        if (!rotations.isEmpty()) {
            int row = cells->rowCount();
            for (auto box : rotations) {
                cells->addWidget(box, row++, 0, 1, 2);
                connect(box, &QCheckBox::toggled, d, [=] {
                    bool active = std::any_of(rotations.cbegin(), rotations.cend(),
                                              [](auto b) { return b->isChecked(); });
                    imuMode->setText(active ? "转为 FLU · 56 B" : "六轴 · 56 B");
                });
            }
            cells->addWidget(skin::muted("勾选后，加速度和角速度的 X 不变，Y、Z 取反。仅影响本次导出。"),
                             row, 0, 1, 2);
        }
        for (auto it = includes.cbegin(); it != includes.cend(); ++it) {
            auto id = it.key();
            auto preview = previews.at(id.toStdString());
            auto box = new skin::Combo;
            bases.insert(id, box);
            box->setObjectName("livoxBasis_" + id);
            box->addItems({livoxLabel(LivoxBasis::Original), livoxLabel(LivoxBasis::Header)});
            box->setCurrentIndex(preview.at("check").at("basis") == "header" ? 1 : 0);
            box->setToolTip("逐点时间 = 所选基准 + offset_time。帧时间不变，原始 timebase 可还原。");
            auto row = cells->rowCount();
            cells->addWidget(skin::text("Livox 逐点时间基准 · " + id, "field"), row, 0);
            cells->addWidget(box, row, 1);
            auto hint = skin::muted("");
            hint->setTextFormat(Qt::PlainText);
            hint->setToolTip("抽查全通道首、中、末帧，偏差超过 1 s 时提醒。导出报告按所选区间逐帧统计。");
            cells->addWidget(hint, row + 1, 0, 1, 2);
            auto refresh = [=](int k) {
                bool warn;
                hint->setText(livoxHint(preview, k ? LivoxBasis::Header : LivoxBasis::Original, warn));
                hint->setStyleSheet(warn ? "color:#ffb65c;" : "");
            };
            connect(box, &QComboBox::currentIndexChanged, d, refresh);
            refresh(box->currentIndex());
            box->setEnabled(it.value()->isChecked());
            hint->setVisible(it.value()->isChecked());
            connect(it.value(), &QCheckBox::toggled, box, &QWidget::setEnabled);
            connect(it.value(), &QCheckBox::toggled, hint, &QWidget::setVisible);
        }
        auto title = new QHBoxLayout;
        form->addLayout(title);
        title->addWidget(skin::text("时间区间", "section"), 1);
        auto inputs = new QHBoxLayout;
        form->addLayout(inputs);
        auto seconds = [](QString ns) {
            if (ns.isEmpty())
                return QString();
            auto value = ns.toULongLong();
            auto str =
                QString("%1.%2").arg(value / 1000000000).arg(value % 1000000000, 9, 10, QChar('0'));
            while (str.endsWith('0') && str.size() - str.indexOf('.') > 4)
                str.chop(1);
            return str;
        };
        auto first = new QLineEdit(seconds(start->text())),
             last = new QLineEdit(seconds(end->text()));
        first->setPlaceholderText("0.000");
        last->setPlaceholderText("至末尾（含末帧）");
        skin::field(inputs, "起点（秒）", first);
        skin::field(inputs, "终点（秒）", last);
        button(title, "全部时长", [=] {
            first->clear();
            last->clear();
        })->setObjectName("small");
        form->addWidget(
            skin::muted("按原始采集时间计算，区间包含起点，不含指定终点。仅导出勾选通道。"));
        auto bounds = [=]() -> Json {
            auto nanos = [](QString raw) {
                auto v = raw.trimmed();
                if (v.isEmpty())
                    return QString();
                valid(QRegularExpression("^[0-9]{1,10}([.][0-9]{1,9})?$").match(v).hasMatch(),
                      "请输入非负秒数，最多九位小数");
                return QString::number(
                    (v.section('.', 0, 0) + v.section('.', 1, 1).leftJustified(9, '0'))
                        .toULongLong());
            };
            auto a = nanos(first->text()), b = nanos(last->text());
            valid(b.isEmpty() || b.toULongLong() > a.toULongLong(), "终点必须晚于起点");
            Json range = nullptr;
            if (!a.isEmpty() || !b.isEmpty()) {
                range = {{"mode", "relative_ns"}, {"start", a.isEmpty() ? "0" : a.toStdString()}};
                if (!b.isEmpty())
                    range["end_exclusive"] = b.toStdString();
            }
            return range;
        };
        draftInterval = bounds;
        auto submit = [=](bool exporting) {
            auto range = bounds();
            auto m = plan;
            preset->setCurrentIndex(choice->currentIndex());
            zstdLevel = level->currentText().toInt();
            auto cfg = policy();
            int j = 0;
            Json ids = Json::array();
            for (auto &c : m["channels"])
                if (c.at("enabled")) {
                    c["enabled"] = list[j++]->isChecked();
                    if (c.at("enabled"))
                        ids.push_back(c.at("id"));
                }
            valid(!ids.empty(), "请选择导出通道");
            std::set<string> frdToFlu;
            for (auto it = rotations.cbegin(); it != rotations.cend(); ++it)
                if (it.value()->isEnabled() && it.value()->isChecked())
                    frdToFlu.insert(it.key().toStdString());
            LivoxBases livox;
            QString timeSummary;
            for (auto it = bases.cbegin(); it != bases.cend(); ++it) {
                if (!it.value()->isEnabled())
                    continue;
                auto id = it.key().toStdString();
                auto basis = it.value()->currentIndex() ? LivoxBasis::Header : LivoxBasis::Original;
                livox[id] = basis;
                bool warning;
                auto hint = livoxHint(previews.at(id), basis, warning);
                timeSummary += "\n" + it.key() + "  逐点时间 = " + livoxLabel(basis) + " + offset_time";
                if (warning)
                    timeSummary += "\n注意 · " + hint;
            }
            int n = samples->value();
            auto index = s == committed ? analysisIndex : nullptr;
            auto sourceId = s == committed ? identity : QByteArray();
            auto directory = store;
            QElapsedTimer elapsed;
            elapsed.start();
            task(
                "核对范围并估算容量…",
                [=](Result &r) {
                    auto selection = panels::relative(*s, plan, range, index.get());
                    auto unchanged = [&] {
                        if (!sourceId.isEmpty())
                            valid(workcache::fingerprint(s->path, s->files, s->cancel) == sourceId,
                                  "数据源已改变，请重新导入后估算");
                    };
                    unchanged();
                    Json request = {{"mapping", m}, {"range", selection}, {"compression", cfg},
                                    {"samples", n}, {"options", s->options}};
                    auto key = "estimate/sbin12-v1/" + sourceId + "/" +
                               workcache::digest(QByteArray::fromStdString(request.dump()));
                    if (!sourceId.isEmpty()) {
                        auto data = directory.read(key);
                        if (!data.isEmpty()) {
                            auto saved = Json::parse(data.constData(), data.constData() + data.size(),
                                                     nullptr, false);
                            if (saved.is_object() && saved.contains("total_bytes") &&
                                saved.contains("channels") && saved.contains("selection") &&
                                saved.at("selection") == selection) {
                                r.info = std::move(saved);
                                r.hit = true;
                                return;
                            }
                        }
                    }
                    r.info = estimate(*s, m, cfg, selection, n, index.get(), r.report);
                    r.info["selection"] = selection;
                    checkpoint(s->cancel);
                    unchanged();
                    if (!sourceId.isEmpty())
                        directory.write(key, QByteArray::fromStdString(r.info.dump()));
                },
                [=](Result r) {
                    auto &j = r.info;
                    details->setPlainText(pretty(j));
                    auto bytes = std::stoull(j.at("total_bytes").get<string>());
                    QString summary =
                        QString("SlamBin 1.2 · 负载与索引约 %1 MB    %2 GB/h")
                            .arg(bytes / 1e6, 0, 'f', 3)
                            .arg(j["gb_per_hour"].is_number()
                                     ? QString::number(j["gb_per_hour"].get<double>(), 'f', 3)
                                     : "—");
                    for (auto &c : j.at("channels"))
                        summary += QString("\n%1    %2 条    %3 B    %4")
                                       .arg(q(c.at("id")))
                                       .arg(c.at("records").get<u64>())
                                       .arg(q(c.at("payload_bytes")))
                                       .arg(q(c.at("fallback")));
                    for (const auto &id : frdToFlu)
                        summary += "\n" + q(id) + "  前右下 → 前左上（加速度、角速度 Y/Z 取反）";
                    summary += timeSummary;
                    summary += "\n含时间块表，不含元数据、文件头尾、目录和对齐。";
                    if (!s->sbin)
                        summary += "封存时另需负载暂存空间。";
                    else if (!frdToFlu.empty())
                        summary += "另需转换后的 IMU 暂存空间。";
                    message->setText(r.hit ? "容量估算已复用" : "容量估算已完成");
#ifdef STUDIO_UI_TEST
                    if (viewOnly && qEnvironmentVariableIsSet("STUDIO_LIVOX_TIME")) {
                        QFile result(testDir + "/preview.json");
                        require(result.open(QIODevice::WriteOnly), "Livox preview");
                        result.write(QByteArray::fromStdString(previews.dump()));
                        qInfo().noquote() << timeSummary;
                        closeSurface();
                        write(testDir + "/livox.sbin", ids, j.at("selection"), frdToFlu, livox);
                        return;
                    }
                    if (viewOnly && qEnvironmentVariableIsSet("STUDIO_IMU_AXES")) {
                        closeSurface();
                        write(testDir + "/axes.sbin", ids, j.at("selection"), frdToFlu);
                        return;
                    }
                    if (viewOnly && qEnvironmentVariableIsSet("STUDIO_ESTIMATE_TEST")) {
                        qInfo() << "ESTIMATE_MS" << elapsed.elapsed() << "cached" << r.hit
                                << "export" << exporting;
                        if (!exporting) {
                            QFile result(testDir + "/estimate.json");
                            require(result.open(QIODevice::WriteOnly), "estimate report");
                            result.write(QByteArray::fromStdString(j.dump()));
                            auto save = shade->current()->findChild<QPushButton *>("export");
                            require(save, "export button");
                            QTimer::singleShot(10, save, &QPushButton::click);
                        } else {
                            require(r.hit, "export recalculated estimate");
                            QCoreApplication::exit(0);
                        }
                        return;
                    }
                    if (qEnvironmentVariableIsSet("STUDIO_TEST_DRAFT")) {
                        require(ids.size() == 2 && j.at("index_bytes") == "11984" && zstdLevel == 9,
                                "lost export selection or zstd");
                        closeSurface();
                        write(testDir + "/draft.sbin", ids, j.at("selection"));
                        return;
                    }
                    require(j.at("index_bytes") == "14224" && j.at("channels").size() == 5,
                            "export set or interval changed");
                    closeSurface();
                    write(testDir + "/archive.sbin", ids, j.at("selection"));
                    return;
#endif
                    if (!exporting) {
                        QMessageBox::information(this, "容量估算", summary);
                        return;
                    }
                    if (QMessageBox::question(this, "导出 SlamBin",
                                              summary + "\n继续选择目标文件？") != QMessageBox::Yes)
                        return;
                    auto file =
                        QFileDialog::getSaveFileName(this, "导出 SlamBin", "", "SlamBin (*.sbin)");
                    if (file.isEmpty())
                        return;
                    auto disk = QStorageInfo(QFileInfo(file).absolutePath());
                    if (disk.isReady() && disk.bytesAvailable() >= 0)
                        valid(u64(disk.bytesAvailable()) >= bytes, "可用空间小于估算容量");
                    closeSurface();
                    write(file, ids, j.at("selection"), frdToFlu, livox);
                });
        };
        button(controls, "容量估算", [=] { submit(false); })->setObjectName("small");
        d->foot->addStretch();
        button(d->foot, "取消", [this] { closeSurface(); });
        auto save =
            button(d->foot, exporting ? "导出数据" : "容量估算", [=] { submit(exporting); });
        save->setObjectName("export");
#ifdef STUDIO_UI_TEST
        QTimer::singleShot(70, d, [=] {
            if (viewOnly && qEnvironmentVariableIsSet("STUDIO_LIVOX_TIME")) {
                auto how = qEnvironmentVariable("STUDIO_LIVOX_TIME");
                auto id = qEnvironmentVariable("STUDIO_LIVOX_ID", "lidar1");
                auto box = bases.value(id);
                require(box && box->count() == 2 && box->isEnabled(), "Livox selector missing");
                includes[id]->click();
                require(!box->isEnabled(), "deselected Livox selector active");
                includes[id]->click();
                if (how == "header" || how == "timebase")
                    box->setCurrentIndex(how == "header" ? 1 : 0);
                if (how == "skip")
                    includes[id]->click();
                if (!s->sbin)
                    choice->setCurrentIndex(qEnvironmentVariableIntValue("STUDIO_LIVOX_COMPRESS"));
                first->setText(qEnvironmentVariable("STUDIO_LIVOX_START"));
                last->setText(qEnvironmentVariable("STUDIO_LIVOX_END"));
                d->grab().save(testDir + "/livox.png");
                save->click();
                return;
            }
            if (viewOnly && qEnvironmentVariableIsSet("STUDIO_IMU_AXES")) {
                auto how = qEnvironmentVariable("STUDIO_IMU_AXES");
                auto box = rotations.value("imu0");
                require(box && !box->isChecked(), "expected default-off IMU rotation");
                if (how == "locked") {
                    require(!box->isEnabled(), "repeated IMU rotation permitted");
                } else if (how == "rotate") {
                    for (auto item : list) {
                        if (item->text().trimmed() == "imu0") {
                            box->click();
                            require(box->isChecked(), "cannot enable IMU rotation");
                            item->click();
                            require(!box->isEnabled() && !box->isChecked(), "disabled IMU rotation");
                            item->click();
                        } else if (qEnvironmentVariableIsSet("STUDIO_IMU_ONLY"))
                            item->setChecked(false);
                    }
                    box->click();
                    require(box->isChecked(), "IMU rotation not selected");
                }
                d->grab().save(testDir + "/imu-axes.png");
                save->click();
                return;
            }
            if (viewOnly && qEnvironmentVariableIsSet("STUDIO_ESTIMATE_TEST")) {
                samples->setValue(qEnvironmentVariableIntValue("STUDIO_ESTIMATE_TEST"));
                if (!s->sbin)
                    choice->setCurrentIndex(qEnvironmentVariableIsSet("STUDIO_ESTIMATE_RAW") ? 0 : 1);
                if (qEnvironmentVariableIsSet("STUDIO_ESTIMATE_SUBSET"))
                    list.last()->setChecked(false);
                last->setText(qEnvironmentVariable("STUDIO_ESTIMATE_END"));
                submit(false);
                return;
            }
            if (qEnvironmentVariableIsSet("STUDIO_TEST_DRAFT")) {
                for (auto box : list)
                    box->setChecked(box->text().trimmed() == "imu0" || box->text().trimmed() == "cam0");
                first->setText("0.500000000");
                last->setText("1.000000000");
                choice->setCurrentIndex(3);
                level->setCurrentText("9");
                samples->setValue(6);
                checkDraft = [=] {
                    if (shade->current() != d || choice->currentIndex() != (draftStep == 1 ? 3 : 1) ||
                        first->text() != "0.500000000" || last->text() != "1.000000000" ||
                        level->currentText() != "9" || samples->value() != 6 ||
                        std::count_if(list.begin(), list.end(), [](auto box){return box->isChecked();}) != 2) {
                        error("changed export draft");
                        return;
                    }
                    (draftStep == 1 ? compareButton : save)->click();
                };
                compareButton->click();
                return;
            }
            grab().save(testDir + "/budget.png");
            save->click();
        });
#endif
    }
    QWidget *newPage(int which) {
        auto old = pageBody;
        pageBody = new QWidget;

        deck->addWidget(pageBody);
        showPage(which, pageBody);
        if (old) {
            deck->removeWidget(old);
            old->deleteLater();
        }
        return pageBody;
    }
    void single() {
        auto n = table->currentRow();
        valid(n >= 0 && checked(n), "请选择启用的通道");
        auto s = src;
        auto plan = current();
        int i = idx(n);
        auto &t = s->topics[i];
        auto kind = t.kind;
        auto index = ordinal->value();
        bool unitsSupported = s->options.contains("units");
        auto page = surface("格式转换", 660, 556);
        auto center = page->body;
        auto quick = new QHBoxLayout;
        center->addLayout(quick);
        button(quick, "SlamBin 导出方案", [this] { budget(true); })->setObjectName("small");
        button(quick, "JPEG XL 压缩对比", [this] { trial(); })->setObjectName("small");
        quick->addStretch();
        auto list = new skin::Combo;
        for (int j = 0; j < table->rowCount(); ++j)
            if (checked(j)) {
                list->addItem(dataset + " · " + table->item(j, 4)->text(), j);
                if (j == n)
                    list->setCurrentIndex(list->count() - 1);
            }
        connect(list, &QComboBox::activated, page, [=](int j) {
            int row = list->itemData(j).toInt();
            if (row != table->currentRow()) {
                pick(idx(row), 0);
                single();
            }
        });
        skin::field(center, "输入数据", list);
        auto summary = skin::block();
        auto values = new QGridLayout(summary);
        values->setContentsMargins(14, 19, 14, 19);
        values->setVerticalSpacing(12);
        values->addWidget(skin::text("输入来源", "field"), 0, 0);
        auto topic = skin::text(q(t.name), "time");
        topic->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        topic->setAlignment(Qt::AlignRight);
        topic->setToolTip(topic->text());
        values->addWidget(topic, 0, 1);
        values->addWidget(skin::text("数据规模", "field"), 1, 0);
        values->addWidget(
            skin::text(QLocale(QLocale::English).toString(qulonglong(t.rows.size())) + " 条",
                       "time"),
            1, 1, Qt::AlignRight);
        center->addWidget(summary);
        auto fmt = new skin::Combo;
        skin::field(center, "输出格式", fmt);
        auto links = new QHBoxLayout;
        auto more = button(links, "范围与顺序", [] {});
        more->setObjectName("flat");
        more->setCheckable(true);
        auto options = new QWidget;
        auto form = new QFormLayout;
        form->setVerticalSpacing(12);
        options->setLayout(form);
        center->addWidget(options);
        form->setContentsMargins(0, 0, 0, 0);
        if (t.kind == Kind::Imu)
            fmt->addItems({"imu-bin", "csv", "txt"});
        else if (t.kind == Kind::Image)
            fmt->addItems({"original", "png", "jpeg", "压缩对比"});
        else
            fmt->addItems({"original", "pcd", "xyzi"});

        auto order = new skin::Combo;
        order->addItems({"保留源序", "按时间稳定排序"});
        form->addRow("顺序", order);
        auto scope = new skin::Combo;
        scope->addItems({"按主窗口选区", "全段", QString("当前帧 #%1").arg(index)});
        form->addRow("范围", scope);
        auto quality = new QSpinBox;
        quality->setRange(1, 100);
        quality->setValue(95);
        form->addRow("JPEG 质量", quality);
        auto intensity = new skin::Combo;
        intensity->addItems({"intensity", "reflectivity"});
        form->addRow("XYZI 强度来源", intensity);
        auto source = new QCheckBox("输出源 IMU 数值单位");
        form->addRow(source);
        QCheckBox *imuAxes = nullptr;
        if (kind == Kind::Imu) {
            imuAxes = imuAxisOption(*s, t.name, q(plan.at("channels").at(i).at("id")));
            form->addRow(imuAxes);
        }
        auto lossy = new QCheckBox("接受 JPEG 有损重编码或 XYZI 字段及精度损失");
        form->addRow(lossy);
        auto note = new QLabel;
        note->setWordWrap(true);
        note->setObjectName("field");
        center->addWidget(note);
        connect(more, &QPushButton::toggled, page, [=](bool on) {
            for (QWidget *w : {order, scope}) {
                w->setVisible(on);
                form->labelForField(w)->setVisible(on);
            }
        });
        for (QWidget *w : {order, scope}) {
            w->hide();
            form->labelForField(w)->hide();
        }
        auto changed = [=] {
            auto v = fmt->currentText();
            auto visibleRow = [form](QWidget *widget, bool show) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 4, 0)
                form->setRowVisible(widget, show);
#else
                widget->setVisible(show);
                if (auto label = form->labelForField(widget))
                    label->setVisible(show);
#endif
            };
            visibleRow(quality, v == "jpeg");
            visibleRow(intensity, v == "xyzi");
            visibleRow(source, unitsSupported && (v == "csv" || v == "txt"));
            visibleRow(lossy, v == "jpeg" || v == "xyzi");
            source->setChecked(false);
            lossy->setChecked(false);
            note->setText(v == "xyzi"
                              ? "只保留浮点 XYZ "
                                "和指定强度。时间、线号、标签和其它扩展字段将丢失，具体清单写入 "
                                "manifest.jsonl。"
                          : v == "pcd"      ? "保留字段类型和组织结构，移除行与点间填充。"
                          : v == "original" ? "保留输入帧负载和布局清单。"
                                            : "不覆盖现有文件或序列目录。");
        };
        QObject::connect(fmt, &QComboBox::currentTextChanged, page, changed);
        changed();

        button(links, "打开本地文件", [this] { importChooser(); })->setObjectName("flat");
        auto jobs = button(links, "多通道任务配置", [] {});
        jobs->setMenu(jobsMenu);
        jobs->setObjectName("flat");
        links->addStretch();
        center->addLayout(links);
        page->foot->addStretch();
        button(page->foot, "取消", [this] { closeSurface(); });
        button(page->foot, "转换并保存", [=] {
            ExportOptions o;
            o.range = interval();
            o.cfg = plan.at("channels").at(i);
            QString format;
            format = fmt->currentText();
            o.order = order->currentIndex() ? "time" : "source";
            o.quality = quality->value();
            o.intensity = intensity->currentText().toStdString();
            o.allowLossy = lossy->isChecked();
            o.originalUnits = source->isEnabled() && source->isChecked();
            o.imuFrdToFlu = imuAxes && imuAxes->isEnabled() && imuAxes->isChecked();
            if (format == "jpeg" || format == "xyzi")
                valid(o.allowLossy, "请选择无损格式或明确确认损失");
            if (scope->currentIndex())
                o.range = nullptr;
            if (scope->currentIndex() == 2)
                o.row = index;

            if (format == "压缩对比") {
                trial();
                return;
            }
            auto fmt = format;
            auto options = o;
            QString dest;
#ifdef STUDIO_UI_TEST
            if (viewOnly && qEnvironmentVariableIsSet("STUDIO_IMU_SINGLE"))
                dest = testDir + "/single.bin";
            else
#endif
                dest = QFileDialog::getSaveFileName(this, kind == Kind::Imu ? "输出文件" : "新建序列目录");
            if (dest.isEmpty())
                return;
            task(
                "提取单流…",
                [=](Result &r) mutable {
                    options.range = panels::relative(*s, plan, options.range, analysisIndex.get());
                    r.info =
                        extractStream(*s, s->topics[i], pathOf(dest), fmt.toStdString(), options);
                },
                [=](Result r) {
                    details->setPlainText(pretty(r.info));
                    closeSurface();
                    message->setText(options.imuFrdToFlu ? "单流提取完成 · IMU 已转为前左上 (FLU)"
                                                         : "单流提取完成");
#ifdef STUDIO_UI_TEST
                    if (viewOnly && qEnvironmentVariableIsSet("STUDIO_IMU_SINGLE"))
                        QCoreApplication::exit(0);
#endif
                });
        })->setObjectName("export");
#ifdef STUDIO_UI_TEST
        if (viewOnly && qEnvironmentVariableIsSet("STUDIO_IMU_SINGLE"))
            QTimer::singleShot(70, page, [=] {
                require(imuAxes && !imuAxes->isChecked(), "IMU single default");
                imuAxes->click();
                require(imuAxes->isChecked(), "IMU single unavailable");
                page->findChild<QPushButton *>("export")->click();
            });
#endif
    }
    void showRow(bool inspectOnly = false) {
        int row = table->currentRow();
        if (row < 0)
            return;
        auto s = src;
        int i = idx(row);
        auto n = s->topics[i].rows.size();
        ordinal->setMaximum(int(std::min<u64>(n ? n - 1 : 0, INT_MAX)));
        auto index = ordinal->value();
        track->setMaximum(ordinal->maximum());
        track->setValue(index);
        image->hide();
        if (!n) {
            details->setPlainText(q(s->topics[i].reason));
            return;
        }
        task(
            "读取原始记录…",
            [=](Result &r) {
                auto &t = s->topics[i];
                r.info = preview(*s, t, index);
                r.info["row"] = to_string(index);
                auto bounds =
                    std::minmax_element(t.rows.begin(), t.rows.end(),
                                        [](auto &a, auto &b) { return a.record < b.record; });
                r.info["first_record_ns"] = to_string(bounds.first->record);
                r.info["last_record_ns"] = to_string(bounds.second->record);
                r.info["fingerprint"] = t.fingerprint;
                if (t.kind == Kind::Imu && t.reason.empty())
                    for (int n = std::max(0, index - 3); n <= index + 3 && u64(n) < t.rows.size();
                         ++n)
                        r.info["adjacent"].push_back(preview(*s, t, n));
                if (bounds.second->record > bounds.first->record)
                    r.info["mean_hz"] = double(t.rows.size() - 1) * 1e9 /
                                        double(u64(bounds.second->record) - bounds.first->record);
                if (t.kind == Kind::Image && t.reason.empty()) {
                    auto f = decode(*s, t, index, Json::object());
                    r.image = thumbnail(f);
                } else if (t.reason.empty())
                    r.image = plot(*s, t, index);
            },
            [=](Result r) {
                if (inspectOnly) {
                    QDialog dialog(this);
                    dialog.setWindowTitle("源记录   ·   " + q(s->topics[i].name) + "    #" +
                                          QString::number(index));
                    auto layout = new QVBoxLayout(&dialog);
                    if (!r.image.isNull()) {
                        auto preview = new QLabel;
                        preview->setPixmap(QPixmap::fromImage(r.image).scaled(
                            600, 210, Qt::KeepAspectRatio, Qt::SmoothTransformation));
                        preview->setAlignment(Qt::AlignCenter);
                        layout->addWidget(preview);
                    }
                    auto records = skin::text(QString("第 %1 条    ·    %2    ·    记录时间 %3 ns")
                                                  .arg(index)
                                                  .arg(q(s->topics[i].original))
                                                  .arg(r.info.at("record_ns").is_null()
                                                           ? QString("—")
                                                           : q(r.info.at("record_ns"))),
                                              "field");
                    records->setTextInteractionFlags(Qt::TextSelectableByMouse);
                    layout->addWidget(records);
                    auto raw = new QPlainTextEdit(pretty(r.info));
                    raw->setReadOnly(true);
                    layout->addWidget(raw, 1);
                    dialog.resize(650, std::min(640, height() - 60));
                    message->setText(dialog.windowTitle());
                    dialog.exec();
                    return;
                }
                details->setPlainText(pretty(r.info));
                syncTopic();
                if (r.info.contains("mean_hz"))
                    summaryRow->setText(
                        summaryRow->text() +
                        QString("    %1 Hz").arg(r.info["mean_hz"].get<double>(), 0, 'f', 2));
                if (!r.image.isNull()) {
                    image->setPixmap(QPixmap::fromImage(r.image).scaled(
                        460, 150, Qt::KeepAspectRatio, Qt::SmoothTransformation));
                    image->setVisible(visible->isChecked() && !visible->parentWidget()->isHidden());
                }
                message->setText(
                    "预览  ·  " + q(s->topics[i].name) + "    #" + QString::number(index) +
                    "    记录时间 " +
                    (r.info.at("record_ns").is_null() ? QString("—") : q(r.info.at("record_ns"))) +
                    " ns");
#ifdef STUDIO_UI_TEST
                if (viewOnly) {
                    grab().save(testDir + "/import.png");
                    browse();
                } else
                    test();
#endif
            });
    }
    void fields() {
        auto row = table->currentRow();
        if (row < 0)
            return;
        auto i = idx(row);
        auto s = src;
        auto m = current();
        auto c = m["channels"][i];
        const auto &topic = s->topics[i];
        if (topic.kind == Kind::Imu && topic.encoding == "file" && s->options.contains("columns")) {
            open(q(s->path.u8string()), false, s->options);
            return;
        }
        if (topic.kind != Kind::PointCloud2 || !topic.reason.empty()) {
            if (!topic.reason.empty() || !topic.rows.size()) { showRow(true); return; }
            task("核对首、中、末帧…", [=](Result &r) {
                auto &t = s->topics[i];
                for (auto n : {size_t(0), t.rows.size()/2, t.rows.size()-1})
                    r.info.push_back(preview(*s,t,n));
            }, [=](Result r) mutable {
                auto &t = s->topics[i];
                QDialog dlg(this);
                dlg.setWindowTitle("字段映射   ·   " + q(t.name));
                auto form = new QFormLayout(&dlg);
                form->addRow("消息类型", new QLabel(q(t.original)));
                auto clock = new skin::Combo;
                auto source = static_cast<QComboBox *>(table->cellWidget(row,5));
                for (int j=0; j<source->count(); ++j) clock->addItem(source->itemText(j));
                clock->setCurrentIndex(source->currentIndex());
                form->addRow("时间来源", clock);
                auto samples = new QTableWidget(0,4);
                samples->setHorizontalHeaderLabels({"原字段","首条","中间","末条"});
                samples->verticalHeader()->hide();
                samples->setEditTriggers(QAbstractItemView::NoEditTriggers);
                samples->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
                Json rules=Json::object();
                const auto &layout=r.info[0].at("layout");
                for (auto field : {"ordinal","header_ns","record_ns","timebase","ax","ay","az","gx","gy","gz",
                                    "accel_unit","gyro_unit","codec","format","encoding","width","height","step",
                                    "big_endian","camera_id","stride_y","stride_uv","point_num","point_time","frame_id","bytes"}) {
                    bool nested=layout.contains(field);
                    if (!nested && !r.info[0].contains(field)) continue;
                    int n=samples->rowCount();
                    samples->insertRow(n);
                    samples->setItem(n,0,new QTableWidgetItem(QString::fromLatin1(field)));
                    for (int j=0; j<3; ++j) {
                        auto &v=nested?r.info[j].at("layout"):r.info[j];
                        QString text=!v.contains(field)||v.at(field).is_null() ? "—" :
                                     v.at(field).is_string() ? q(v.at(field)) : pretty(v.at(field));
                        auto item=new QTableWidgetItem(text);
                        item->setToolTip(text);
                        samples->setItem(n,j+1,item);
                    }
                }
                form->addRow(samples);
                auto lockLayout = new QCheckBox("按首帧核验编码、尺寸、字节序与行步长，变化时停止转换");
                bool camera = t.kind==Kind::Image && (t.encoding=="cdr"||t.encoding=="ros1");
                lockLayout->setChecked(c.contains("image_layout"));
                form->addRow(lockLayout);
                lockLayout->setVisible(camera);
                form->addRow(skin::muted("原始数据字段由消息定义决定。调整时间来源不会改写原始值。"));
                panels::acceptButtons(dlg,form);
                dlg.resize(790,500);
                if (!dlg.exec()) return;
                if (camera && lockLayout->isChecked()) {
                    for (auto key : {"codec","encoding","width","height","step","stride_y","stride_uv","big_endian"})
                        if (layout.contains(key)) {
                            for (auto &v:r.info)
                                valid(v.at("layout").contains(key) && v.at("layout").at(key)==layout.at(key),
                                      "首、中、末帧布局不一致");
                            rules[key]=layout.at(key);
                        }
                    c["image_layout"]=rules;
                } else c.erase("image_layout");
                c["time_source"]=clock->currentText().toStdString();
                mapping["channels"][i]=c;
                source->setCurrentIndex(clock->currentIndex());
                syncTopic();
                status();
            });
            return;
        }
        task(
            "获取点云布局…", [=](Result &r) { r.info = preview(*s, s->topics[i], 0); },
            [=](Result r) mutable {
                QDialog dlg(this);
                dlg.setWindowTitle("PointCloud2 · 字段映射");
                auto form = new QFormLayout(&dlg);
                auto &layout = r.info.at("layout");
                form->addRow(skin::muted(QString("点步长 %1 B    行步长 %2 B    %3")
                    .arg(layout.at("point_step").get<u64>()).arg(layout.at("row_step").get<u64>())
                    .arg(layout.at("big_endian").get<bool>() ? "大端" : "小端")));
                auto grid = new QTableWidget(0,6);
                grid->setHorizontalHeaderLabels({"原始字段","类型","数量","偏移 B","首点值","目标语义"});
                grid->setEditTriggers(QAbstractItemView::NoEditTriggers);
                grid->verticalHeader()->hide();
                grid->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
                grid->verticalHeader()->setDefaultSectionSize(34);
                form->addRow(grid);
                auto semantics = c.value("semantic", Json::object());
                auto sample = r.info.contains("points") ? r.info.at("points")[0] : Json::object();
                const QStringList types{"","i8","u8","i16","u16","i32","u32","f32","f64"};
                const QStringList targets{"保留原字段","x","y","z","ring","line","intensity","reflectivity","tag"};
                for (auto &v : layout.at("fields")) {
                    int n = grid->rowCount();
                    grid->insertRow(n);
                    string name = v[0];
                    int col=0;
                    for (auto text : QStringList{q(name),types.value(v[2].get<int>()),pretty(v[3]),
                                                 pretty(v[1]),sample.contains(name)?q(sample.at(name).dump()):QString("—")}) {
                        auto item = new QTableWidgetItem(text);
                        grid->setItem(n,col++,item);
                        item->setToolTip(text);
                    }
                    auto target = new skin::Combo;
                    target->addItems(targets);
                    auto current = q(semantics.value(name, ""));
                    if (!current.isEmpty() && current != "point_time") {
                        if (!targets.contains(current)) target->addItem(current);
                        target->setCurrentText(current);
                    }
                    grid->setCellWidget(n,5,target);
                }
                form->addRow(skin::muted("语义标注随映射保存，不改写原始字段。逐点时间需单独确认单位与基准。"));
                auto field = new skin::Combo;
                field->addItem("未知 · 仅保留原始字段");
                for (auto &v : r.info.at("layout").at("fields"))
                    field->addItem(q(v.at(0)));
                auto unit = new skin::Combo;
                unit->addItems({"ns", "us", "ms", "s"});
                auto base = new skin::Combo;
                base->addItems({"header", "record", "absolute"});
                if (c.contains("point_time")) {
                    auto p = c.at("point_time");
                    field->setCurrentText(q(p.at("field")));
                    base->setCurrentText(q(p.at("base")));
                    unit->setCurrentText(q(p.at("unit")));
                }
                form->addRow("逐点时间字段", field);
                form->addRow("原始单位", unit);
                form->addRow("参考时刻", base);
                auto buttons =
                    new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
                connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
                connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
                form->addRow(buttons);
                dlg.resize(820, 535);
                if (!dlg.exec())
                    return;
                Json semantic = Json::object();
                QSet<QString> used;
                for (int n=0; n<grid->rowCount(); ++n) {
                    auto box=static_cast<QComboBox *>(grid->cellWidget(n,5));
                    auto name=grid->item(n,0)->text();
                    if (field->currentIndex() && field->currentText()==name) {
                        valid(!box->currentIndex(), "逐点时间不能同时指定其他语义");
                        semantic[name.toStdString()]="point_time";
                    } else if (box->currentIndex()) {
                        valid(!used.contains(box->currentText()),"目标语义不能重复");
                        used.insert(box->currentText());
                        semantic[name.toStdString()]=box->currentText().toStdString();
                    }
                }
                c["semantic"]=semantic;
                if (!field->currentIndex())
                    c.erase("point_time");
                else
                    c["point_time"] = {
                        {"field", field->currentText().toStdString()},
                        {"unit", unit->currentText().toStdString()},
                        {"base", base->currentText().toStdString()},
                        {"kind", base->currentIndex() == 2 ? "absolute" : "relative"}};
                mapping["channels"][i] = c;
                status();
                details->setPlainText(pretty(c));
            });
    }
    void loadMap(QString path) {
        if (path.isEmpty())
            return;
        auto s = src;
        task(
            "核对模板及首、中、末帧…",
            [=](Result &r) {
                auto m = yaml(pathOf(path));
                auto checked = validate(*s, m);
                auto full = suggestion(*s);
                for (auto &c : full["channels"]) {
                    c["enabled"] = false;
                    for (auto &item : checked.at("channels"))
                        if (item["stream_key"] == c["stream_key"])
                            c = item;
                }
                r.info = full;
            },
            [=](Result r) {
                mapping = r.info;
                populate();
                int matched=0,disabled=0,unsupported=0;
                for(int i=0;i<table->rowCount();++i) {
                    if (!src->topics[idx(i)].reason.empty()) ++unsupported;
                    else if (checked(i)) ++matched;
                    else ++disabled;
                }
                auto summary=QString("模板已应用    ·    启用 %1    未启用 %2    未支持 %3")
                    .arg(matched).arg(disabled).arg(unsupported);
                message->setText(summary);
                shade->notice(summary);
#ifdef STUDIO_UI_TEST
                finish->click();
#endif
            });
    }
    void save() {
        auto s = src;
        auto plan = current();
        auto file = QFileDialog::getSaveFileName(this, "保存映射", "", "YAML (*.yaml)");
        if (file.isEmpty())
            return;
        task(
            "验证并保存映射…",
            [=](Result &r) mutable {
                auto result = validate(*s, plan);
                for (auto &c : plan["channels"])
                    for (auto &v : result["channels"])
                        if (c["stream_key"] == v["stream_key"])
                            c = v;
                QFile out(file);
                auto data = pretty(plan).toUtf8();
                require(out.open(QIODevice::WriteOnly | QIODevice::NewOnly) &&
                            out.write(data) == data.size() && out.flush(),
                        "保存失败，请使用新文件名");
                r.info = result;
            },
            [=](Result r) {
                details->setPlainText(pretty(r.info));
                message->setText("映射已保存");
            });
    }
    void pick(size_t topic, u64 row) {
        for (int n = 0; n < table->rowCount(); ++n)
            if (size_t(idx(n)) == topic) {
                table->selectRow(n);
                ordinal->setMaximum(
                    int(std::min<u64>(INT_MAX, src->topics[topic].rows.size() - 1)));
                ordinal->setValue(int(std::min<u64>(row, INT_MAX)));
                return;
            }
    }
    int activeTab = -1;
    void showPage(int which, QWidget *page) {
        shade->dismiss();
        if (floating) {
            floating->deleteLater();
            floating = nullptr;
        }
        activeTab = which;
        if (compactHeader)
            compactHeader(width() < 1190);
        if (view && page != view)
            view->halt();
        deck->setCurrentWidget(page);
        toolsRow->hide();
        for (int i = 0; i < tabs.size(); i++)
            tabs[i]->setChecked(i == which);
        for (auto b : tabs)
            b->setEnabled(view && which >= 0);
        exportBtn->setEnabled(view && which >= 0);
        if (view && which >= 0) {
            bool camera = false;
            for (int row = 0; row < table->rowCount(); ++row)
                if (checked(row) && src->topics[idx(row)].kind == Kind::Image)
                    camera = true;
            tabs[4]->setEnabled(camera);
            tabs[4]->setToolTip(camera ? "对比图像压缩方案" : "未启用相机通道");
        }
        if (page == view) {
            view->setFocus();
            view->sendSelection();
        }
    }
    void home() {
        if (view) {
            showPage(0, view);
            message->setText(view->statusLine());
        }
    }
    void configure() {
        if (view)
            view->halt();
        if (floating) {
            floating->deleteLater();
            floating = nullptr;
        }
        syncInputType();
        shade->showSheet(mapSheet);
        syncTopic();
        if (timer->isActive())
            togglePlay();
        message->setText("确认传感器通道、时刻来源和字段后，点击完成导入");
    }
    void abandon() {
        shade->dismiss();
        if (timer->isActive())
            togglePlay();
        if (view) {
            src = committed;
            draftIdentity = identity;
            mapping = accepted;
            title->setText(dataset + "    " + metadata);
            title->setToolTip(q(src->path.u8string()));
            search->clear();
            populate();
            home();
        } else {
            src.reset();
            showPage(-1, empty);
            message->setText("已取消导入");
        }
    }
    void browse() {
        if (timer->isActive())
            togglePlay();
        auto s = src;
        auto plan = current();
        auto time = std::make_shared<viewport::Timeline>();
        auto index = std::make_shared<AnalysisIndex>();
        auto id = draftIdentity;
        auto directory = store;
        task(
            "正在校验字段并建立时间索引…",
            [=](Result &r) {
                bool cacheable =
                    !id.isEmpty() && !directory.root.isEmpty() && !s->sbin && !s->topics.empty() &&
                    (s->topics.front().encoding == "ros1" || s->topics.front().encoding == "cdr");
                auto key = "timeline/lengths-v1/" + id + "/" + QByteArray::fromStdString(plan.dump());
                auto data = cacheable ? directory.read(key) : QByteArray();
                if (!id.isEmpty())
                    valid(workcache::fingerprint(s->path, s->files, s->cancel) == id,
                          "数据源有变化，请重新导入");
                time->build(*s, plan, index.get(), data, r.report);
                r.hit = !data.isEmpty();
                if (cacheable && !r.hit && time->timed) {
                    QDataStream out(&data, QIODevice::WriteOnly);
                    for (auto &lane : time->lanes) {
                        auto &topic = s->topics[lane.topic];
                        auto &stamps = index->stamps.at(topic.key);
                        bool lengths = topic.kind != Kind::Imu;
                        if (data.size() + stamps.size() * (lengths ? 12 : 8) > workcache::Store::cap)
                            return;
                        for (size_t i = 0; i < stamps.size(); ++i) {
                            out << qint64(stamps[i]);
                            if (lengths)
                                out << quint32(topic.rows[i].payloadBytes);
                        }
                    }
                    if (out.status() == QDataStream::Ok)
                        directory.write(key, data);
                }
            },
            [=](Result r) {
#ifdef STUDIO_UI_TEST
                qInfo() << "TIMELINE_MS" << loading.elapsed() << "cached" << r.hit;
#endif
                auto summary = draftMeta.section("  ·  ", 0, 1);
                if (time->timed)
                    summary += QString("  ·  %1 s")
                                   .arg(double(u64(time->times.back()) - time->times.front()) / 1e9,
                                        0, 'f', 3);
                auto next = new viewport::View(deck, s, time, io, draftName, summary,
                                               [](Source &source, const Topic &t, u64 n, bool luma) {
                                                   auto f = decode(source, t, n, Json::object());
                                                   return thumbnail(f, true, luma);
                                               });
                if (view) {
                    deck->removeWidget(view);
                    delete view;
                }
                if (pageBody) {
                    deck->removeWidget(pageBody);
                    pageBody->deleteLater();
                    pageBody = nullptr;
                }
                view = next;
                identity = id;
                analysisIndex = index;
                reportKey.clear();
                savedReport.reset();
                lastDiagnosticOptions = nullptr;
                view->setObjectName("workbench");
                deck->addWidget(view);
                committed = src;
                accepted = mapping = plan;
                excludedExports.clear();
                zstdLevel = 3;
#ifndef STUDIO_UI_TEST
                preset->setCurrentIndex(1);
                if (!draftName.startsWith("随包示例")) {
                    QSettings prefs("SensorStudio","Workbench");
                    auto paths = prefs.value("recent").toStringList();
                    auto path = QFileInfo(q(src->path.u8string())).absoluteFilePath();
                    paths.removeAll(path);
                    paths.prepend(path);
                    prefs.setValue("recent", paths.mid(0, 8));
                }
#endif
                dataset = draftName;
                metadata = draftMeta;
                search->clear();
                start->clear();
                end->clear();
                clearBadge();
                preset->setEnabled(!src->sbin);
                exportBtn->setText(src->sbin ? "裁剪导出" : "导出数据");
                view->visibilityChanged = [this](QString s) {
                    if (activeTab == 0 && !busy && !shade->isVisible())
                        message->setText(s);
                };
                view->selected = [this](size_t i, u64 n) {
                    if (!shade->isVisible() && deck->currentWidget() == view && src == committed)
                        pick(i, n);
                };
                view->mapping = [this] {
                    draftName = dataset;
                    draftMeta = metadata;
                    configure();
                };
                view->analyze = [this] {
                    try {
                        diagnostics();
                    } catch (std::exception &e) {
                        error(e.what());
                    }
                };
                view->inspect = [this] { showRow(true); };
                view->saveCamera = [this] {
                    try {
                        auto row = table->currentRow();
                        auto topic = idx(row);
                        auto n = ordinal->value();
                        auto s = src;
                        auto path = QFileDialog::getSaveFileName(this, "保存相机原帧负载");
                        if (!path.isEmpty())
                            task(
                                "保存原帧…",
                                [=](Result &) {
                                    saveVariant(*s, s->topics[topic], n, -1, pathOf(path));
                                },
                                [=](Result) { message->setText("已保存   " + path); });
                    } catch (std::exception &e) {
                        error(e.what());
                    }
                };
                view->rangeChanged = [this](QString a, QString b) {
                    start->setText(a);
                    end->setText(b);
                    message->setText(a.isEmpty() ? "已清除选区"
                                                 : "已应用选区   [" + a + ", " + b + ") ns");
                };
                home();
#ifdef STUDIO_UI_TEST
                if (viewOnly && qEnvironmentVariableIsSet("STUDIO_IMU_SINGLE")) {
                    QTimer::singleShot(100, this, [this] {
                        for (size_t i = 0; i < src->topics.size(); ++i)
                            if (src->topics[i].kind == Kind::Imu && src->topics[i].reason.empty()) {
                                pick(i, 0);
                                single();
                                return;
                            }
                        QCoreApplication::exit(2);
                    });
                    return;
                }
                if (viewOnly && (qEnvironmentVariableIsSet("STUDIO_ESTIMATE_TEST") ||
                                 qEnvironmentVariableIsSet("STUDIO_IMU_AXES") ||
                                 qEnvironmentVariableIsSet("STUDIO_LIVOX_TIME"))) {
                    QTimer::singleShot(100, this, [this] { budget(true); });
                    return;
                }
                if (viewOnly && qEnvironmentVariableIsSet("STUDIO_DETAIL_TEST")) {
                    QTimer::singleShot(100,this,[this]{testDetail(false);});
                    return;
                }
                if (viewOnly && qEnvironmentVariableIntValue("STUDIO_REPORT_TEST")) {
                    QTimer::singleShot(170, view, [this] {
                        diagnostics(true, false,
                                    qEnvironmentVariableIntValue("STUDIO_FULL_REPORT"));
                    });
                    return;
                }
                if (viewOnly && qEnvironmentVariableIntValue("STUDIO_ORBVI_TEST")) {
                    view->checkOrbvi(testDir);
                    return;
                }
                if (viewOnly && qEnvironmentVariableIntValue("STUDIO_SWITCH_TEST")) {
                    auto before = current();
                    view->checkSwitching(testDir, [this, before] { return before == current(); });
                    return;
                }
                if (viewOnly && qEnvironmentVariableIntValue("STUDIO_BENCH_MS") > 0) {
                    view->benchmark(testDir, loading);
                    return;
                }
                auto before = current();
                view->ready = [this, before, stage = 0]() mutable {
                    if (stage++ == 0) {
                        auto slider = view->findChild<QSlider *>();
                        slider->setValue(0);
                        slider->setValue(slider->maximum());
                        for (auto c : view->findChildren<QCheckBox *>("visibility"))
                            c->setChecked(false);
                        return;
                    }
                    if (stage == 2) {
                        for (auto c : view->findChildren<QCheckBox *>("visibility"))
                            c->setChecked(true);
                        auto slider = view->findChild<QSlider *>();
                        slider->setValue(slider->maximum() / 2);
                        return;
                    }
                    if (stage != 3)
                        return;
                    QTimer::singleShot(150, view, [this, before] {
                        if (before != current() || shade->isVisible() ||
                            deck->currentWidget() != view || !view->isVisible()) {
                            error("workbench or mapping mismatch");
                            return;
                        }
                        grab().save(testDir + "/viewer.png");
                        if (viewOnly) {
                            QCoreApplication::exit(0);
                            return;
                        }
                        auto saved = src;
                        auto click = [this](QString id) {
                            view->findChild<QPushButton *>(id)->click();
                        };
                        auto slider = view->findChild<QSlider *>();
                        auto mid = slider->value();
                        slider->setValue(0);
                        click("rangeIn");
                        slider->setValue(mid);
                        click("rangeOut");
                        click("applyRange");
                        if (start->text() != "0" || end->text() != "1000000000") {
                            error("range application failed");
                            return;
                        }
                        view->mapping();
                        select(0);
                        mapSheet->closeButton->click();
                        if (current() != before || src != saved || !view->isVisible() ||
                            end->text() != "1000000000") {
                            error("cancel lost session");
                            return;
                        }
                        view->resetRange();
                        if (!interval().is_null()) {
                            error("selection not reset");
                            return;
                        }
                        diagnostics(false);
                    });
                };
#endif
            });
    }
    static QString eventLabel(const QString &kind) {
        static const QMap<QString, QString> names{{"duplicate", "时间重复"},
                                                  {"backward", "时间回跳"},
                                                  {"gap", "可疑间隔"},
                                                  {"nonfinite", "非有限值"},
                                                  {"constant_32", "连续 32 次不变"},
                                                  {"format_change", "图像规格变化"},
                                                  {"repeated_pixels", "像素重复"},
                                                  {"repeated_bytes", "负载字节重复"},
                                                  {"low_sharpness", "清晰度较低 · 同规格 P10"},
                                                  {"dark_over_90pct", "暗部超过 90%"},
                                                  {"bright_over_90pct", "亮部超过 90%"},
                                                  {"empty_cloud", "空点云"},
                                                  {"point_drop_over_50pct", "点数下降超过 50%"},
                                                  {"nonfinite_points", "非有限坐标"},
                                                  {"image_decode", "图像解码失败"},
                                                  {"missing_time", "缺失时间"}};
        auto key = kind.section(':', 0, 0);
        auto label = names.value(key, key);
        if (key != kind && key != "image_decode")
            label += " · " + kind.section(':', 1);
        return label;
    }
    void diagnosticSheet(std::shared_ptr<Json> report) {
        auto &channels = report->at("channels");
        auto &events = report->at("events");
        auto d = surface("数据诊断", 660, 710);
        bool timing = report->value("scope", "") == "timestamps_only";
        auto top = new QHBoxLayout;
        d->body->addLayout(top);
        auto source = skin::text(dataset + "   ·   " + (channels[0].at("range").is_null() ? "全段" : "选区"), "field");
        source->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        source->setToolTip(dataset);
        top->addWidget(source, 1);
        top->addWidget(skin::text(reportLabel, "badge"));
        auto warning =
            skin::text(QString(timing ? "%1 处采样异常" : "%1 处候选事件").arg(events.size()));
        warning->setStyleSheet("color:#ffb65c;font-size:14px;");
        top->addWidget(warning);
        badge->setText("数据诊断  " + QString::number(events.size()));
        auto stats = new QTableWidget(int(channels.size()), 5);
        stats->setObjectName("details");
        stats->verticalHeader()->hide();
        stats->setShowGrid(false);
        stats->setEditTriggers(QAbstractItemView::NoEditTriggers);
        stats->setHorizontalHeaderLabels({"通道", "消息数", "平均频率", "最大间隔", "疑似缺失"});
        stats->horizontalHeader()->setDefaultAlignment(Qt::AlignVCenter | Qt::AlignLeft);
        stats->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
        stats->horizontalHeader()->setFixedHeight(38);
        stats->verticalHeader()->setDefaultSectionSize(38);
        stats->setFixedHeight(39 + 38 * std::min(6, int(channels.size())));
        int row = 0;
        for (auto &c : channels) {
            auto hz = c.contains("average_hz")
                          ? QString::number(c.at("average_hz").get<double>(), 'g', 5) + " Hz"
                          : "—";
            auto ms = c.contains("maximum_ns")
                          ? QString::number(q(c.at("maximum_ns")).toDouble() / 1e6, 'g', 5) + " ms"
                          : "—";
            int col = 0;
            for (auto value :
                 QStringList{q(c.at("sensor")), QString::number(c.at("count").get<u64>()), hz, ms,
                             c.at("variable_rate").get<bool>()
                                 ? QString("—")
                                 : QString::number(c.at("estimated_missing").get<u64>())}) {
                auto cell = new QTableWidgetItem(value);
                if (!col)
                    cell->setForeground(QColor(value.startsWith("imu")   ? "#ffb65c"
                                               : value.startsWith("cam") ? "#61a4ff"
                                                                         : "#44e5bc"));
                if (col == 4 && value.toLongLong() > 0)
                    cell->setForeground(QColor("#ffb65c"));
                stats->setItem(row, col++, cell);
            }
            ++row;
        }
        d->body->addWidget(stats);
        d->body->addWidget(skin::text(events.empty() ? "未检出异常" : "异常定位", "section"));
        QPushButton *first = nullptr;
        for (int i = 0; i < std::min(2, int(events.size())); ++i) {
            auto &e = events.at(i);
            auto block = skin::block();
            auto line = new QHBoxLayout(block);
            line->setContentsMargins(14, 13, 14, 13);
            block->setMinimumHeight(82);
            auto words = new QVBoxLayout;
            auto title =
                skin::text(q(e.at("sensor")) + " · " + eventLabel(q(e.at("kind"))), "section");
            title->setStyleSheet("color:#ffb65c;");
            words->addWidget(title);
            QString note = "源序号 #" + q(e.at("ordinal"));
            auto delta = q(e.value("interval_ns", ""));
            if (!delta.isEmpty())
                note += "    间隔 " + QString::number(delta.toDouble() / 1e6, 'g', 6) + " ms";
            if (e.value("estimated_missing", u64(0)))
                note += QString("    疑似缺失 %1 条").arg(e.at("estimated_missing").get<u64>());
            words->addWidget(skin::text(note, "field"));
            line->addLayout(words, 1);
            QString jumpText = "定位 #" + q(e.at("ordinal"));
            for (const auto &cfg : analysisIndex->channels) {
                if (cfg.at("id") != e.at("sensor")) continue;
                auto it = analysisIndex->stamps.find(cfg.at("stream_key").get<string>());
                auto sourceRow = std::stoull(e.at("row").get<string>());
                if (it != analysisIndex->stamps.end() && sourceRow < it->second.size()) {
                    auto pos = skin::clockText(u64(it->second.at(sourceRow)) - analysisIndex->origin);
                    jumpText = "定位 " + (pos.startsWith("00:") ? pos.mid(3) : pos);
                }
            }
            auto jump = button(line, jumpText, [this, e] {
                for (int n = 0; n < table->rowCount(); ++n)
                    if (checked(n) && table->item(n, 4)->text() == q(e.at("sensor"))) {
                        auto topic = idx(n);
                        home();
                        view->position(topic, std::stoull(e.at("row").get<string>()));
                        return;
                    }
            });
            jump->setObjectName("small");
            jump->setToolTip(q(e.value("time_ns", "")) + " ns");
            if (!first)
                first = jump;
            d->body->addWidget(block);
        }
        d->body->addWidget(skin::muted(events.size() > 2
                                           ? "显示前两处异常，打开详细报告可筛选并定位全部记录。"
                                           : "按源序统计，疑似缺失数根据采样间隔估算。"));
        d->body->addStretch();
        button(d->foot, "详细报告", [=] { showReport(report, true, true); })->setObjectName("flat");
        button(d->foot, "重新诊断", [this, timing] {
            diagnostics(true, false, !timing, true);
        })->setObjectName("flat");
        if (timing)
            button(d->foot, "完整诊断", [this] {
                diagnostics(true, false, true);
            })->setToolTip("逐帧检查图像、点云和 IMU 数据内容");
        d->foot->addStretch();
        button(d->foot, "取消", [this] { closeSurface(); });
        button(d->foot, timing ? "保存时序报告" : "保存诊断报告", [=] {
            panels::saveJson(d, *report);
        })->setObjectName("export");
#ifdef STUDIO_UI_TEST
        QTimer::singleShot(95, d, [=] {
            grab().save(testDir + "/diagnostics.png");
            if (viewOnly && qEnvironmentVariableIntValue("STUDIO_REPORT_TEST")) {
                auto step = perfStep++;
                if (step == 0) {
                    if (lastReportHit !=
                        bool(qEnvironmentVariableIntValue("STUDIO_EXPECT_REPORT"))) {
                        error("unexpected disk report state");
                        return;
                    }
                    closeSurface();
                    single();
                    closeSurface();
                    diagnostics(true);
                } else if (step == 1) {
                    if (!lastReportHit) {
                        error("switching lost report");
                        return;
                    }
                    closeSurface();
                    start->setText("0");
                    end->setText("1000000000");
                    diagnostics(true, false, false, true);
                } else if (step == 2) {
                    if (lastReportHit || report->at("channels")[0].at("range").is_null()) {
                        error("selection reused stale report");
                        return;
                    }
                    closeSurface();
                    start->clear();
                    end->clear();
                    diagnostics(true);
                } else {
                    if (!lastReportHit) {
                        error("previous interval missing");
                        return;
                    }
                    qInfo() << "PASS report navigation, forced refresh, selection and restore";
                    QCoreApplication::exit(0);
                }
                return;
            }
            if (!first || shade->current() != d || !view->isVisible()) {
                error("missing diagnostic sheet or event");
                return;
            }
            first->click();
            if (shade->isVisible() || !view->isVisible()) {
                error("event navigation");
                return;
            }
            single();
            QTimer::singleShot(90, this, [this] {
                grab().save(testDir + "/conversion.png");
                if (qEnvironmentVariableIsSet("STUDIO_TEST_DRAFT"))
                    budget(true);
                else
                    trial();
            });
        });
#endif
    }
    void inspectSensor(const Json &channel, size_t topic, std::optional<u64> picked = {}) {
        auto s = src;
        auto index = analysisIndex;
        auto id = channel.at("sensor").get<string>();
        auto plan = current();
        const bool camera = s->topics.at(topic).kind == Kind::Image;
        auto scope = channel.at("range");
        auto basis = channel.at("time_source").get<string>();
        auto cfg = channel.at("mapping");
        if (cfg.at("time_source") == basis)
            basis.clear();
        if (camera) {
            auto row = picked.value_or(ordinal->value());
            if (!picked) {
                bool ok = false;
                row = QInputDialog::getInt(this, "图像与直方图", "源行（从 0 开始）", int(row), 0,
                    int(std::min<size_t>(INT_MAX, s->topics[topic].rows.size()-1)), 1, &ok);
                if (!ok) return;
            }
            scope = {{"row",row}};
        } else {
            if (scope.is_null()) scope = interval();
            valid(!scope.is_null(), "请先在浏览页应用选区，或在分析参数中选择当前帧");
        }
        task(camera ? "读取源图像和直方图…" : "比较六轴选区与全段…",
            [=](Result &r) {
                auto measure = [&](Json range) {
                    return analyzeChannel(*s, plan, id, basis, 1.5, range, false, 0, r.report, index.get());
                };
                r.info = measure(scope);
                if (camera) {
                    auto f = decode(*s,s->topics[topic],scope.at("row").get<u64>(),cfg);
                    r.image = thumbnail(f,true);
                    require(!r.image.isNull(), "此帧无法显示");
                } else {
                    auto whole=measure(nullptr);
                    r.info["whole"] = whole.value("axes",Json::object());
                }
            }, [=](Result r) {
                QDialog dlg(this);
                dlg.setWindowTitle(q(id) + (camera ? "    ·    图像与直方图" : "    ·    选区与全段"));
                auto box = new QVBoxLayout(&dlg);
                if (camera) {
                    auto frame = new QLabel;
                    frame->setAlignment(Qt::AlignCenter);
                    frame->setPixmap(QPixmap::fromImage(r.image).scaled(480,360,Qt::KeepAspectRatio,Qt::SmoothTransformation));
                    auto chart = new panels::Trend;
                    auto images = new QHBoxLayout;
                    images->addWidget(frame,1);
                    images->addWidget(chart,1);
                    box->addLayout(images,1);
                    const auto &item = r.info.at("frames").at(0);
                    if (r.info.at("gray_pixels_8bit") != 0)
                        chart->set(r.info,4,"灰度直方图 · 8 位");
                    else chart->hide();
                    box->addWidget(skin::text(QString("源序号 #%1    ·    %2 × %3    ·    %4    ·    %5 ns")
                        .arg(q(item.at("ordinal"))).arg(r.image.width()).arg(r.image.height())
                        .arg(q(item.value("encoding",""))).arg(q(item.at("time_ns")))));
                    auto links = new QHBoxLayout;
                    box->addLayout(links);
                    links->addStretch();
                    button(links,"定位源记录",[&]{dlg.accept();});
                } else {
                    auto grid = new QTableWidget(0,5);
                    grid->setHorizontalHeaderLabels({"原始轴","指标","选区","全段","选区 − 全段"});
                    grid->setEditTriggers(QAbstractItemView::NoEditTriggers);
                    grid->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
                    grid->verticalHeader()->hide();
                    box->addWidget(skin::muted("加速度 m/s²    ·    角速度 rad/s    ·    非有限值不参与统计"));
                    box->addWidget(grid);
                    const QStringList names{"均值","总体标准差","最小值","最大值","均方根","有效数"};
                    for (auto &axis:r.info.at("whole").items()) {
                        int metric = 0;
                        for (auto k:{"mean","stddev","min","max","rms","count"}) {
                            int n=grid->rowCount(), col=0;
                            grid->insertRow(n);
                            auto a=r.info["axes"][axis.key()][k], b=axis.value()[k];
                            auto fmt=[](const Json &x){return x.is_number()?QString::number(x.get<double>(), 'g',10):QString("—");};
                            Json diff=nullptr;
                            if (a.is_number() && b.is_number()) diff=a.get<double>()-b.get<double>();
                            for(auto text:QStringList{q(axis.key()),names[metric++],fmt(a),fmt(b),fmt(diff)})
                                grid->setItem(n,col++,new QTableWidgetItem(text));
                        }
                    }
                }
                dlg.resize(camera?980:820, std::min(535,height()-50));
#ifdef STUDIO_UI_TEST
                if (qEnvironmentVariableIsSet("STUDIO_DETAIL_TEST"))
                    QTimer::singleShot(85,&dlg,[&]{
                        dlg.grab().save(testDir+(camera?"/camera-detail.png":"/imu-detail.png"));
                        dlg.reject();
                    });
#endif
                if (dlg.exec() && camera) {
                    home();
                    view->position(topic,scope.at("row").get<u64>());
                }
#ifdef STUDIO_UI_TEST
                if (qEnvironmentVariableIsSet("STUDIO_DETAIL_TEST")) {
                    if (camera) QCoreApplication::exit(0);
                    else QTimer::singleShot(30,this,[this]{testDetail(true);});
                }
#endif
            });
    }
#ifdef STUDIO_UI_TEST
    void testDetail(bool camera) {
        for(auto &cfg:analysisIndex->channels)
            if (cfg.at("kind") == (camera?"image":"imu")) {
                auto &sensor=src->find(cfg.at("topic"),cfg.at("type"),cfg.at("stream_key"));
                Json range = camera ? Json(nullptr) : Json{{"start","500000000"},{"end_exclusive","1000000000"}};
                inspectSensor({{"sensor",cfg.at("id")},{"mapping",cfg},{"range",range},
                               {"time_source",cfg.at("time_source")}},&sensor-src->topics.data(),0);
                return;
            }
    }
#endif
    void showReport(std::shared_ptr<Json> report, bool all, bool detailed = false) {
        bool timing = report->value("scope", "") == "timestamps_only";
        auto &channels = report->at("channels");
        valid(!channels.empty(), "没有数据");
        if (all && !detailed) {
            diagnosticSheet(report);
            return;
        }
        auto page = newPage(all ? 2 : 1);
        auto root = new QHBoxLayout(page);
        root->setContentsMargins(0, 0, 0, 0);
        auto side = skin::panel();
        side->setFixedWidth(std::clamp(int(width() * .18), 190, 300));
        root->setSpacing(14);
        auto left = new QVBoxLayout(side);
        left->addWidget(skin::text("传感器通道", "field"));
        auto channel = new QListWidget;
        channel->setObjectName("channelList");
        channel->setSpacing(2);
        channel->setIconSize(QSize(19, 19));
        left->addWidget(channel, 1);
        auto plan = current();
        for (int n = 0; n < table->rowCount(); n++)
            if (checked(n)) {
                auto id = table->item(n, 4)->text();
                auto type = src->topics[idx(n)].kind;
                auto entry =
                    new QListWidgetItem(skin::symbol(type == Kind::Imu     ? "pulse"
                                                     : type == Kind::Image ? "camera"
                                                                           : "box",
                                                     QColor(type == Kind::Imu     ? "#ffb65c"
                                                            : type == Kind::Image ? "#61a4ff"
                                                                                  : "#44e5bc")),
                                        id + "\n" +
                                            (type == Kind::Imu     ? "六轴与采样间隔"
                                             : type == Kind::Image ? "图像质量与亮度"
                                                                   : "点云几何与强度"),
                                        channel);
                entry->setData(Qt::UserRole, n);
                entry->setSizeHint(QSize(120, 64));
                entry->setToolTip(table->item(n, 1)->text());
                if (id == q(channels[0].at("sensor")))
                    channel->setCurrentItem(entry);
            }
        skin::rule(left);
        left->addWidget(skin::text("本地文件", "field"));
        button(left, "打开本地文件", [this] { importChooser(); })->setObjectName("flat");
        button(left, "设置时基和阈值", [this, all] { diagnostics(all, true); });
        button(left, "返回数据浏览", [this] { home(); });
        root->addWidget(side);
        auto body = new QWidget;
        root->addWidget(body, 1);
        auto box = new QVBoxLayout(body);
        box->setContentsMargins(0, 0, 0, 0);
        box->setSpacing(12);
        auto bar = new QHBoxLayout;
        box->addLayout(bar);
        auto title = skin::text("", "hero");
        auto heading = new QVBoxLayout;
        bar->addLayout(heading, 1);
        heading->addWidget(title);
        heading->addWidget(skin::text(
            dataset + (timing ? "   ·   仅时序，点击完整分析查看数据内容" : ""), "field"));
        title->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        bar->setContentsMargins(0, 8, 0, 7);
        auto mode = new skin::Combo;
        mode->addItems({"源序间隔 ms", "间隔直方图 ms", "每秒消息数", "每秒负载 B", "灰度直方图",
                        "清晰度", "灰度均值", "点数"});
        if (timing) {
            while (mode->count() > 3)
                mode->removeItem(3);
            button(bar, "完整分析", [this, all] { diagnostics(all, false, true); });
        }
        auto reportButton = button(bar, timing ? " 时序报告" : " 分析报告",
                                   [=] { panels::saveJson(page, *report); });
        reportButton->setIcon(skin::symbol("import"));
        auto convert = button(bar, " 转换当前数据", [this] { single(); });
        convert->setObjectName("export");
        convert->setIcon(skin::symbol("swap", QColor("#072e26")));
        button(left, "导出异常 CSV", [=] {
            auto file = QFileDialog::getSaveFileName(page, "异常", "", "CSV (*.csv)");
            if (!file.isEmpty())
                eventsCSV(*report, pathOf(file));
        });
        auto cards = new QHBoxLayout;
        box->addLayout(cards);
        QVector<QLabel *> values;
        for (auto label : {"采样点数", "典型频率", "重复 / 回跳", "最大间隔", "疑似缺样"}) {
            auto card = skin::panel();
            card->setFixedHeight(height() < 630 ? 68 : 88);
            auto l = new QVBoxLayout(card);
            l->setSpacing(2);
            l->addWidget(skin::text(label, "muted"));
            auto v = skin::text("", "hero");
            v->setStyleSheet(values.size() == 4 ? "color:#ffb65c;" : "color:#eef2f8;");
            l->addWidget(v);
            values << v;
            cards->addWidget(card, 1);
            if (values.size() == 3)
                card->hide();
        }
        auto chart = new panels::Trend;
        chart->setMinimumHeight(82);
        auto split = new QSplitter;
        box->addWidget(split, 7);
        split->setHandleWidth(12);
        split->setChildrenCollapsible(false);
        auto trends = skin::panel();
        auto graph = new QVBoxLayout(trends);
        graph->setContentsMargins(16, 14, 16, 12);
        auto modes = new QHBoxLayout;
        graph->addLayout(modes);
        modes->addWidget(skin::text("样本趋势", "section"), 1);
        for (int k : {0,1,2}) {
            auto jump = button(modes,QStringList{"采样间隔","直方图","每秒消息"}[k],
                               [mode,k]{mode->setCurrentIndex(k);});
            jump->setCheckable(true);
            jump->setObjectName("small");
            jump->setChecked(!k);
            jump->setVisible(width() >= 1260);
            connect(mode,&QComboBox::currentIndexChanged,jump,[jump,k](int i){jump->setChecked(i==k);});
        }
        modes->addWidget(mode);
        auto detail = button(modes, "查看细节", [=] {
            if (!channel->currentItem()) return;
            int row=channel->currentItem()->data(Qt::UserRole).toInt();
            for (auto &c:report->at("channels"))
                if (c.at("sensor")==table->item(row,4)->text().toStdString()) {
                    inspectSensor(c,idx(row));
                    break;
                }
        });
        detail->setObjectName("small");
        graph->addWidget(chart, 1);
        auto hint =
            skin::muted("横轴为源文件中的样本序号，单击曲线定位源记录。滚轮缩放，拖动平移。");
        graph->addWidget(hint);
        hint->setVisible(height() > 640);
        split->addWidget(trends);
        auto lower = skin::panel();
        box->addWidget(lower, 3);
        auto detailsBox = new QVBoxLayout(lower);
        auto dataCard = skin::panel();
        auto featureBox = new QVBoxLayout(dataCard);
        featureBox->addWidget(skin::text("数据特征", "section"));
        auto events = new QTableWidget(0, 5);
        events->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Ignored);
        events->setMinimumHeight(40);
        events->setHorizontalHeaderLabels({"通道", "源序号", "事件", "间隔 ns", "时刻 ns"});
        events->setEditTriggers(QAbstractItemView::NoEditTriggers);
        events->setSelectionMode(QAbstractItemView::SingleSelection);
        events->setSelectionBehavior(QAbstractItemView::SelectRows);
        events->horizontalHeader()->setStretchLastSection(true);
        auto features = new QTableWidget(0, 2);
        features->setHorizontalHeaderLabels({"数据特征", "测量值"});
        features->setEditTriggers(QAbstractItemView::NoEditTriggers);
        features->verticalHeader()->hide();
        features->horizontalHeader()->setStretchLastSection(true);
        features->horizontalHeader()->hide();
        features->setShowGrid(false);
        features->setObjectName("details");
        features->verticalHeader()->setDefaultSectionSize(37);
        featureBox->addWidget(features);
        split->addWidget(dataCard);
        events->setObjectName("details");
        events->verticalHeader()->hide();
        events->setShowGrid(false);
        events->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        detailsBox->addWidget(events, 1);
        split->setSizes({650, 325});
        auto refresh = [=] {
            if (!channel->currentItem())
                return;
            int row = channel->currentItem()->data(Qt::UserRole).toInt();
            auto sensor = table->item(row, 4)->text().toStdString();
            for (auto &j : report->at("channels"))
                if (j.at("sensor") == sensor) {
                    auto type = src->topics[idx(row)].kind;
                    detail->setVisible(type==Kind::Image || type==Kind::Imu);
                    detail->setText(type==Kind::Image ? "原图与直方图" : "选区对照");
                    title->setText(timing                ? "采样时序分析"
                                   : type == Kind::Imu   ? "IMU 采样与六轴分析"
                                   : type == Kind::Image ? "图像质量与亮度分析"
                                                         : "点云几何与强度分析");
                    title->setToolTip(q(sensor) + "  ·  " + q(j.at("time_source")));
                    values[0]->setText(QString::number(j.at("count").get<u64>()));
                    values[1]->setText(
                        j.contains("typical_hz")
                            ? QString::number(j.at("typical_hz").get<double>(), 'g', 6) + " Hz"
                            : "—");
                    values[2]->setText(QString::number(j.at("duplicate_adjacent").get<u64>()) +
                                       " / " +
                                       QString::number(j.at("backward_adjacent").get<u64>()));
                    values[3]->setText(
                        j.contains("maximum_ns")
                            ? QString::number(q(j.at("maximum_ns")).toDouble() / 1e6, 'g', 5) +
                                  " ms"
                            : "—");
                    values[4]->setText(j.at("variable_rate")
                                           ? "已关闭"
                                           : QString::number(j.at("estimated_missing").get<u64>()));
                    chart->set(j, mode->currentIndex(), mode->currentText());
                    chart->locate = [this, topic = idx(row), sensor, page, mode, report](u64 sourceRow) {
                        if (deck->currentWidget() != page || busy)
                            return;
                        if (mode->currentIndex()==5 || mode->currentIndex()==6) {
                            for (auto &c:report->at("channels"))
                                if (c.at("sensor")==sensor) {
                                    inspectSensor(c,topic,sourceRow);
                                    return;
                                }
                        }
                        home();
                        view->position(topic, sourceRow);
                        message->setText("曲线定位   ·   " + q(sensor) + "   源行 " +
                                         QString::number(sourceRow));
                    };
                    features->setRowCount(0);
                    auto add = [&](QString label, const Json &v) {
                        auto n = features->rowCount();
                        features->insertRow(n);
                        features->setItem(n, 0, new QTableWidgetItem(label));
                        auto value = v.is_string() ? q(v)
                                     : v.is_number_float()
                                         ? QString::number(v.get<double>(), 'g', 8)
                                         : q(v.dump());
                        features->setItem(n, 1, new QTableWidgetItem(value));
                        features->item(n, 1)->setToolTip(value);
                        features->item(n, 1)->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
                    };
                    add("分析范围", j.at("range").is_null() ? Json("全段 · 精确") : j.at("range"));
                    if (j.contains("orbvi")) {
                        auto &g = j.at("orbvi");
                        add("组序号缺口次数", g.at("sequence_gaps"));
                        add("重复组序号", g.at("duplicates"));
                        add("组序号回退", g.at("backwards"));
                        add("会话切换", g.at("session_changes"));
                        add("四目原始时差最大值 (ns)", g.at("max_raw_spread_ns"));
                        add("四目同步时差最大值 (ns)", g.at("max_synchronized_spread_ns"));
                        add("曝光无效帧", g.at("invalid_exposure"));
                        add("时间映射无效帧", g.at("invalid_mapping"));
                        add("绝对时间有效帧", g.at("absolute_time_valid"));
                        add("同步状态分布", g.at("sync_states"));
                    }
                    if (j.contains("axes"))
                        for (auto &v : j["axes"].items()) {
                            for (auto &entry :
                                 std::vector<std::pair<string, QString>>{{"mean", "均值"},
                                                                         {"stddev", "标准差"},
                                                                         {"min", "最小"},
                                                                         {"max", "最大"},
                                                                         {"rms", "均方根"},
                                                                         {"count", "有效数"},
                                                                         {"invalid", "无效数"}})
                                if (v.value().contains(entry.first))
                                    add(q(v.key()) + "  " + entry.second,
                                        v.value().at(entry.first));
                        }
                    for (auto &entry : std::vector<std::pair<string, QString>>{
                             {"valid_timestamps", "有效时刻"},
                             {"dark_fraction", "暗部占比"},
                             {"bright_fraction", "亮部占比"},
                             {"gray_pixels_8bit", "8 位统计像素数"},
                             {"points", "总点数"},
                             {"zero_distance", "零距离点"},
                             {"nonfinite_xyz", "非有限坐标"},
                             {"nonfinite_fields", "非有限字段点"},
                             {"point_time_fraction", "逐点时间可用率"},
                             {"decode_failures", "解码失败"},
                             {"payload_bytes", "负载 B"},
                             {"payload_bytes_per_s", "负载 B/s"},
                             {"p95_ns", "间隔 P95 ns"},
                             {"p99_ns", "间隔 P99 ns"},
                             {"jitter_ns", "抖动 ns"},
                             {"coverage", "覆盖区间 ns"},
                             {"maximum_ns", "最大正间隔 ns"},
                             {"average_hz", "平均频率 Hz"},
                             {"empty_frames", "空帧"},
                             {"distance_bins", "距离分布"},
                             {"lines", "线号点数"}})
                        if (j.contains(entry.first))
                            add(entry.second, j.at(entry.first));
                    if (all)
                        add("共同覆盖", report->at("common_coverage"));
                    features->resizeColumnToContents(0);
                    break;
                }
        };
        connect(channel, &QListWidget::currentRowChanged, page, [=] {
            if (!channel->currentItem())
                return;
            int row = channel->currentItem()->data(Qt::UserRole).toInt();
            if (table->currentRow() != row)
                pick(idx(row), 0);
            if (all)
                refresh();
            else
                diagnostics();
        });
        connect(mode, &QComboBox::currentIndexChanged, page, refresh);
        refresh();
        struct Selection {
            vector<size_t> found;
            int offset = 0;
        };
        auto sel = std::make_shared<Selection>();
        auto actions = new QHBoxLayout;
        detailsBox->insertLayout(0, actions);
        actions->addWidget(
            skin::text(QString("异常记录 · %1").arg(report->at("events").size()), "section"));
        auto filter = new QLineEdit;
        filter->setPlaceholderText("按通道或事件筛选");
        auto shortcuts = new skin::Combo;
        shortcuts->addItems({"全部事件", "清晰度较低", "暗部", "亮部", "像素重复", "负载字节重复",
                             "点数下降", "可疑间隔"});
        shortcuts->setMaximumWidth(114);
        actions->addWidget(shortcuts);
        connect(shortcuts, &QComboBox::activated, page,
                [=](int i) { filter->setText(i ? shortcuts->itemText(i) : QString()); });
        actions->addWidget(filter, 1);
        auto show = [=](int position) {
            sel->offset = position / 500 * 500;
            QSignalBlocker block(events);
            events->setRowCount(0);
            for (int i = sel->offset; i < std::min(int(sel->found.size()), sel->offset + 500);
                 ++i) {
                auto &e = report->at("events")[sel->found.at(i)];
                int col = 0;
                events->insertRow(i % 500);
                for (auto key : {"sensor", "ordinal", "kind", "interval_ns", "time_ns"}) {
                    auto value = q(e.value(key, ""));
                    auto item = new QTableWidgetItem(value);
                    if (col == 2) {
                        item->setText(eventLabel(value));
                        item->setToolTip(value);
                        item->setForeground(QColor(value == "backward" ? "#ff896c" : "#f4c07a"));
                    }
                    events->setItem(i % 500, col++, item);
                }
            }
            events->resizeColumnsToContents();
            for (int col = 0; col < events->columnCount(); ++col)
                events->setColumnWidth(col, events->columnWidth(col) + 22);
            block.unblock();
            if (!sel->found.empty())
                events->selectRow(position % 500);
        };
        auto searchEvents = [=] {
            sel->found.clear();
            auto &list = report->at("events");
            for (size_t i = 0; i < list.size(); i++)
                if ((q(list[i].at("sensor")) + " " + q(list[i].at("kind")) + " " +
                     eventLabel(q(list[i].at("kind"))))
                        .contains(filter->text(), Qt::CaseInsensitive))
                    sel->found.push_back(i);
            show(0);
        };
        connect(filter, &QLineEdit::textChanged, page, searchEvents);
        searchEvents();
        for (int dir : {-1, 1})
            button(actions, dir < 0 ? "上一处" : "下一处", [=] {
                if (!sel->found.empty()) {
                    int count = int(sel->found.size());
                    auto pos = (sel->offset + events->currentRow() + dir + count) % count;
                    show(pos);
                }
            });
        auto jumpTo = [=] {
            if (events->currentRow() < 0)
                return;
            auto &e = report->at("events")[sel->found.at(sel->offset + events->currentRow())];
            for (int row = 0; row < table->rowCount(); ++row)
                if (checked(row) && plan.at("channels").at(idx(row)).at("id") == e.at("sensor")) {
                    home();
                    view->position(idx(row), std::stoull(e.at("row").get<string>()));
                    message->setText("已定位   " + q(e.at("sensor")) + "   #" + q(e.at("ordinal")) +
                                     "    " + eventLabel(q(e.at("kind"))));
                    break;
                }
        };
        auto jump = button(actions, "定位源记录", jumpTo);
        jump->setObjectName("export");
        connect(events, &QTableWidget::cellDoubleClicked, page, jumpTo);
        if (all)
            connect(events, &QTableWidget::currentCellChanged, page, [=](int row, int, int, int) {
                if (row < 0 || !events->item(row, 0))
                    return;
                for (int j = 0; j < channel->count(); ++j) {
                    auto n = channel->item(j)->data(Qt::UserRole).toInt();
                    if (table->item(n, 4)->text() == events->item(row, 0)->text()) {
                        channel->setCurrentRow(j);
                        break;
                    }
                }
            });
        if (all)
            badge->setText("数据诊断  " + QString::number(report->at("events").size()));
        message->setText("分析完成    ·    单击曲线样本或双击事件定位    ·    滚轮缩放，拖动平移   "
                         " ·    缺样数为估算");
#ifdef STUDIO_UI_TEST
        QTimer::singleShot(95, page, [=] {
            grab().save(testDir + (all ? "/diagnostics.png" : "/analysis.png"));
            if (!all) {
                // The untrimmed test cloud's first interval ends on source row 1.
                QPointF pt(72, 32);
                QMouseEvent hit(QEvent::MouseButtonRelease, pt, pt, Qt::LeftButton, Qt::NoButton,
                                Qt::NoModifier);
                QApplication::sendEvent(chart, &hit);
                QTimer::singleShot(QApplication::doubleClickInterval() + 180, this, [this] {
                    if (deck->currentWidget() != view || ordinal->value() != 1) {
                        error("chart navigation");
                        return;
                    }
                    diagnostics(true);
                });
                return;
            }
        });
#endif
    }

    QString reportLabel;
#ifdef STUDIO_UI_TEST
    bool lastReportHit = false;
    int perfStep = 0;
#endif
    void diagnostics(bool all = false, bool parameters = false, bool full = false,
                     bool refresh = false) {
        int row = table->currentRow();
        valid(all || (row >= 0 && checked(row)), "请选择已启用的通道");
        if (timer->isActive())
            togglePlay();
        auto s = src;
        auto plan = current();
        auto range = interval();
        string id = all ? "all" : plan.at("channels").at(idx(row)).at("id").get<string>();
        double factor = 1.5;
        bool variable = false;
        ns nominal = 0;
        string basis;
        auto chosen = ordinal->value();
        auto selection = range;
        if (all && !parameters && lastDiagnosticOptions.is_object() &&
            selection == lastDiagnosticInterval) {
            range = lastDiagnosticOptions.at("range");
            basis = lastDiagnosticOptions.at("basis").get<string>();
            nominal = lastDiagnosticOptions.at("nominal").get<ns>();
            variable = lastDiagnosticOptions.at("variable").get<bool>();
            factor = lastDiagnosticOptions.at("factor").get<double>();
            if (!basis.empty() || variable || nominal || factor != 1.5)
                full = true;
        }
        if (parameters) {
            QDialog config(this);
            config.setWindowTitle("分析参数");
            auto f = new QFormLayout(&config);
            auto threshold = new QDoubleSpinBox;
            threshold->setRange(1.01, 100);
            threshold->setValue(1.5);
            f->addRow("可疑间隔倍数", threshold);
            auto period = new QLineEdit;
            period->setPlaceholderText("留空采用正间隔下中位数");
            f->addRow("标称周期 ns", period);
            auto adaptive = new QCheckBox("变频流，关闭缺样估计");
            f->addRow(adaptive);
            auto time = new skin::Combo;
            time->addItems({"通道所选时刻", "header", "record", "timebase"});
            f->addRow("时间来源", time);
            auto scope = new skin::Combo;
            scope->addItems({"主窗口选区", "全段"});
            if (!all)
                scope->addItem("当前帧");
            f->addRow("范围", scope);
            panels::acceptButtons(config, f);
            if (!config.exec())
                return;
            variable = adaptive->isChecked();
            factor = threshold->value();
            if (!period->text().isEmpty()) {
                nominal = integer(period->text().toStdString());
                valid(nominal > 0, "周期应为正数");
            }
            if (time->currentIndex())
                basis = time->currentText().toStdString();
            if (scope->currentIndex() == 1)
                range = nullptr;
            if (scope->currentIndex() == 2)
                range = {{"row", chosen}};
        }
        auto index = analysisIndex;
        auto directory = store;
        auto sourceId = identity;
        // Always keep a quick timestamp report distinct from decoded sensor statistics.
        bool timingOnly = !full && !parameters && !index->stamps.empty() &&
                          (all || (s->topics[idx(row)].kind != Kind::Imu &&
                                   s->topics[idx(row)].rows.size() > 200));
        Json request = {{"mapping", plan},       {"all", all},           {"sensor", id},
                        {"options", s->options}, {"range", range},       {"basis", basis},
                        {"factor", factor},      {"variable", variable}, {"nominal", nominal}};
        auto key = "report/" + sourceId + "/" +
                   workcache::digest(QByteArray::fromStdString(request.dump()));
        auto previous = all && reportKey == key ? savedReport : std::shared_ptr<Json>();
        auto result = std::make_shared<std::shared_ptr<Json>>();
        QElapsedTimer clock;
        clock.start();
        if (refresh && previous)
            timingOnly = previous->value("scope", "") == "timestamps_only" && !full;
        auto cancel = stop;
        task((timingOnly ? "检查采样时序 · " : "全量分析 · ") + q(id),
             [=](Result &r) mutable {
                 auto unchanged = [&] {
                     if (!sourceId.isEmpty())
                         valid(workcache::fingerprint(s->path, s->files, s->cancel) == sourceId,
                               "数据源已改变，请重新导入后诊断");
                 };
                 unchanged();
                 auto usable = [&](const Json &value) {
                     return value.value("complete", false) && value.contains("channels") &&
                            value.at("channels").is_array() && !value.at("channels").empty() &&
                            value.contains("events") &&
                            (timingOnly || value.value("scope", "") != "timestamps_only");
                 };
                 if (!refresh && !sourceId.isEmpty()) {
                     if (previous && usable(*previous)) {
                         *result = previous;
                         r.hit = true;
                         return;
                     }
                     auto bytes = directory.read(key);
                     if (!bytes.isEmpty()) {
                         auto doc = Json::parse(bytes.constData(), bytes.constData() + bytes.size(),
                                                nullptr, false);
                         if (doc.is_object() && usable(doc)) {
                             *result = std::make_shared<Json>(std::move(doc));
                             r.hit = true;
                             return;
                         }
                     }
                 }
                 if (all)
                     r.info = analyzeSet(*s, plan, basis, factor, range, variable, nominal,
                                         r.report, index.get(), timingOnly);
                 else {
                     if (basis.empty() && !range.is_null() && !range.contains("row"))
                         range["origin_ns"] = to_string(index->origin);
                     auto j = analyzeChannel(*s, plan, id, basis, factor, range, variable, nominal,
                                             r.report, index.get(), timingOnly);
                     auto list = j.at("events");
                     for (auto &e : j.at("value_events"))
                         list.push_back(e);
                     r.info = {{"events", std::move(list)},
                               {"channels", Json::array({std::move(j)})},
                               {"complete", true}};
                 }
                 r.info["scope"] = timingOnly ? "timestamps_only" : "timestamps_and_payloads";
                 unchanged();
                 checkpoint(s->cancel);
                 *result = std::make_shared<Json>(std::move(r.info));
                 if (!directory.root.isEmpty() && !sourceId.isEmpty()) {
                     auto data = QByteArray::fromStdString((*result)->dump());
                     checkpoint(s->cancel);
                     if (!directory.write(key, data))
                         r.meta = "仅保留本次会话";
                 }
             },
             [=](Result r) {
                 if (*cancel || !(*result))
                     return;
                 if (all) {
                     savedReport = *result;
                     lastDiagnosticOptions = request;
                     lastDiagnosticInterval = selection;
                     reportKey = key;
                 }
                 bool timing = (*result)->value("scope", "") == "timestamps_only";
                 auto label = QString(timing ? "全量时序 · 未分析内容" : "完整分析");
                 if (r.hit)
                     label += " · 已复用";
                 else if (!r.meta.isEmpty())
                     label += " · " + r.meta;
                 else if (!sourceId.isEmpty() && !directory.root.isEmpty())
                     label += " · 已缓存";
                 if (all)
                     reportLabel = label;
#ifdef STUDIO_UI_TEST
                 qInfo() << "REPORT_MS" << clock.elapsed() << "all" << all << "cached" << r.hit
                         << "timing" << timing;
                 lastReportHit = r.hit;
#endif
                 showReport(*result, all);
             });
    }
    void samples() {
        int row = table->currentRow();
        valid(row >= 0 && src->topics[idx(row)].kind == Kind::Image, "请先选择相机");
        auto i = idx(row);
        auto s = src;
        auto plan = current();
        auto range = exportReturn ? draftInterval() : interval();
        QDialog d(this);
        d.setWindowTitle("区间试压");
        auto form = new QFormLayout(&d);
        auto n = new QSpinBox;
        n->setRange(1, int(std::min<size_t>(4096, s->topics[i].rows.size())));
        n->setValue(8);
        auto seed = new QSpinBox;
        seed->setRange(0, INT_MAX);
        seed->setValue(42);
        form->addRow("样本数", n);
        form->addRow("随机种子", seed);
        auto sampling = new skin::Combo;
        sampling->addItems({"场景特征优先，随机补足", "随机抽样"});
        form->addRow("选帧方式", sampling);
        auto perf=new QCheckBox("加测四帧并发、随机读取及内存（至少 4 帧）");
        form->addRow(perf);
        form->addRow(new QLabel("四档使用相同源帧。建议选 5 "
                                "帧以上。\n按帧差、亮度、纹理和残差相对排序。\n帧差与残差仅提示运动"
                                "和噪声，曝光、细节也会影响结果。"));
        panels::acceptButtons(d, form);
        if (!d.exec())
            return;
        bool scenes = sampling->currentIndex() == 0;
        int count = n->value(), random = seed->value();
        bool benchmark=perf->isChecked();
        valid(!benchmark || count>=4, "并发测试至少选择 4 帧");
        task(
            "区间试压 · 四档逐帧验证…",
            [=](Result &r) {
                r.info = sampleCompare(*s, s->topics[i], count, random,
                                       panels::relative(*s, plan, range, analysisIndex.get()), plan.at("channels").at(i),
                                       scenes, r.report, {0,1,2,3}, benchmark);
            },
            [=](Result r) {
                QDialog dlg(this);
                dlg.setWindowTitle("区间试压 · " + QString::number(count) + " 帧");
                dlg.resize(850, 510);
                auto box = new QVBoxLayout(&dlg);
                auto grid = new QTableWidget(4, 12);
                grid->setHorizontalHeaderLabels({"档位", "成功帧", "压后字节", "节省 %",
                                                 "编码校验 P95 ms", "解码 P95 ms",
                                                 "复原 JPEG P95 ms", "像素解码 P95 ms",
                                                 "四帧并发 fps","随机读取 P95 ms","内存解码 P95 ms","进程峰值 MiB"});
                if (!benchmark)
                    for(int n=8;n<12;++n) grid->hideColumn(n);
                else box->addWidget(skin::muted("同一相机最多四帧并发编码与校验，含启动开销。随机读取原文件，压缩帧在内存解码。"));
                grid->setSelectionBehavior(QAbstractItemView::SelectRows);
                grid->setEditTriggers(QAbstractItemView::NoEditTriggers);
                int k = 0;
                for (auto &v : r.info.at("summary")) {
                    grid->setItem(k, 0, new QTableWidgetItem(preset->itemText(k + 1)));
                    int col = 1;
                    for (auto key : {"successful", "bytes", "saving_pct", "encode_verify_ms_p95",
                                     "decode_ms_p95", "jpeg_restore_ms_p95", "pixel_decode_ms_p95",
                                     "four_worker_fps","random_source_fetch_p95_ms","random_memory_decode_p95_ms","process_peak_mib"})
                        grid->setItem(k, col++,
                                      new QTableWidgetItem(
                                          !v.contains(key) ? "—"
                                          : v[key].is_string()
                                              ? q(v[key])
                                              : QString::number(v[key].get<double>(), 'g', 7)));
                    ++k;
                }
                grid->resizeColumnsToContents();
                for (int col = 0; col < grid->columnCount(); ++col)
                    grid->setColumnWidth(col, grid->columnWidth(col) + 24);
                grid->selectRow(0);
                box->addWidget(grid);
                auto frames = new skin::Combo;
                const std::map<string, QString> reasons{
                    {"high_change", "帧差大"}, {"low_change", "帧差小"},    {"dark", "较暗"},
                    {"low_texture", "弱纹理"}, {"high_residual", "高残差"}, {"random", "随机"}};
                for (auto &v : r.info.at("frames"))
                    frames->addItem("源序号   " + q(v.at("ordinal")) + "   ·   " +
                                    reasons.at(v.at("selection").get<string>()));
                box->addWidget(frames);
                auto text = new QPlainTextEdit;
                text->setReadOnly(true);
                box->addWidget(text, 1);
                auto update = [&] {
                    text->setPlainText(pretty(r.info.at("frames").at(frames->currentIndex())));
                };
                connect(frames, &QComboBox::currentIndexChanged, &dlg, update);
                update();
                auto bar = new QHBoxLayout;
                box->addLayout(bar);
                button(bar, "保存 JSON", [&] { panels::saveJson(&dlg, r.info); });
                button(bar, "导出 CSV", [&] {
                    auto path = QFileDialog::getSaveFileName(&dlg, "对比", "", "CSV (*.csv)");
                    if (!path.isEmpty())
                        saveComparison(r.info, pathOf(path));
                });
                button(bar, "查看选中帧", [&] { dlg.accept(); });
                button(bar, "应用到导出", [&] {
                    auto k = grid->currentRow();
                    valid(k >= 0 && r.info.at("summary")[k]["successful"] == count,
                          "此档有不可用帧");
                    applyTrial(k + 1);
                    dlg.reject();
                    if (exportReturn) closeSurface();
                });
                message->setText("区间试压已完成");
                if (dlg.exec()) {
                    ordinal->setValue(std::stoi(
                        r.info.at("frames").at(frames->currentIndex()).at("row").get<string>()));
                    trial();
                }
            });
    }
    void trial() {
        int row = table->currentRow();
        if (row < 0 || !checked(row) || src->topics[idx(row)].kind != Kind::Image) {
            for (int j = 0; j < table->rowCount(); ++j)
                if (checked(j) && src->topics[idx(j)].kind == Kind::Image) {
                    pick(idx(j), 0);
                    row = j;
                    break;
                }
        }
        valid(row >= 0 && checked(row), "未导入相机");
        int i = idx(row);
        auto s = src;
        auto n = ordinal->value();
        valid(s->topics[i].kind == Kind::Image, "请先点选相机");
        task(
            "压缩对比 · 当前帧实测中",
            [=](Result &r) {
                auto &t = s->topics[i];
                auto f = decode(*s, t, n, Json::object());
                auto im = decodeImage(borrow(f.data), f.layout);
                r.info = compare(
                    f, {0, 1, 2, 3}, s->cancel,
                    [&](int d, const Byte *a, size_t stepA, const Byte *b, size_t stepB,
                        const Byte *diff, size_t stepDiff) {
                        auto scaled = [&](const Byte *ptr, size_t stride, QImage::Format fmt) {
                            return QImage(ptr, im.width, im.height, stride, fmt)
                                .scaled(1400, 800, Qt::KeepAspectRatio, Qt::SmoothTransformation)
                                .copy();
                        };
                        if (r.image.isNull())
                            r.image = scaled(a, stepA, QImage::Format_RGB888);
                        r.variants[d] = scaled(b, stepB, QImage::Format_RGB888);
                        r.heat[d] = scaled(diff, stepDiff, QImage::Format_Grayscale8);
                    });
                r.info["row"] = to_string(n);
                r.info["ordinal"] = to_string(s->sbin ? s->sbin->at(t.name, n).ordinal : n);
                auto bounds =
                    std::minmax_element(t.rows.begin(), t.rows.end(),
                                        [](auto &a, auto &b) { return a.record < b.record; });
                if (bounds.first->record < bounds.second->record)
                    r.info["hz"] = double(t.rows.size() - 1) * 1e9 /
                                   double(u64(bounds.second->record) - bounds.first->record);
            },
            [=](Result r) {
                if (floating && floating->objectName() == "exportDraft") {
                    exportReturn = floating;
                    floating = nullptr;
                }
                auto page = surface("压缩对比 · 逐帧 JPEG XL", 1030, 686);
                page->head->setContentsMargins(18, 10, 18, 10);
                page->foot->setContentsMargins(18, 11, 18, 11);
                auto box = page->body;
                box->setContentsMargins(18, 16, 18, 16);
                box->setSpacing(10);
                auto mainRow = new QHBoxLayout;
                mainRow->setSpacing(18);
                box->addLayout(mainRow, 1);
                auto left = new QVBoxLayout;
                mainRow->addLayout(left, 1);
                auto tabsRow = new QHBoxLayout;
                tabsRow->setSpacing(8);
                left->addLayout(tabsRow);
                auto wipe = new skin::Wipe;
                wipe->a = r.image;
                left->addWidget(wipe, 1);
                auto tools = new QHBoxLayout;
                left->addLayout(tools);
                auto heat = button(tools, "差异热力图", [] {});
                heat->setCheckable(true);
                heat->setObjectName("small");
                connect(heat, &QPushButton::toggled, wipe, [=](bool on) {
                    wipe->heat = on;
                    wipe->update();
                });
                tools->addWidget(skin::text("拖动分界线对比原图与解码图", "muted"), 1);
                auto panel = skin::block();
                panel->setFixedWidth(272);
                mainRow->addWidget(panel, 0, Qt::AlignTop);
                auto stats = new QVBoxLayout(panel);
                stats->setContentsMargins(15, 15, 15, 15);
                stats->setSpacing(10);
                auto rowTop = new QHBoxLayout;
                stats->addLayout(rowTop);
                rowTop->addWidget(skin::text("单帧大小", "field"), 1);
                auto savings = skin::text("");
                savings->setStyleSheet("color:#44e5bc");
                rowTop->addWidget(savings);
                auto size = skin::text("");
                size->setStyleSheet("font:bold 25px Consolas;color:#44e5bc;");
                stats->addWidget(size);
                auto bar = new QProgressBar;
                bar->setTextVisible(false);
                bar->setFixedHeight(5);
                bar->setStyleSheet("QProgressBar{background:#354051;border:none;}QProgressBar::"
                                   "chunk{background:#44e5bc;}");
                stats->addWidget(bar);
                QVector<QLabel *> values;
                for (auto key : {"原始大小", "峰值信噪比", "结构相似性", "ORB 特征点",
                                 "内点 / 匹配", "内点率", "编码含验证", "解码", "单路估算"}) {
                    auto line = new QHBoxLayout;
                    stats->addLayout(line);
                    line->addWidget(skin::text(key, "field"), 1);
                    auto v = skin::text("", "time");
                    line->addWidget(v);
                    values << v;
                    if (values.size() == 1 || values.size() == 6)
                        skin::rule(stats);
                }
                auto note = skin::muted("");
                stats->addWidget(note);
                auto header = new QHBoxLayout;
                box->addLayout(header);
                header->setSpacing(8);
                auto camera = new skin::Combo;
                camera->setMaximumWidth(216);
                camera->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
                camera->setMinimumContentsLength(14);
                for (int j = 0; j < table->rowCount(); ++j)
                    if (checked(j) && s->topics[idx(j)].kind == Kind::Image) {
                        camera->addItem(
                            table->item(j, 4)->text() + "   " + table->item(j, 1)->text(), j);
                        if (idx(j) == i)
                            camera->setCurrentIndex(camera->count() - 1);
                    }
                header->addWidget(camera);
                connect(camera, &QComboBox::activated, page, [=](int) {
                    pick(idx(camera->currentData().toInt()), 0);
                    trial();
                });
                auto frame = new QSpinBox;
                frame->setRange(0, int(std::min<u64>(INT_MAX, s->topics[i].rows.size() - 1)));
                frame->setValue(n);
                frame->setPrefix("帧  ");
                header->addWidget(frame);
                button(header, "试压此帧", [=] {
                    ordinal->setValue(frame->value());
                    trial();
                });
                header->addStretch();
                button(header, "区间试压", [=] { samples(); });
                auto grid = new QTableWidget(4, 10, page);
                grid->hide();
                QVector<QPushButton *> choices;
                for (auto title : {"原始帧", "可逆 JXL", "JXL D1", "JXL D2", "JXL D3"}) {
                    auto b = button(tabsRow, title, [] {});
                    b->setCheckable(true);
                    b->setObjectName("small");
                    choices << b;
                }
                tabsRow->addStretch();
                grid->setEditTriggers(QAbstractItemView::NoEditTriggers);
                grid->setHorizontalHeaderLabels({"档位", "字节", "压后比例", "编码含验证 ms",
                                                 "总解码 ms", "PSNR dB", "估计 GB/h", "SSIM",
                                                 "复原 JPEG ms", "像素解码 ms"});
                grid->setSelectionBehavior(QAbstractItemView::SelectRows);
                grid->setSelectionMode(QAbstractItemView::SingleSelection);
                int row = 0;
                for (auto &t : r.info.at("trials")) {
                    auto set = [=](int k, QString v) {
                        grid->setItem(row, k, new QTableWidgetItem(v));
                    };
                    set(0, preset->itemText(row + 1));
                    if (t.contains("bytes")) {
                        set(1, q(t["bytes"]));
                        set(2, QString::number(t["ratio"].get<double>() * 100, 'f', 2) + "%");
                        set(3, QString::number(t["encode_verify_ms"].get<double>(), 'f', 3));
                        set(4, QString::number(t["decode_ms"].get<double>(), 'f', 3));
                        set(5, t["psnr_db"].is_null()
                                   ? "∞"
                                   : QString::number(t["psnr_db"].get<double>(), 'f', 2));
                        set(7, QString::number(t["ssim"].get<double>(), 'f', 5));
                        set(8, t.contains("jpeg_restore_ms")
                                   ? QString::number(t["jpeg_restore_ms"].get<double>(), 'f', 3)
                                   : "—");
                        set(9, QString::number(t["pixel_decode_ms"].get<double>(), 'f', 3));
                        double size = std::stoull(t["bytes"].get<string>());
                        if (!row)
                            size = std::min(
                                size, double(std::stoull(r.info["source_bytes"].get<string>())));
                        set(6, r.info.contains("hz")
                                   ? QString::number((size + 112) * r.info["hz"].get<double>() *
                                                         3600 / 1e9,
                                                     'f', 4)
                                   : "—");
                    } else
                        set(1, q(t.at("unavailable")));
                    ++row;
                }
                auto updatePreview = [=] {
                    int k = grid->currentRow();
                    if (k < 0)
                        return;
                    bool raw = wipe->raw;
                    for (int i = 0; i < choices.size(); ++i)
                        choices[i]->setChecked(i == (raw ? 0 : k + 1));
                    wipe->label = choices[raw ? 0 : k + 1]->text();
                    wipe->b = raw ? r.image : r.variants[k];
                    wipe->diff = r.heat[k];
                    wipe->update();
                    heat->setEnabled(!raw && !wipe->b.isNull());
                    if (!heat->isEnabled())
                        heat->setChecked(false);
                    for (auto v : values)
                        v->setText("—");
                    double original = q(r.info.at("source_bytes")).toDouble();
                    auto kb = [](double x) { return QString::number(x / 1000, 'f', 1) + " KB"; };
                    values[0]->setText(kb(original));
                    auto &item = r.info.at("trials").at(k);
                    if (!raw && !item.contains("bytes")) {
                        size->setText("不可用");
                        savings->clear();
                        bar->setValue(0);
                        note->setText(q(item.value("unavailable", "不可用")));
                        return;
                    }
                    double bytes = raw ? original : q(item.at("bytes")).toDouble();
                    double ratio = bytes / std::max(1., original);
                    savings->setText(QString(ratio > 1 ? "增大 %1%" : "节省 %1%")
                                         .arg(std::abs(1 - ratio) * 100, 0, 'f', 1));
                    size->setText(kb(bytes));
                    bar->setValue(qRound(std::clamp(ratio, 0., 1.) * 100));
                    note->setText(raw ? "原始帧"
                                  : k ? "有损 · 需用现场序列验证跟踪精度"
                                      : "可逆 · 写入时保留较小的无损负载");
                    if (raw)
                        return;
                    auto val = [=](int col) { return grid->item(k, col)->text(); };
                    auto &orb = item.at("orb");
                    int hits = orb.at("inliers").get<int>(), matches = orb.at("matches").get<int>();
                    values[1]->setText(val(5) + " dB");
                    values[2]->setText(val(7));
                    values[3]->setText(QString::number(orb.at("decoded").get<int>()));
                    values[4]->setText(QString("%1 / %2").arg(hits).arg(matches));
                    if (matches)
                        values[5]->setText(QString::number(hits * 100. / matches, 'f', 2) + "%");
                    values[6]->setText(val(3) + " ms");
                    values[7]->setText(val(4) + " ms");
                    values[8]->setText(val(6) + " GB/h");
                };
                connect(grid, &QTableWidget::itemSelectionChanged, page, updatePreview);
                for (int j = 0; j < choices.size(); ++j)
                    connect(choices[j], &QPushButton::clicked, page, [=] {
                        wipe->raw = !j;
                        if (j)
                            grid->selectRow(j - 1);
                        updatePreview();
                    });
                grid->selectRow(2);
                updatePreview();
                box->addWidget(skin::muted(
                    "ORB 使用双向匹配。编码与解码耗时为本机单次测量，单帧结果仅用于筛选参数。"));
                for (int dir : {-1, 1})
                    button(header, dir < 0 ? "上一帧" : "下一帧", [=] {
                        if (n + dir >= 0 && u64(n + dir) < s->topics[i].rows.size()) {
                            ordinal->setValue(n + dir);
                            trial();
                        }
                    });
                for (bool raw : {true, false})
                    button(tools, raw ? "保存原帧" : "保存 JXL", [=] {
                        int d = raw ? -1 : grid->currentRow();
                        valid(raw || (d >= 0 && r.info.at("trials")[d].contains("bytes")),
                              "此档不可用");
                        auto file = QFileDialog::getSaveFileName(page, "保存帧", "",
                                                                 raw ? "*" : "JPEG XL (*.jxl)");
                        if (file.isEmpty())
                            return;

                        task(
                            "保存图像…",
                            [=](Result &) { saveVariant(*s, s->topics[i], n, d, pathOf(file)); },
                            [=](Result) { message->setText("已保存 " + file); });
                    });
                page->foot->addStretch();
                button(page->foot, "保存对比表", [=] {
                    auto file = QFileDialog::getSaveFileName(page, "保存对比", "", "CSV (*.csv)");
                    if (!file.isEmpty())
                        saveComparison(r.info, pathOf(file));
                });
                button(page->foot, "保存 JSON", [=] {
                    auto path =
                        QFileDialog::getSaveFileName(page, "保存试压结果", "", "JSON (*.json)");
                    if (path.isEmpty())
                        return;
                    QFile file(path);
                    auto data = pretty(r.info).toUtf8();
                    require(file.open(QIODevice::WriteOnly | QIODevice::NewOnly) &&
                                file.write(data) == data.size() && file.flush(),
                            "试压报告写入失败");
                });
                button(page->foot, exportReturn ? "返回导出" : "容量估算", [this] {
                    if (exportReturn) closeSurface();
                    else budget(false);
                });
                button(page->foot, "取消", [this] { closeSurface(); });
                auto applyPreset = button(page->foot, "应用到导出", [=] {
                    auto k = grid->currentRow();
                    if (wipe->raw || (k >= 0 && r.info["trials"][k].contains("bytes"))) {
                        int chosen = wipe->raw ? 0 : k + 1;
                        applyTrial(chosen);
                        closeSurface();
                        message->setText("已应用到导出    ·    " + preset->itemText(chosen));
                    }
                });
                applyPreset->setEnabled(!s->sbin);
                applyPreset->setObjectName("export");
                message->setText("单帧实测   ·   左右拖动分界查看差异");
#ifdef STUDIO_UI_TEST
                QTimer::singleShot(110, page, [=] {
                    grid->selectRow(2);
                    if (shade->current() != page || !wipe->isVisible() || wipe->b.isNull() ||
                        wipe->diff.isNull()) {
                        error("missing comparison");
                        return;
                    }
                    grab().save(testDir + "/compare.png");
                    heat->click();
                    if (!wipe->heat) {
                        error("heatmap unavailable");
                        return;
                    }
                    heat->click();
                    if (qEnvironmentVariableIsSet("STUDIO_TEST_DRAFT")) {
                        if (!exportReturn || ++draftStep > 2) { error("missing export draft"); return; }
                        if (draftStep == 1) page->closeButton->click();
                        else {
                            grid->selectRow(0);
                            applyPreset->click();
                        }
                        checkDraft();
                        return;
                    }
                    if (qEnvironmentVariableIsSet("STUDIO_TEST_ARCHIVE")) {
                        grid->selectRow(0);
                        applyPreset->click();
                        if (preset->currentIndex() != 1) {
                            error("trial apply");
                            return;
                        }
                        start->setText("500000000");
                        end->setText("1000000000");
                        budget(true);
                    } else
                        write(testDir + "/desktop.sbin");
                });
#endif
            });
    }
    Json receipt;
    QString receiptPath;
    QPushButton *showReceipt = nullptr;
    void completeWrite(const Json &info, const QString &path) {
        receiptPath = QFileInfo(path).absoluteFilePath();
        receipt = info;
#ifdef STUDIO_UI_TEST
        if (viewOnly && (qEnvironmentVariableIsSet("STUDIO_IMU_AXES") ||
                         qEnvironmentVariableIsSet("STUDIO_LIVOX_TIME"))) {
            QFile result(testDir + (qEnvironmentVariableIsSet("STUDIO_LIVOX_TIME") ?
                                        "/livox.json" : "/axes.json"));
            require(result.open(QIODevice::WriteOnly), "IMU receipt");
            result.write(QByteArray::fromStdString(info.dump()));
            QCoreApplication::exit(0);
            return;
        }
#endif
        bool recorded=remember(3,receiptPath,info);
        details->setPlainText(pretty(info));
        auto bytes = std::stoull(info.at("bytes").get<string>());
        auto summary = QString("校验通过   ·   %1 条   ·   %2   ·   %3 秒   ·   %4")
                           .arg(q(info.at("written")))
                           .arg(QLocale().formattedDataSize(bytes))
                           .arg(info.at("elapsed_ms").get<double>() / 1000., 0, 'f', 2)
                           .arg(q(info.at("output")));
        for (const auto &c : info.at("channels"))
            if (c.contains("livox_time") && c.at("livox_time").at("effective_scan_mismatch") != 0)
                summary += "  ·  " + q(c.at("id")) + " 逐点基准与帧时间偏差超过 1 s，请查看报告";
        if (!recorded) summary+="    ·    历史记录保存失败";
        message->setText(summary);
        message->setToolTip(summary);
        showReceipt->show();
    }
    void receiptDialog() {
        QDialog dlg(this);
        dlg.setWindowTitle("上次成功导出");
        dlg.resize(1040, 410);
        auto box = new QVBoxLayout(&dlg);
        auto title = new QLabel(q(receipt.at("output")));
        title->setToolTip(QDir::toNativeSeparators(receiptPath));
        title->setWordWrap(true);
        title->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        title->setTextFormat(Qt::PlainText);
        title->setObjectName("section");
        title->setTextInteractionFlags(Qt::TextSelectableByMouse);
        box->addWidget(title);
        auto elapsed = receipt.at("elapsed_ms").get<double>() / 1000.;
        auto bytes = std::stoull(receipt.at("bytes").get<string>());
        auto subtitle = QString("%1 条    ·    %2 字节    ·    %3 秒")
                            .arg(q(receipt.at("written")))
                            .arg(bytes)
                            .arg(elapsed, 0, 'f', 2);
        if (elapsed > 0)
            subtitle += QString("    ·    %1 MiB/s").arg(bytes / 1048576. / elapsed, 0, 'f', 2);
        box->addWidget(new QLabel(subtitle));
        auto &channels = receipt.at("channels");
        QStringList timing;
        auto table = new QTableWidget(int(channels.size()), 10);
        table->setHorizontalHeaderLabels({"通道", "输入", "写入", "过滤", "压缩帧", "处理方式",
                                          "原负载 B", "存储 B", "起始 ns", "结束 ns"});
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table->setSelectionBehavior(QAbstractItemView::SelectRows);
        int row = 0;
        for (auto &channel : channels) {
            int col = 0;
            for (auto key : {"id", "input", "written", "filtered", "compressed", "mode",
                             "payload_before", "payload_after", "first_ns", "last_ns"}) {
                QString value;
                if (string(key) == "mode") {
                    auto reason = channel.value("fallback", "");
                    value = channel.contains("imu_transform")          ? "前右下 → 前左上"
                            : receipt.contains("mode")                  ? "原负载裁剪"
                            : channel.value("lossy", false)           ? "有损 JXL"
                            : !reason.empty()                         ? "保留原帧 · " + q(reason)
                            : channel.value("compressed", "0") == "0" ? "原样"
                                                                      : "无损";
                    if (channel.contains("livox_time")) {
                        const auto &check = channel.at("livox_time");
                        value += " · " + livoxLabel(check.at("basis") == "header" ?
                                                     LivoxBasis::Header : LivoxBasis::Original);
                        timing << QString("%1 · 检查 %2 帧，原始 timebase 与 Header 超差 %3 帧，"
                                          "Header 无效 %4 帧，所选基准与帧时间超差 %5 帧")
                                      .arg(q(channel.at("id")))
                                      .arg(check.at("checked").get<u64>())
                                      .arg(check.at("timebase_header_mismatch").get<u64>())
                                      .arg(check.at("invalid_header").get<u64>())
                                      .arg(check.at("effective_scan_mismatch").get<u64>());
                    }
                } else
                    value =
                        channel.contains(key) && channel[key].is_string() ? q(channel[key]) : "—";
                auto item = new QTableWidgetItem(value);
                item->setToolTip(value);
                if (col == 5 && channel.value("lossy", false))
                    item->setForeground(QColor("#ffb660"));
                table->setItem(row, col++, item);
            }
            ++row;
        }
        table->resizeColumnsToContents();
        for (int col = 0; col < table->columnCount(); ++col)
            table->setColumnWidth(col, std::min(330, table->columnWidth(col) + 28));
        table->horizontalHeader()->setStretchLastSection(true);
        box->addWidget(table);
        if (!timing.isEmpty())
            box->addWidget(skin::muted("Livox 逐点时间（超差阈值 1 s）\n" + timing.join("\n")));
        auto note =
            new QLabel("负载字节不含文件头和索引。原负载裁剪会保留源文件已有的压缩和损失。");
        note->setWordWrap(true);
        box->addWidget(note);
        auto bar = new QHBoxLayout;
        box->addLayout(bar);
        bar->addStretch();
        button(bar, "复制输出路径", [this] {
            QApplication::clipboard()->setText(QDir::toNativeSeparators(receiptPath));
        });
        button(bar, "保存 JSON", [&] { panels::saveJson(&dlg, receipt); });
        button(bar, "关闭", [&] { dlg.accept(); });
#ifdef STUDIO_UI_TEST
        QTimer::singleShot(120, &dlg, [&] {
            dlg.grab().save(testDir + "/receipt.png");
            dlg.accept();
        });
#endif
        dlg.exec();
    }
    void write(QString file, Json selection = nullptr, Json bounds = nullptr,
               std::set<string> frdToFlu = {}, LivoxBases livox = {}) {
        if (file.isEmpty())
            return;
        auto s = src;
        auto m = current();
        Json ids = Json::array();
        for (auto &c : m["channels"])
            if (c["enabled"])
                ids.push_back(c["id"]);
        Json range = nullptr;
        if (!start->text().isEmpty() || !end->text().isEmpty()) {
            range = {{"mode", "relative_ns"},
                     {"start", start->text().isEmpty() ? "0" : start->text().toStdString()}};
            if (!end->text().isEmpty())
                range["end_exclusive"] = end->text().toStdString();
        }
        if (!selection.is_null()) {
            ids = selection;
            range = bounds;
        }
        if (s->sbin) {
            task(
                frdToFlu.empty() ? "按存储负载裁剪…" : "裁剪并转换 IMU 坐标系…",
                [=](Result &r) {
                    r.info = clip(*s->sbin, pathOf(file), ids.get<vector<string>>(), range,
                                  s->cancel, r.report, {}, frdToFlu, livox);
                },
                [=](Result r) { completeWrite(r.info, file); });
            return;
        }
        int k = preset->currentIndex();
        if (k >= 2 && QMessageBox::question(this, "确认有损",
                                            "将按 " + preset->currentText() +
                                                " 重编码已选相机。无法恢复原像素，继续？",
                                            QMessageBox::Yes | QMessageBox::No,
                                            QMessageBox::No) != QMessageBox::Yes)
            return;
        auto policy = this->policy();
        auto index = s == committed ? analysisIndex : nullptr;
        auto sourceId = s == committed ? identity : QByteArray();
        task(
            "转换中  ·  " + preset->currentText() + "，写入并校验",
            [=](Result &r) {
                if (!sourceId.isEmpty())
                    valid(workcache::fingerprint(s->path, s->files, s->cancel) == sourceId,
                          "数据源已改变，请重新导入后导出");
                r.info = convert(*s,
                                 {{"version", 1},
                                  {"format", "slambin.v1.2"},
                                  {"channels", ids},
                                  {"compression", policy}},
                                 pathOf(file), m, range, r.report, frdToFlu, index.get(), livox);
            },
            [=](Result r) {
                completeWrite(r.info, file);
#ifdef STUDIO_UI_TEST
                if (viewOnly && (qEnvironmentVariableIsSet("STUDIO_IMU_AXES") ||
                                 qEnvironmentVariableIsSet("STUDIO_LIVOX_TIME")))
                    return;
                grab().save(testDir + "/export.png");
                showReceipt->click();
                QCoreApplication::exit(
                    r.info["written"] ==
                            (qEnvironmentVariableIsSet("STUDIO_TEST_DRAFT") ? "107" :
                             qEnvironmentVariableIsSet("STUDIO_TEST_ARCHIVE") ? "127" : "517")
                        ? 0
                        : 1);
#endif
            });
    }
#ifdef STUDIO_UI_TEST
    void test() {
        require(table->rowCount() == 6, "topic count");
        require(shade->current() == mapSheet && shade->isVisible() && mapSheet->width() == 660 &&
                    table->isColumnHidden(3) && table->isColumnHidden(5) &&
                    table->isColumnHidden(6),
                "mapping geometry");
        require(mapSheet->geometry().center().manhattanLength() > 0 &&
                    (mapSheet->geometry().center() - rect().center()).manhattanLength() <= 2,
                "mapping center");
        auto more = mapSheet->findChild<QPushButton *>("flat");
        require(more, "advanced option");
        more->click();
        require(!table->isColumnHidden(3) && !table->isColumnHidden(6) && mapSheet->width() > 660,
                "expanded mapping");
        more->click();
        select(0);
        search->setText("Imu");
        select(1);
        require(validate(*src, current())["channels"].size() == 1, "filtered select");
        select(2);
        require(!finish->isEnabled(), "filtered invert");
        search->clear();
        select(1);
        require(validate(*src, current())["channels"].size() == 5, "selection");
        table->item(0, 4)->setText("dup");
        table->item(1, 4)->setText("DUP");
        require(!finish->isEnabled(), "alias conflict");
        require(grab().save(testDir + "/conflict.png"), "conflict capture");
        populate();
        table->selectRow(0);
        require(grab().save(testDir + "/import.png"), "screenshot");
        loadMap("examples/mapping.yaml");
    }
#endif
    void keyPressEvent(QKeyEvent *e) override {
        if (e->key() == Qt::Key_Escape && shade->isVisible()) {
            closeSurface();
            return;
        }
        if (shade->isVisible() && shade->current() != mapSheet)
            return QWidget::keyPressEvent(e);
        if (!src || busy || qobject_cast<QLineEdit *>(focusWidget()) ||
            qobject_cast<QAbstractSpinBox *>(focusWidget()))
            return QWidget::keyPressEvent(e);
        if (!shade->isVisible() && deck->currentWidget() == view) {
            view->handle(e);
            return;
        }
        if (shade->current() != mapSheet)
            return QWidget::keyPressEvent(e);
        switch (e->key()) {
        case Qt::Key_Space:
            togglePlay();
            break;
        case Qt::Key_Left:
            advance(ordinal->value() - 1);
            break;
        case Qt::Key_Right:
            advance(ordinal->value() + 1);
            break;
        case Qt::Key_Home:
            advance(0);
            break;
        case Qt::Key_End:
            advance(ordinal->maximum());
            break;
        default:
            QWidget::keyPressEvent(e);
        }
    }
    void closeEvent(QCloseEvent *ev) override {
        if (busy) {
            *stop = true;
            ev->ignore();
        } else
            ev->accept();
    }
    void dragEnterEvent(QDragEnterEvent *e) override {
        if (!busy && e->mimeData()->hasUrls())
            e->acceptProposedAction();
    }
    void dropEvent(QDropEvent *e) override {
        if (!busy && !e->mimeData()->urls().empty()) {
            if (shade->isVisible())
                closeSurface();
            open(e->mimeData()->urls().first().toLocalFile());
        }
    }

  public:
    Studio() {
        setAcceptDrops(true);
#ifdef STUDIO_UI_TEST
        store.root = qEnvironmentVariable("STUDIO_TEST_CACHE");
#else
        auto base = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
        if (!base.isEmpty())
            store.root = base + "/SensorStudio/v3";
#endif
        setWindowTitle("SensorStudio  /  传感器数据工作台");
        resize(1366, 768);
        setObjectName("studio");
        setWindowTitle("SensorStudio   ·   多传感器数据工作台");
        controls->setObjectName("header");
        setStyleSheet(skin::css());
        mainLayout->setContentsMargins(0, 0, 0, 0);
        mainLayout->setSpacing(7);
        deck->setContentsMargins(9, 0, 9, 0);
        controls->setFixedHeight(54);
        auto top = new QHBoxLayout(controls);
        top->setContentsMargins(19, 0, 15, 0);
        top->setSpacing(10);
        auto brand = new QWidget;
        auto brandLayout = new QHBoxLayout(brand);
        brandLayout->setContentsMargins(0, 0, 0, 0);
        brandLayout->setSpacing(10);
        auto mark = new QLabel;
        mark->setPixmap(skin::symbol("brand", QColor("#44e5bc")).pixmap(32, 32));
        brandLayout->addWidget(mark);
        auto logo = skin::text("SensorStudio", "brand");
        brandLayout->addWidget(logo);
        brandLayout->addStretch();
        top->addWidget(brand);
        auto nav = new QWidget;
        auto pages = new QHBoxLayout(nav);
        pages->setContentsMargins(0, 0, 0, 0);
        top->addWidget(nav);
        pages->setSpacing(7);
        tabs << button(pages, "数据浏览", [=] { home(); })
             << button(pages, "原始数据分析", [=] { diagnostics(); });
        badge = button(pages, "数据诊断", [=] { diagnostics(true); });
        tabs << badge << button(pages, "格式转换", [=] { single(); })
             << button(pages, "压缩对比", [=] { trial(); });
        int key = 0;
        for (auto b : tabs) {
            b->setObjectName("tab");
            b->setCheckable(true);
            connect(b, &QPushButton::clicked, this,
                    [this, b] { b->setChecked(b == tabs.value(activeTab)); });
            b->setIcon(
                skin::symbol(QStringList{"view", "chart", "pulse", "swap", "compare"}[key++]));
            b->setEnabled(false);
        }
        jobsMenu = new QMenu(this);
        for (int i = 0; i < 3; ++i)
            jobsMenu->addAction(QStringList{"批量转换", "断点续作", "合并 SlamBin"}[i], this,
                                [this, i] { jobs(i); });
        jobsMenu->addAction("任务记录",this,[this]{history();});
        jobsMenu->addAction("ROS 回写", this, [this] {
            if (view)
                native();
        });
        top->addStretch();
        auto importButton = button(top, "导入数据", [this] { importChooser(); });
        importButton->setObjectName("mainButton");
        importButton->setIcon(skin::symbol("import", QColor("#e8edf4")));
        importButton->setIconSize(QSize(18, 18));
        importButton->setFixedSize(108, 34);
        exportBtn = button(top, "导出数据", [=] { budget(true); });
        exportBtn->setObjectName("export");
        exportBtn->setIcon(skin::symbol("export", QColor("#072e26")));
        exportBtn->setEnabled(false);
        auto help = button(top, "", [=] {
            QMessageBox::information(
                this, "SensorStudio",
                "从右上角导入或拖入文件。勾选通道，确认时刻来源和字段映射。\n数据浏览中双击面板放大"
                "，I / O "
                "选择起止，左闭右开。\n原始数据分析针对当前通道，数据诊断汇总已启用的通道。\n格式转"
                "换提取当前流，导出 .sbin 可再选子集。\n任务菜单读取 JSON 清单。ROS 回写需 rosbags "
                "0.11.3。");
        });
        help->setIcon(skin::symbol("help"));
        help->setToolTip("帮助");
        controls->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        exportBtn->setFixedSize(108, 34);
        exportBtn->setIconSize(QSize(18, 18));
        help->setObjectName("tool");
        help->setFixedSize(34, 34);
        compactHeader = [=](bool compact) {
            bool tight = width() <= 1050;
            mainLayout->setSpacing(height() > 870 ? 8 : 6);
            controls->setFixedHeight(activeTab == 1 || height() > 870 ? 60 : 53);
            top->setContentsMargins(compact ? 10 : 19, 0, compact ? 8 : 15, 0);
            top->setSpacing(compact ? 5 : 10);
            brand->setFixedWidth(compact ? 174 : std::clamp(int(width() * .18), 228, 300) - 18);
            pages->setSpacing(compact ? 1 : 7);
            for (int i = 0; i < tabs.size(); ++i) {
                auto b = tabs[i];
                b->setIconSize(tight ? QSize(0, 0) : QSize(18, 18));
                b->setFixedHeight(controls->height() - 1);
                b->setStyleSheet(QString("QPushButton#tab{padding:0 %1px;}")
                                     .arg(tight     ? 5
                                          : compact ? 8
                                                    : 19));
            }
            for (auto b : {importButton, exportBtn})
                b->setFixedWidth(tight ? 92 : 108);
        };
        compactHeader(width() < 1190);
        mainLayout->addWidget(controls);
        empty = new QLabel(
            "拖入 Bag 或选择右上角「导入数据」<br><br>支持 ROS、SlamBin、IMU、图像序列和点云文件");
        empty->setText(
            empty->text() +
            "<br><br><a style='color:#44e5bc' href='trial'>打开随包示例 · trial.bag</a>");
        connect(empty, &QLabel::linkActivated, this, [this] {
            QDir dir(QCoreApplication::applicationDirPath());
            for (auto rel : {"../fixtures/trial.bag", "../../../fixtures/trial.bag",
                             "../../../../fixtures/trial.bag"})
                if (QFile::exists(dir.filePath(rel))) {
                    open(dir.absoluteFilePath(rel), true);
                    return;
                }
            error("未发现随包示例");
        });
        empty->setAlignment(Qt::AlignCenter);
        deck->addWidget(empty);
        mainLayout->addWidget(deck, 1);
        mapSheet = new skin::Sheet("通道映射", 660, 766);
        mapSheet->setParent(shade);
        mapSheet->hide();
        connect(mapSheet->closeButton, &QPushButton::clicked, this, [this] { closeSurface(); });
        workspace->setParent(mapSheet);
        auto body = mapSheet->body;
        body->setSpacing(14);
        auto kinds = new QHBoxLayout;
        kinds->setSpacing(6);
        body->addLayout(kinds);
        for (auto name :
             QStringList{"ROS 1 Bag", "ROS 2 Bag", "图像序列", "IMU 文本", "点云文件"}) {
            int type = inputTabs.size();
            auto b = button(kinds, name, [this, type] {
                auto file = selectInput(type);
                if (file.isEmpty()) {
                    syncInputType();
                    return;
                }
                closeSurface();
                open(file);
            });
            b->setCheckable(true);
            inputTabs << b;
        }
        kinds->addStretch();
        auto target = button(body, "", [this] {
            auto file = selectInput(importType);
            if (!file.isEmpty()) {
                closeSurface();
                open(file);
            }
        });
        target->setObjectName("drop");
        auto labels = new QVBoxLayout(target);
        labels->setSpacing(8);
        labels->setAlignment(Qt::AlignVCenter);
        labels->addWidget(skin::icon("import", QColor("#44e5bc")), 0, Qt::AlignCenter);
        labels->addWidget(skin::text("选择文件或拖放到此处"), 0, Qt::AlignCenter);
        title->setAlignment(Qt::AlignCenter);
        title->setObjectName("muted");
        labels->addWidget(title, 0, Qt::AlignCenter);
        for (auto child : target->findChildren<QLabel *>())
            child->setAttribute(Qt::WA_TransparentForMouseEvents);
        auto advanced = new QWidget;
        advanced->hide();
        auto tools = new QHBoxLayout(advanced);
        tools->setContentsMargins(0, 0, 0, 0);
        tools->setSpacing(8);
        auto options = button(tools, "映射模板", [this] {});
        auto templates = new QMenu(options);
        options->setMenu(templates);
        templates->addAction("载入模板", this, [this] {
            loadMap(QFileDialog::getOpenFileName(this, "载入映射", "", "YAML (*.yaml *.yml)"));
        });
        templates->addAction("保存模板", this, [this] { save(); });
        templates->addAction("更换文件", this, [this] {
            closeSurface();
            importChooser();
        });
        auto actions = new QHBoxLayout;
        body->addLayout(actions);
        actions->addWidget(skin::text("通道映射预览", "section"));
        count->setObjectName("badge");
        actions->addStretch();
        actions->addWidget(count);
        body->addWidget(advanced);
        search->setPlaceholderText("搜索话题或类型");
        tools->addWidget(search, 1);
        connect(search, &QLineEdit::textChanged, this, [this] { filter(); });
        for (int op : {1, 0, 2})
            button(tools, QStringList{"清空", "全选", "反选"}[op], [this, op] {
                select(op);
            })->setObjectName("small");
        table->setObjectName("topics");
        table->setItemDelegate(new skin::TopicStyle(table));
        table->setHorizontalHeaderLabels(
            {"启用", "输入源", "类型", "数量", "输出名称", "时刻", "状态"});
        table->setShowGrid(false);
        table->setWordWrap(false);
        table->setEditTriggers(QAbstractItemView::DoubleClicked |
                               QAbstractItemView::EditKeyPressed |
                               QAbstractItemView::SelectedClicked);
        table->setSelectionBehavior(QAbstractItemView::SelectRows);
        table->setSelectionMode(QAbstractItemView::SingleSelection);
        table->verticalHeader()->hide();
        table->verticalHeader()->setDefaultSectionSize(49);
        table->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        table->horizontalHeader()->setFixedHeight(38);
        table->setColumnWidth(0, 57);
        table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
        table->setColumnWidth(2, 142);
        table->setColumnWidth(4, 129);
        table->setColumnWidth(6, 132);
        table->setColumnHidden(3, true);
        table->setColumnHidden(5, true);
        table->setColumnHidden(6, true);
        table->setMinimumHeight(186);
        body->addWidget(table, 1);
        auto copy = new QShortcut(QKeySequence::Copy, table);
        connect(copy, &QShortcut::activated, this, [this] {
            if (auto item = table->currentItem())
                QApplication::clipboard()->setText(
                    item->column() == 2 ? q(src->topics[idx(item->row())].original) : item->text());
        });
        connect(table, &QTableWidget::itemChanged, this, [this] { status(); });
        connect(table, &QTableWidget::currentCellChanged, this, [this] { syncTopic(); });
        connect(table, &QTableWidget::cellClicked, this, [this](int, int col) {
            if (col == 1 || col == 2 || col == 3) {
                ordinal->setValue(0);
                showRow();
            }
        });
        auto settingsRow = new QHBoxLayout;
        body->addLayout(settingsRow);
        clockChoice = new skin::Combo;
        skin::field(settingsRow, "时间来源", clockChoice);
        connect(clockChoice, &QComboBox::activated, this, [this](int i) {
            if (auto combo = qobject_cast<QComboBox *>(table->cellWidget(table->currentRow(), 5)))
                combo->setCurrentIndex(i);
        });
        auto links = new QHBoxLayout;
        settingsRow->setSpacing(12);
        auto unit = new skin::Combo;
        unit->addItem("自动识别");
        unit->setToolTip("读取消息或源文件定义。字段单位可在字段映射中确认。");
        skin::field(settingsRow, "时间单位", unit);
        connect(unit, &QComboBox::activated, this, [this](int) { fields(); });
        mapSheet->foot->addLayout(links);
        links->setSpacing(6);
        button(links, "字段映射", [this] { fields(); });
        button(links, "预览", [this] { showRow(true); });
        button(links, "查点", [this] { point(); });
        summaryRow = skin::text("", "field");
        summaryRow->setWordWrap(true);
        body->addWidget(summaryRow);
        auto extra = new QWidget;
        extra->setVisible(false);
        auto detailBar = new QHBoxLayout(extra);
        detailBar->setContentsMargins(0, 0, 0, 0);
        detailBar->addWidget(skin::text("源序号"));
        detailBar->addWidget(ordinal);
        auto navigation = detailBar;
        body->addWidget(image);
        image->setMaximumHeight(154);
        image->hide();
        details->setParent(workspace);
        details->setReadOnly(true);
        image->setAlignment(Qt::AlignCenter);
        workspace->hide();
#ifndef STUDIO_UI_TEST
        QSettings settings("SensorStudio", "Workbench");
        restoreGeometry(settings.value("geometry").toByteArray());
        connect(qApp, &QCoreApplication::aboutToQuit, this, [this] {
            QSettings prefs("SensorStudio", "Workbench");
            prefs.setValue("geometry", saveGeometry());
        });
#endif
        play = button(navigation, "播放", [=] { togglePlay(); });
        timer->setInterval(100);
        connect(timer, &QTimer::timeout, this, [=] {
            if (!busy) {
                if (ordinal->value() == ordinal->maximum())
                    togglePlay();
                else
                    advance(ordinal->value() + 1);
            }
        });
        button(navigation, "上一帧", [=] { advance(ordinal->value() - 1); });
        button(navigation, "下一帧", [=] { advance(ordinal->value() + 1); });
        navigation->addWidget(track, 1);
        connect(track, &QSlider::sliderReleased, this, [=] { advance(track->value()); });
        connect(track, &QSlider::actionTriggered, this, [=](int a) {
            if (a != QAbstractSlider::SliderMove)
                advance(track->sliderPosition());
        });
        visible->setChecked(true);
        navigation->addWidget(visible);
        connect(visible, &QCheckBox::toggled, image, &QLabel::setVisible);
        body->addWidget(extra);
        auto more = button(mapSheet->foot, "更多设置", [=] {
            bool on = extra->isHidden();
            extra->setVisible(on);
            advanced->setVisible(on);
            image->setVisible(on && visible->isChecked() && !image->pixmap().isNull());
            if (!on)
                search->clear();
            table->setColumnHidden(3, !on);
            table->setColumnHidden(6, !on);
            mapSheet->ideal.setWidth(on ? 940 : 660);
            shade->showSheet(mapSheet);
        });
        more->setObjectName("flat");
        mapSheet->foot->addStretch();
        button(mapSheet->foot, "取消", [this] { closeSurface(); });
        finish->setObjectName("export");
        mapSheet->foot->addWidget(finish);
        connect(finish, &QPushButton::clicked, this, [this] { browse(); });
        connect(shade->stop, &QPushButton::clicked, this, [this] {
            *stop = true;
            shade->notice("正在取消…");
        });

        auto range = new QHBoxLayout(toolsRow);
        range->setContentsMargins(10, 0, 10, 0);
        button(range, "ROS 回写", [=] { native(); });
        button(range, "容量估算", [=] { budget(false); });
        button(range, "清除选区", [=] {
            if (view)
                view->resetRange();
        });

        preset->addItems({"原样保留", "无损归档", "均衡 D1", "均衡 D2", "极限 D3"});
#ifndef STUDIO_UI_TEST
        preset->setCurrentIndex(1);
#endif
        range->addWidget(preset);
        range->addWidget(new QLabel("相对范围 [起点, 终点)   ns"));
        start->setPlaceholderText("起点 · 默认 0");
        end->setPlaceholderText("终点 · 默认至末尾");
        range->addWidget(start);
        range->addWidget(end);
        for (auto e : {start, end})
            connect(e, &QLineEdit::textChanged, this, [this] { clearBadge(); });
        auto sync = [this] {
            if (view)
                view->syncRange(start->text(), end->text());
        };
        for (auto e : {start, end})
            connect(e, &QLineEdit::editingFinished, this, sync);

        mainLayout->addWidget(toolsRow);
        toolsRow->hide();
        auto status = new QFrame;
        status->setObjectName("footer");
        status->setFixedHeight(25);
        auto bar = new QHBoxLayout(status);
        bar->setContentsMargins(14, 0, 14, 0);
        bar->setSpacing(12);
        bar->addWidget(skin::icon("ok", QColor("#44e5bc")));
        auto state = skin::text("就绪");
        state->setStyleSheet("color:#44e5bc;font-size:12px;");
        bar->addWidget(state);
        bar->addSpacing(12);
        message->setObjectName("muted");
        message->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        bar->addWidget(message, 1);
        activity->setRange(0, 0);
        activity->setMaximumWidth(135);
        activity->setFixedHeight(5);
        activity->hide();
        showReceipt = button(bar, "上次导出报告", [this] { receiptDialog(); });
        showReceipt->hide();
        bar->addWidget(activity);
        bar->addWidget(cancel);
        auto shortcut = button(bar, "快捷键", [help] { help->click(); });
        shortcut->setObjectName("flat");
        shortcut->setFixedHeight(24);
        bar->addWidget(skin::text("SensorStudio   ·   SlamBin 1.2", "muted"));
        mainLayout->addWidget(status);
        cancel->hide();
        connect(cancel, &QPushButton::clicked, this, [=] { *stop = true; });
        auto a = QCoreApplication::arguments();
#ifdef STUDIO_UI_TEST
        auto requested = qEnvironmentVariable("STUDIO_TEST_SIZE").split('x');
        if (requested.size() == 2)
            resize(requested[0].toInt(), requested[1].toInt());
        if (a.size() == 4 && (a[1] == "--test" || a[1] == "--view")) {
            loading.start();
            viewOnly = a[1] == "--view";
            testDir = a[3];
            QTimer::singleShot(0, this, [=] {
                if (qEnvironmentVariableIsSet("STUDIO_HISTORY_TEST")) {
                    jobs(0,a[2]);
                    return;
                }
                if (qEnvironmentVariableIsSet("STUDIO_IMU_EDITOR")) {
                    try {
                        auto cfg=panels::imuMapping(this,a[2],Json::object());
                        require(cfg.is_object(),"editor cancelled");
                        Source data(pathOf(a[2]),{},cfg);
                        extractStream(data,data.topics[0],pathOf(testDir+"/edited.bin"),"imu-bin",{});
                        QCoreApplication::exit(0);
                    } catch(const std::exception &e) {error(QString::fromUtf8(e.what()));}
                    return;
                }
                if (viewOnly) {
                    open(a[2]);
                    return;
                }
                importChooser();
                QTimer::singleShot(90, this, [=] {
                    grab().save(testDir + "/chooser.png");
                    closeSurface();
                    open(a[2]);
                });
            });
        }
#else
        if (a.size() == 2)
            QTimer::singleShot(0, this, [=] { open(a[1]); });
#endif
    }
};
} // namespace
int main(int argc, char **argv) {
    QApplication app(argc, argv);
    app.setStyle(new skin::Style);
#ifdef Q_OS_WIN
    if (QGuiApplication::platformName() == "offscreen") {
        auto fonts = QDir(qEnvironmentVariable("WINDIR") + "/Fonts");
        for (auto font : {"msyh.ttc", "msyhbd.ttc", "segoeui.ttf", "consola.ttf"})
            QFontDatabase::addApplicationFont(fonts.filePath(font));
    }
#endif
    Studio w;
#ifdef STUDIO_UI_TEST
    w.setAttribute(Qt::WA_DontShowOnScreen);
#endif
    w.show();
    return app.exec();
}
