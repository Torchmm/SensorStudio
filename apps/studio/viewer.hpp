#pragma once
#include "source.hpp"
#include <slambin/orbvi.hpp>
#include "theme.hpp"
#include "cloud.hpp"
#include <QtWidgets>
#include <QtConcurrent>
#include <QOpenGLWidget>
#include <algorithm>
#include <cmath>
#include <queue>

namespace viewport {
using namespace studio;
using Key = std::pair<ns, u64>;
struct Lane {
    string name;
    size_t topic;
    Json cfg;
    vector<Key> index;
    vector<ns> anomalies;
    u64 period = 0;
};
struct Timeline {
    bool timed = true;
    vector<Lane> lanes;
    vector<ns> times;
    void build(Source &s, const Json &plan, AnalysisIndex *analysis = nullptr,
               const QByteArray &saved = {}, Progress progress = {}) {
        auto configs = validate(s, plan).at("channels");
        string clock;
        for (auto &cfg : configs) {
            string id = cfg.at("clock_id");
            valid(!id.empty() && (clock.empty() || clock == id), "请选择共同时间域");
            clock = id;
            auto &topic = s.find(cfg.at("topic"), cfg.at("type"), cfg.at("stream_key"));
            lanes.push_back({cfg.at("id"), size_t(&topic - s.topics.data()), cfg});
        }
        size_t total = 0;
        qint64 cacheBytes = 0;
        for (auto &lane : lanes) {
            const auto &t = s.topics[lane.topic];
            total += t.rows.size();
            cacheBytes += qint64(t.rows.size()) * (t.kind == Kind::Imu ? 8 : 12);
        }
        bool cached = total && saved.size() == cacheBytes;
        times.reserve(total);
        QDataStream input(saved);
        for (auto &lane : lanes) {
            auto &topic = s.topics[lane.topic];
            lane.index.reserve(topic.rows.size());
            if (cached)
                for (size_t r = 0; r < topic.rows.size(); ++r) {
                    qint64 value;
                    input >> value;
                    if (topic.kind != Kind::Imu) {
                        quint32 bytes;
                        input >> bytes;
                        topic.rows[r].payloadBytes = bytes;
                    }
                    lane.index.emplace_back(value, r);
                    times.push_back(value);
                }
        }
        // Merge in physical order so each compressed chunk is inflated once.
        using Cursor = std::tuple<unsigned, u64, size_t>;
        std::priority_queue<Cursor, vector<Cursor>, std::greater<Cursor>> queue;
        auto enqueue = [&](size_t i) {
            auto &lane = lanes[i];
            auto &rows = s.topics[lane.topic].rows;
            if (lane.index.size() < rows.size()) {
                auto &loc = rows[lane.index.size()];
                queue.emplace(loc.volume, loc.offset, i);
            }
        };
        for (size_t i = 0; i < lanes.size(); ++i)
            enqueue(i);
        while (!queue.empty()) {
            checkpoint(s.cancel);
            auto i = std::get<2>(queue.top());
            queue.pop();
            auto &lane = lanes[i];
            auto &topic = s.topics[lane.topic];
            auto row = lane.index.size();
            ns t;
            if (progress && times.size() % 512 == 0)
                progress("建立时间索引", times.size(), total);
            if (s.sbin)
                t = topic.selectedTimes.at(row);
            else if (lane.cfg.at("time_source") == "record")
                t = topic.rows[row].record;
            else if (topic.encoding == "ros1" && lane.cfg.at("time_source") == "header" &&
                     topic.rows[row].rosHeader != INT64_MIN)
                t = topic.rows[row].rosHeader;
            else if (topic.encoding == "ros1" || topic.encoding == "cdr") {
                // Reuse the same SQLite blob or inflated chunk while it is open.
                auto length = topic.kind == Kind::Imu || topic.orbvi
                                  ? nullptr : &topic.rows[row].payloadBytes;
                t = rosTime(s, topic, row, lane.cfg.at("time_source") == "timebase", length);
            } else {
                auto f = decode(s, topic, row, lane.cfg);
                if (topic.kind != Kind::Imu && f.data.size() < UINT32_MAX)
                    topic.rows[row].payloadBytes = unsigned(f.data.size());
                if (!f.timed) {
                    valid(lanes.size() == 1, "缺少时间，请单独选择通道");
                    timed = false;
                }
                t = timed ? f.time : ns(row);
            }
            lane.index.emplace_back(t, row);
            times.push_back(t);
            enqueue(i);
        }
        for (auto &lane : lanes) {
            checkpoint(s.cancel);
            if (analysis && timed) {
                auto &values = analysis->stamps[s.topics[lane.topic].key];
                values.reserve(lane.index.size());
                for (auto &pair : lane.index)
                    values.push_back(pair.first);
            }
            vector<u64> intervals;
            for (size_t i = 1; i < lane.index.size(); ++i)
                if (lane.index[i].first > lane.index[i - 1].first)
                    intervals.push_back(u64(lane.index[i].first) - lane.index[i - 1].first);
            if (!intervals.empty()) {
                auto mid = intervals.begin() + (intervals.size() - 1) / 2;
                std::nth_element(intervals.begin(), mid, intervals.end());
                lane.period = *mid;
            }
            for (size_t i = 1; i < lane.index.size(); ++i) {
                auto a = lane.index[i - 1].first, b = lane.index[i].first;
                if (b <= a || double(u64(b) - a) > 1.5 * lane.period)
                    lane.anomalies.push_back(b);
            }
            std::sort(lane.index.begin(), lane.index.end());
        }
        valid(!times.empty() && times.size() <= INT_MAX, "empty or oversized timeline");
        std::sort(times.begin(), times.end());
        times.erase(std::unique(times.begin(), times.end()), times.end());
        if (analysis) {
            analysis->channels = std::move(configs);
            analysis->origin = times.front();
        }
    }
};
struct Tile {
    size_t lane;
    QString note;
    QImage image;
    Geometry xyz;
    QString badge, stamp;
    std::array<QString, 3> readings;
    u64 first = 0, count = 0;
};
class Tracks : public QWidget {
    const Timeline &t;
    QSlider *slider;
    QPixmap cached;
    double left = 0, visible = 1;
    int drag = 0;
    double fraction(ns stamp) const { return double(u64(stamp) - t.times.front()) / span(); }
    int locate(double x) const {
        auto offset =
            std::clamp(left + visible * (x - 145) / std::max(1, width() - 160), 0., 1.) * span();
        auto pos =
            std::lower_bound(t.times.begin(), t.times.end(), offset, [&](ns stamp, double target) {
                return double(u64(stamp) - t.times.front()) < target;
            });
        if (pos == t.times.end())
            return int(t.times.size() - 1);
        if (pos != t.times.begin() && offset - double(u64(*(pos - 1)) - t.times.front()) <
                                          double(u64(*pos) - t.times.front()) - offset)
            --pos;
        return int(pos - t.times.begin());
    }
    double span() const { return std::max(1., double(u64(t.times.back()) - t.times.front())); }
    int x(ns stamp) const {
        return 145 + int(std::clamp((fraction(stamp) - left) / visible, -1., 2.) *
                         std::max(1, width() - 160));
    }

  public:
    std::function<void(int, ns)> setEdge;
    std::function<void()> pause;
    std::optional<ns> start, end;
    explicit Tracks(const Timeline &data, QSlider *s) : t(data), slider(s) {
        setMinimumHeight(40 + int(t.lanes.size()) * 19);
        setCursor(Qt::CrossCursor);
        setToolTip("单击定位   拖动绿色边线调整范围   滚轮缩放   双击恢复   橙色标出时间事件");
    }
    void mousePressEvent(QMouseEvent *e) override {
        pause();
        auto a = e->position().x();
        drag = start && std::abs(a - x(*start)) < 6 ? 1 : end && std::abs(a - x(*end)) < 6 ? 2 : 0;
        if (!drag)
            slider->setValue(locate(a));
    }
    void mouseMoveEvent(QMouseEvent *e) override {
        auto i = locate(e->position().x());
        if (drag)
            setEdge(drag, t.times[i]);
        else
            slider->setValue(i);
    }
    void mouseReleaseEvent(QMouseEvent *) override { drag = 0; }
    void wheelEvent(QWheelEvent *e) override {
        auto r = std::clamp((e->position().x() - 145) / std::max(1, width() - 160), 0., 1.);
        double next = std::clamp(visible * std::pow(.997, e->angleDelta().y()), .0001, 1.);
        left = std::clamp(left + r * (visible - next), 0., 1. - next);
        visible = next;
        cached = QPixmap();
        update();
    }
    void mouseDoubleClickEvent(QMouseEvent *) override {
        left = 0;
        visible = 1;
        cached = QPixmap();
        update();
    }
    void zoom(double amount) {
        auto center = left + .5 * visible;
        visible = std::clamp(visible * amount, .0001, 1.);
        left = std::clamp(center - visible * .5, 0., 1. - visible);
        cached = QPixmap();
        update();
    }
    void paintEvent(QPaintEvent *) override {
        auto ratio = devicePixelRatioF();
        if (cached.size() != QSize(qRound(width() * ratio), qRound(height() * ratio)) ||
            cached.devicePixelRatio() != ratio) {
            cached = QPixmap(size() * ratio);
            cached.setDevicePixelRatio(ratio);
            QPainter p(&cached);
            p.fillRect(rect(), QColor("#15191f"));
            p.setPen(QColor("#96a1b1"));
            p.drawText(17, 21, "时间轴");
            p.fillRect(144, 0, 1, height(), QColor("#2b3039"));
            p.setFont(QFont("Consolas", 9));
            int ticks = std::max(1, (width() - 160) / (visible * span() > 30e9 ? 95 : 145));
            for (int i = 0; i <= ticks; ++i) {
                double f = double(i) / ticks;
                int xx = 145 + int(f * (width() - 160));
                double n = span() * (left + visible * f);
                QString tick = t.timed ? skin::clockText(u64(n)) : QString::number(n, 'f', 0);
                if (t.timed && tick.startsWith("00:"))
                    tick.remove(0, 3);
                if (t.timed && visible * span() > 30e9)
                    tick.chop(4);
                p.setPen(QColor("#9aa8b9"));
                p.drawText(i == ticks ? xx - 90 : xx + 4, 1, 90, 22,
                           (i == ticks ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignVCenter, tick);
                for (int j = 0; j < (i == ticks ? 1 : 8); ++j) {
                    int u = xx + j * (width() - 160) / ticks / 8;
                    p.fillRect(u, j ? 26 : 21, 1, j ? 4 : 9, QColor("#3a414c"));
                }
            }
            int dy = std::max(16, (height() - 40) / std::max(1, int(t.lanes.size()))),
                y = 32 + dy / 2, cam = 0;
            for (auto &l : t.lanes) {
                bool imu = l.cfg["kind"] == "imu", image = l.cfg["kind"] == "image";
                QColor ink(imu     ? "#ffb65c"
                           : image ? (cam++ % 2 ? "#b696ff" : "#61a4ff")
                                   : "#40e4bf");
                skin::symbol(imu     ? "pulse"
                             : image ? "camera"
                                     : "box",
                             ink)
                    .paint(&p, 17, y - 8, 16, 16);
                p.setPen(QColor("#e8edf4"));
                p.drawText(
                    44, y + 4,
                    p.fontMetrics().elidedText(QString::fromStdString(l.name), Qt::ElideRight, 96));
                p.save();
                p.setClipRect(145, 18, width() - 155, height() - 18);
                auto strip = ink;
                strip.setAlpha(28);
                int h = std::max(5, dy - std::max(7, dy / 5));
                p.fillRect(145, y - h / 2, width() - 160, h, strip);
                auto dim = ink;
                dim.setAlpha(190);
                int prev = -100;
                for (auto &v : l.index) {
                    int a = x(v.first);
                    if (a < 145 || a > width() - 14 || a - prev < (imu ? 2 : image ? 3 : 6))
                        continue;
                    int spanPx = std::clamp(
                        int(l.period / double(span()) * (width() - 160) / visible * .65), 1, 5);
                    int barHeight = imu ? std::max(4, h / 2) : h;
                    p.fillRect(a, y - barHeight / 2, imu ? 1 : std::max(spanPx, image ? 2 : 4),
                               barHeight, dim);
                    prev = a;
                }
                for (auto stamp : l.anomalies) {
                    int a = x(stamp);
                    p.fillRect(a - 1, y - dy / 2, 3, dy, QColor("#ffb65c"));
                    p.setPen(Qt::NoPen);
                    p.setBrush(QColor("#ffb65c"));
                    p.drawPolygon(QPolygon({{a - 5, 19}, {a + 5, 19}, {a, 28}}));
                }
                p.restore();
                y += dy;
            }
        }
        QPainter p(this);
        p.drawPixmap(0, 0, cached);
        p.setClipRect(141, 0, width() - 141, height());
        if (start && end && *start < *end)
            p.fillRect(QRect(x(*start), 0, x(*end) - x(*start), height()),
                       QColor(60, 240, 197, 44));
        for (auto stamp : {start, end})
            if (stamp)
                p.fillRect(x(*stamp) - 2, 0, 4, height(), QColor("#36efba"));
        int a = x(t.times.at(slider->value()));
        p.fillRect(a, 27, 2, height() - 28, QColor("#44e5bc"));
        p.setPen(Qt::NoPen);
        p.setBrush(QColor("#44e5bc"));
        p.drawPolygon(QPolygon({{a - 5, 20}, {a + 6, 20}, {a + 6, 26}, {a, 32}, {a - 5, 26}}));
    }
};
class Picture : public QLabel {
    QImage original;
    double factor = 1;
    QPointF offset, anchor, press;

  public:
    QString badge, stamp;
    bool waveform = false, overlay = false;
    u64 first = 0, count = 0;
    std::function<void(u64)> locate;
    std::optional<u64> sample(double x) const {
        if (!waveform || !count || original.isNull() || !width())
            return {};
        double u = .5 + (x - rect().center().x() - offset.x()) / (width() * factor);
        double fraction = (u * 840 - (overlay ? 130 : 52)) / (overlay ? 695. : 610.);
        if (fraction < -.005 || fraction > 1.005)
            return {};
        return first + u64(std::llround(std::clamp(fraction, 0., 1.) * (count - 1)));
    }
    qint64 frameKey() const { return original.cacheKey(); }
    void setFrame(QImage image) {
        original = std::move(image);
        update();
    }
    void wheelEvent(QWheelEvent *e) override {
        factor = std::clamp(factor * std::pow(1.001, e->angleDelta().y()), 1., 16.);
        if (factor == 1)
            offset = {};
        update();
    }
    void mousePressEvent(QMouseEvent *e) override { press = anchor = e->position(); }
    void mouseReleaseEvent(QMouseEvent *e) override {
        if (e->button() == Qt::LeftButton && locate &&
            (e->position() - press).manhattanLength() < QApplication::startDragDistance())
            if (auto row = sample(e->position().x()))
                locate(*row);
    }
    void mouseMoveEvent(QMouseEvent *e) override {
        if (factor == 1 || !(e->buttons() & Qt::LeftButton))
            return;
        offset += e->position() - anchor;
        anchor = e->position();
        update();
    }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.fillRect(rect(), QColor("#0b141d"));
        if (original.isNull())
            return;
        p.setRenderHint(QPainter::SmoothPixmapTransform);
        if (waveform && overlay && height() < 92 && factor == 1) {
            // Retain the full signal range on short panels, with readable axis values.
            int band = std::min(17, height() / 3);
            p.drawImage(QRect(0, 0, width(), height() - band), original, QRect(0, 0, 840, 257));
            p.drawImage(QRect(0, height() - band, width(), band), original, QRect(0, 257, 840, 43));
            return;
        }
        auto sz = (waveform ? QSizeF(size())
                            : QSizeF(original.size()).scaled(size(), Qt::KeepAspectRatio)) *
                  factor;
        p.drawImage(
            QRectF(QPointF(rect().center()) + offset - QPointF(sz.width() / 2, sz.height() / 2),
                   sz),
            original);
        if (!waveform && width() > 140 && height() > 48) {
            p.setFont(QFont("Consolas", 9, QFont::Bold));
            auto chip = [&](QString msg, bool right) {
                int w = p.fontMetrics().horizontalAdvance(msg) + 15;
                QRect r(right ? width() - w - 10 : 10, height() - 36, w, 25);
                p.setPen(Qt::NoPen);
                p.setBrush(QColor(9, 14, 21, 203));
                p.drawRoundedRect(r, 4, 4);
                p.setPen(Qt::white);
                p.drawText(r, Qt::AlignCenter, msg);
            };
            chip(badge, false);
            if (width() > p.fontMetrics().horizontalAdvance(badge + stamp) + 60)
                chip(stamp, true);
        }
    }
};
struct TraceWindow {
    struct Sample {
        ns time;
        std::array<double, 8> v;
    };
    const Lane *channel = nullptr;
    std::map<u64, Sample> cache;
    u64 reads = 0;
};
inline QImage traces(Source &src, const Topic &t, const Lane &lane, u64 row, int axes, int mask,
                     TraceWindow &window, std::array<QString, 3> &readings) {
    QImage image(840, 332, QImage::Format_RGB32);
    image.fill(QColor("#12161c"));
    QPainter paint(&image);
    int a = axes == 2   ? 3
            : axes == 3 ? 6
                        : 0,
        b = axes == 1   ? 3
            : axes == 2 ? 6
            : axes == 3 ? 8
                        : 6;
    vector<int> active;
    for (int k = a; k < b; ++k)
        if (k >= 6 || (mask & (1 << (k % 3))))
            active.push_back(k);
    if (active.empty())
        return image;
    auto first = row > 150 ? row - 150 : 0, last = std::min<u64>(t.rows.size(), first + 301);
    std::array<QVector<double>, 8> values;
    QVector<bool> breaks;
    ns previous = 0;
    auto &cache = window.cache;
    if (window.channel != &lane) {
        cache.clear();
        window.channel = &lane;
    }
    cache.erase(cache.begin(), cache.lower_bound(first));
    cache.erase(cache.lower_bound(last), cache.end());
    for (u64 i = first; i < last; ++i) {
        auto it = cache.find(i);
        if (it == cache.end()) {
            ++window.reads;
            auto f = decode(src, t, i, lane.cfg);
            require(f.data.size() == 56, "IMU layout");
            TraceWindow::Sample sample{f.time, {}};
            auto &v = sample.v;
            std::memcpy(v.data(), f.data.data() + 8, 48);
            v[6] = std::hypot(v[0], v[1], v[2]);
            v[7] = std::hypot(v[3], v[4], v[5]);
            it = cache.emplace(i, sample).first;
        }
        auto &v = it->second.v;
        auto stamp = it->second.time;
        breaks.push_back(i == first || stamp <= previous ||
                         (lane.period && double(u64(stamp) - previous) > 1.5 * lane.period));
        previous = stamp;
        for (int k = a; k < b; k++)
            values[k].push_back(v[k]);
    }
    bool overlay = axes == 1 || axes == 2;
    auto x = [&](int i) {
        return (overlay ? 130 : 52) +
               i * (overlay ? 695. : 610.) / std::max<u64>(1, last - first - 1);
    };
    QFont font("Segoe UI");
    font.setPixelSize(22);
    paint.setFont(font);
    paint.setRenderHint(QPainter::Antialiasing);
    paint.setPen(QPen(QColor("#233747"), 2));
    for (int i = 0; i <= 6; i++)
        paint.drawLine(overlay ? 130 : 52, 10 + 40 * i, overlay ? 825 : 662, 10 + 40 * i);
    for (int i = 0; i <= 8; i++) {
        int u = overlay ? 130 + 86 * i : 52 + 76 * i;
        paint.drawLine(u, 8, u, overlay ? 250 : 294);
    }
    int pos = 0;
    for (auto k : active) {
        auto &v = values[k];
        double low = INFINITY, high = -INFINITY;
        for (auto j : active)
            if (overlay || k == j)
                for (auto z : values[j])
                    if (std::isfinite(z)) {
                        low = std::min(low, z);
                        high = std::max(high, z);
                    }
        if (!std::isfinite(low)) {
            low = 0;
            high = 0;
        }
        int h = overlay ? 254 : 296 / int(active.size()), mid = overlay ? 130 : 2 + h * pos + h / 2;
        if (overlay && pos == 0) {
            paint.setPen(QColor("#a0b3c7"));
            paint.drawText(6, 30, QString::number(high, 'g', 4));
            paint.drawText(6, 248, QString::number(low, 'g', 4));
        }
        QColor color(QStringList{"#ff6c76", "#44e5bc", "#66aaff"}[k % 3]);
        paint.setPen(QPen(color, 2.5));
        auto axis = QStringList{"ax", "ay", "az", "gx", "gy", "gz", "|a|", "|ω|"}[k];
        auto current = QString::number(v[int(row - first)], 'g', 5);
        if (overlay)
            readings[k % 3] = current;
        else {
            paint.drawText(5, mid + 9, axis);
            paint.drawText(675, mid + 9, current);
        }
        ++pos;
        QPolygonF line;
        for (int i = 0; i < v.size(); i++) {
            if (breaks[i] || !std::isfinite(v[i])) {
                paint.drawPolyline(line);
                paint.drawPoints(line);
                line.clear();
            }
            if (std::isfinite(v[i]))
                line << QPointF(x(i), mid - (v[i] - (high + low) * .5) * (h - 14) /
                                                std::max(1e-12, high - low));
        }
        paint.drawPolyline(line);
        paint.drawPoints(line);
    }
    paint.setPen(QColor("#9cb1c6"));
    auto ordinal = [&](u64 i) { return "#" + QString::number(src.sbin ? t.rows[i].offset : i); };
    paint.drawText(QRectF(8, 300, 824, 32), Qt::AlignLeft | Qt::AlignVCenter, ordinal(first));
    if (last - first > 1)
        paint.drawText(QRectF(8, 300, 824, 32), Qt::AlignRight | Qt::AlignVCenter,
                       ordinal(last - 1));
    if (last - first > 2)
        paint.drawText(QRectF(8, 300, 824, 32), Qt::AlignCenter,
                       ordinal(first + (last - first - 1) / 2));
    paint.setPen(QPen(QColor("#aab4c3"), 1.5, Qt::DotLine));
    paint.drawLine(QPointF(x(int(row - first)), 4),
                   QPointF(x(int(row - first)), overlay ? 252 : 296));
    return image;
}
class View : public QWidget {
    struct Panel {
        QWidget *card;
        QLabel *info;
        Picture *image;
        CloudView *gl;
        QCheckBox *visible;
        QPushButton *select;
        int type;
    };
    vector<Panel> panels;
    QSplitter *columns = new QSplitter, *right = new QSplitter(Qt::Vertical);
    QWidget *side = nullptr;
    QWidget *groups[3]{};
    QComboBox *choose[3]{};
    QGridLayout *grids[3]{};
    QLabel *none[3]{};
    QLabel *attributes = new QLabel, *channelInfo = new QLabel;
    QPushButton *mosaic = nullptr;
    bool showLuma = false;
    QPushButton *axisToggles[3]{};
    QPushButton *scanButton = nullptr, *scanIcon = nullptr;
    QComboBox *cameraPages = nullptr;
    QPushButton *saveFrame = nullptr;
    std::shared_ptr<Source> owner;
    std::shared_ptr<Timeline> indexOwner;
    std::shared_ptr<QMutex> io;
    bool initialized = false;
    int focused = -1;
    bool displayed(int j) const {
        return !panels[j].card->isHidden() && (!solo || solo == groups[panels[j].type]);
    }
    void arrange() {
        for (auto &p : panels) {
            auto eye = p.visible->parentWidget()->findChild<QPushButton *>("eye");
            eye->setIcon(
                skin::symbol("eye", QColor(p.visible->isChecked() ? "#a5b4c3" : "#464f5e")));
        }
        if (visibilityChanged)
            visibilityChanged(statusLine());
        for (int g = 0; g < 3; ++g)
            if (groups[g]) {
                auto combo = choose[g];
                int n = combo->currentData().toInt();
                QVector<int> shown;
                for (int i = 0; i < int(panels.size()); i++)
                    if (panels[i].type == g) {
                        auto &p = panels[i];
                        grids[g]->removeWidget(p.card);
                        p.card->hide();
                        if (p.visible->isChecked())
                            shown << i;
                    }
                if (!shown.contains(n) && !shown.empty()) {
                    n = shown.first();
                    QSignalBlocker block(combo);
                    combo->setCurrentIndex(combo->findData(n));
                }
                bool multi = g == 1 && mosaic && mosaic->isChecked();
                if (g == 1) {
                    saveFrame->setEnabled(!shown.isEmpty());
                    QSignalBlocker block(cameraPages);
                    cameraPages->clear();
                    cameraPages->setVisible(multi && shown.size() > 4);
                    for (int k = 0; k < shown.size(); k += 4)
                        cameraPages->addItem(QString("第 %1 / %2 页    %3 – %4")
                                                 .arg(k / 4 + 1)
                                                 .arg((shown.size() + 3) / 4)
                                                 .arg(k + 1)
                                                 .arg(std::min<qsizetype>(k + 4, shown.size())),
                                             shown[k]);
                    if (!shown.isEmpty())
                        cameraPages->setCurrentIndex(shown.indexOf(n) / 4);
                }
                if (!multi && !shown.isEmpty())
                    shown = {n};
                else if (multi && shown.size() > 4)
                    shown = shown.mid(shown.indexOf(n) / 4 * 4, 4);
                int cols = shown.size() > 1 ? 2 : 1, rows = (shown.size() + cols - 1) / cols;
                for (int k = 0; k < 2; k++) {
                    grids[g]->setColumnStretch(k, k < cols ? 1 : 0);
                    grids[g]->setRowStretch(k, k < rows ? 1 : 0);
                }
                for (int k = 0; k < shown.size(); k++) {
                    auto widget = panels[shown[k]].card;
                    if (g == 1)
                        panels[shown[k]].info->setStyleSheet(
                            multi && n == shown[k] ? "background:#173c48;color:#77f1d5;" : "");
                    grids[g]->addWidget(widget, k / cols, k % cols);
                    widget->show();
                }
                none[g]->setVisible(shown.empty());
                groups[g]->setVisible(!solo || solo == groups[g]);
            }
        right->setVisible((groups[1] || groups[2]) && (!solo || solo != groups[0]));
    }
    static QString tint(int g) { return QStringList{"#44e5bc", "#89a6ff", "#ffb660"}[g]; }
    void focusLane(int i, bool reveal) {
        if (i < 0 || i >= int(panels.size()))
            return;
        focused = i;
        primary->setCurrentIndex(i);
        auto &p = panels[i];
        int g = p.type;
        auto &l = timeline.lanes[i];
        auto &t = src.topics[l.topic];
        for (auto &pane : panels)
            pane.select->setChecked(&pane == &p);
        if (reveal) {
            QSignalBlocker a(choose[g]), b(p.visible);
            p.visible->setChecked(true);
            choose[g]->setCurrentIndex(choose[g]->findData(i));
            arrange();
        }
        auto basis = QString::fromStdString(l.cfg.value("time_source", ""));
        auto kind = QString::fromStdString(t.original.empty() ? t.type : t.original);
        auto label = QString::fromStdString(t.name);
        channelInfo->setText(QString::fromStdString(l.name) + "   ·   " +
                             QStringList{"激光雷达", "相机", "IMU"}[g]);
        QString body = "<table width='100%' cellspacing='0' cellpadding='0'>";
        auto prop = [&](QString key, QString value) {
            auto val = QFontMetrics(QFont("Consolas", 9)).elidedText(value, Qt::ElideMiddle, 135);
            body += "<tr><td style='padding:6px 0;color:#acb7c7'>" + key +
                    "</td><td align='right' style='color:#eef2f8;font-family:Consolas'>" +
                    val.toHtmlEscaped() + "</td></tr>";
        };
        prop("传感器", QString::fromStdString(l.name));
        prop("话题", label);
        prop("消息类型", kind.section('/', -1));
        prop("采样频率",
             timeline.timed && l.period ? QString::number(1e9 / l.period, 'g', 4) + " Hz" : "—");
        prop("消息数量", QLocale(QLocale::English).toString(qulonglong(t.rows.size())));
        prop("时间来源", basis);
        attributes->setText(body + "</table>");
        attributes->setToolTip(label + "\n" + kind);
        if (initialized)
            refresh();
    }
    void isolate(QWidget *group) {
        solo = solo == group ? nullptr : group;
        side->setVisible(!solo);
        arrange();
        refresh();
    }
    bool eventFilter(QObject *obj, QEvent *e) override {
        if (e->type() == QEvent::Resize) {
            for (auto &p : panels)
                if (p.gl && p.gl == obj) {
                    if (auto rail = p.gl->findChild<QFrame *>("rail")) {
                        rail->move(p.gl->width() - 48, 12);
                        rail->setVisible(p.gl->height() > 145);
                    }
                }
        }
        if (e->type() == QEvent::MouseButtonPress && mosaic && mosaic->isChecked() &&
            static_cast<QMouseEvent *>(e)->button() == Qt::LeftButton) {
            for (int i = 0; i < int(panels.size()); ++i) {
                auto &p = panels[i];
                if (p.type == 1 && (obj == p.image || obj == p.info) && focused != i) {
                    focusLane(i, true);
                    break;
                }
            }
        }
        if (e->type() == QEvent::MouseButtonDblClick)
            for (auto &p : panels)
                if (obj == p.image || obj == p.gl || obj == p.info) {
                    isolate(groups[p.type]);
                    return true;
                }
        return QWidget::eventFilter(obj, e);
    }
    Tracks *tracks = nullptr;
    int color = 0, step = 1, axes = 0, mask = 7;
    QComboBox *primary = new skin::Combo;
    void seek(ns target) {
        pause();
        auto &v = timeline.times;
        auto it = std::upper_bound(v.begin(), v.end(), target);
        slider->setValue(int(std::max<std::ptrdiff_t>(0, it - v.begin() - 1)));
    }
    void jump(bool next) {
        pause();
        auto now = timeline.times[slider->value()];
        auto &lane = timeline.lanes[primary->currentIndex()].index;
        if (lane.empty())
            return;
        auto p = next ? std::upper_bound(lane.begin(), lane.end(), Key{now, UINT64_MAX})
                      : std::lower_bound(lane.begin(), lane.end(), Key{now, 0});
        if (!next && p != lane.begin())
            --p;
        if (p != lane.end())
            seek(p->first);
    }

    QWidget *solo = nullptr;
    void keyPressEvent(QKeyEvent *e) override {
        if (qobject_cast<QLineEdit *>(focusWidget()) || qobject_cast<QSpinBox *>(focusWidget()))
            return QWidget::keyPressEvent(e);
        if (e->key() == Qt::Key_Escape && solo) {
            isolate(solo);
            return;
        }
        if (e->key() == Qt::Key_Home || e->key() == Qt::Key_End) {
            pause();
            slider->setValue(e->key() == Qt::Key_Home ? 0 : slider->maximum());
            return;
        }
        if (e->key() == Qt::Key_I || e->key() == Qt::Key_O) {
            findChild<QPushButton *>(e->key() == Qt::Key_I ? "rangeIn" : "rangeOut")->click();
            return;
        }
        if (e->key() == Qt::Key_Space) {
            play->click();
            return;
        }
        if (e->key() == Qt::Key_Left || e->key() == Qt::Key_Right) {
            pause();
            jump(e->key() == Qt::Key_Right);
            return;
        }
        QWidget::keyPressEvent(e);
    }
    Source &src;
    const Timeline &timeline;
    QSlider *slider = new QSlider(Qt::Horizontal);
    QPushButton *play = new QPushButton("播放");
    QComboBox *rate = new skin::Combo;
    QLabel *current = new QLabel;
    QPushButton *clockLabel = new QPushButton;
    QFrame *timelinePanel = nullptr;
    void resizeEvent(QResizeEvent *e) override {
        QWidget::resizeEvent(e);
        if (scanButton) {
            scanButton->setVisible(height() > 760);
            scanIcon->setVisible(height() <= 760);
        }
        if (timelinePanel)
            timelinePanel->setFixedHeight(
                height() < 580   ? 150
                : height() < 760 ? 195
                                 : std::clamp(int(window()->height() * .25), 210, 295));
    }
    QTimer timer;
    QElapsedTimer elapsed;
    QFutureWatcher<vector<Tile>> watcher;
    int base = 0;
    u64 revision = 0, active = 0;
    bool pending = false, tickDue = false;
    std::function<void()> advancePlayback;
    TraceWindow traceWindow;
    u64 imageReads = 0, cloudReads = 0, failures = 0;
    // Only visible cameras participate. Qt images share storage with the display.
    // The IMU trace reads ~150 samples ahead of the camera and LiDAR in a ROS bag.
    Source::ChunkWindow playbackChunks;
    struct LastFrame {
        size_t lane = SIZE_MAX;
        u64 row = 0;
        int mode = 0, step = 0;
        Geometry xyz;
        QImage image;
    };
    LastFrame lastCloud;
    std::map<size_t, LastFrame> lastImages;
    std::optional<std::pair<int, u64>> pinned;
    std::function<QImage(Source &, const Topic &, u64, bool)> render;
    void refresh() {
        if (tracks)
            tracks->update();
        if (!initialized)
            return;
        sendSelection();
        ++revision;
        if (pending)
            return;
        int index = slider->value();
        auto t = timeline.times.at(index);
        clockLabel->setText(skin::clockText(u64(t) - timeline.times.front()));
        clockLabel->setToolTip(QString::number(t) + " ns  ·  点击定位");
        current->setText(
            QString::number(t) + " ns   " +
            QString::number(double(u64(t) - timeline.times.front()) / 1e9, 'f', 3) + " / " +
            QString::number(double(u64(timeline.times.back()) - timeline.times.front()) / 1e9, 'f',
                            3) +
            " s");
        vector<size_t> shown;
        for (size_t j = 0; j < panels.size(); j++)
            if (displayed(int(j)))
                shown.push_back(j);
        active = revision;
        pending = true;
        watcher.setFuture(QtConcurrent::run([this, shown, t, mode = color, density = step,
                                             imuAxes = axes, axisMask = mask, exact = pinned,
                                             playing = timer.isActive(), gray = showLuma] {
            QMutexLocker guard(io.get());
            // Install the read window only for this operation, under the source lock.
            QScopedValueRollback<Source::ChunkWindow *> window(
                src.playbackWindow, playing ? &playbackChunks : nullptr);
            if (!playing)
                playbackChunks.clear();
            for (auto it = lastImages.begin(); it != lastImages.end();) {
                if (std::find(shown.begin(), shown.end(), it->first) == shown.end())
                    it = lastImages.erase(it);
                else
                    ++it;
            }
            vector<Tile> tiles;
            for (auto i : shown) {
                auto &lane = timeline.lanes[i];
                auto &topic = src.topics[lane.topic];
                auto it =
                    std::upper_bound(lane.index.begin(), lane.index.end(), Key{t, UINT64_MAX});
                Tile tile{i, QString::fromStdString(lane.name) + "  ·  "};
                if (it == lane.index.begin())
                    tile.note += "暂无记录";
                else {
                    auto [stamp, row] = *--it;
                    if (exact && size_t(exact->first) == i)
                        row = exact->second;
                    tile.badge = QString::fromStdString(lane.name) + " #" +
                                 QString::number(src.sbin ? topic.rows[row].offset : row);
                    tile.stamp = timeline.timed
                                     ? skin::clockText(u64(stamp) - timeline.times.front())
                                     : "无时间戳";
                    tile.note += "#" + QString::number(src.sbin ? topic.rows[row].offset : row) +
                                 "  " + QString::number(stamp) + " ns  ·  Δ " +
                                 QString::number(double(u64(t) - stamp) / 1e6, 'f', 2) + " ms";
                    if (!timeline.timed)
                        tile.note = QString::fromStdString(lane.name) + "   #" +
                                    QString::number(row) + "   无时间戳";
                    if (lane.period && double(u64(t) - stamp) > 1.5 * lane.period)
                        tile.note += "  前帧过期";
                    try {
                        if (panels[i].gl) {
                            if (lastCloud.lane == i && lastCloud.row == row &&
                                lastCloud.mode == mode && lastCloud.step == density)
                                tile.xyz = lastCloud.xyz;
                            else {
                                ++cloudReads;
                                auto frame =
                                    std::make_shared<Frame>(decode(src, topic, row, lane.cfg));
                                tile.xyz = points(*frame, mode, density);
                                tile.xyz.source = frame;
                                if (src.sbin)
                                    tile.xyz.record = src.sbin->at(topic.name, row).record_ns;
                                else if (topic.encoding != "file")
                                    tile.xyz.record = topic.rows[row].record;
                                lastCloud = {i, row, mode, density, tile.xyz, {}};
                            }
                        } else if (topic.kind == Kind::Imu) {
                            tile.image = traces(src, topic, lane, row, imuAxes, axisMask,
                                                traceWindow, tile.readings);
                            tile.first = row > 150 ? row - 150 : 0;
                            tile.count = axisMask || imuAxes == 3
                                             ? std::min<u64>(301, topic.rows.size() - tile.first)
                                             : 0;
                        } else {
                            auto &lastImage = lastImages[i];
                            const bool luma = gray && topic.type == orbvi::messageType;
                            if (lastImage.lane != i || lastImage.row != row || lastImage.mode != int(luma)) {
                                ++imageReads;
                                lastImage = {i, row, int(luma), 0, {}, render(src, topic, row, luma)};
                            }
                            tile.image = lastImage.image;
                            tile.note += QString("   %1 × %2")
                                             .arg(tile.image.width())
                                             .arg(tile.image.height());
                        }
                    } catch (const std::exception &e) {
                        ++failures;
                        tile.note = QString::fromUtf8(e.what());
                    }
                }
                tiles.push_back(std::move(tile));
            }
            return tiles;
        }));
    }
    void pause() {
        timer.stop();
        tickDue = false;
        play->setIcon(skin::symbol("play", QColor("#072e26")));
    }

  public:
    std::optional<ns> in, out;
    std::function<void()> ready;
    std::function<void(size_t, u64)> selected;
    std::function<void()> mapping, analyze, saveCamera, inspect;
    std::function<void(QString, QString)> rangeChanged;
    void halt() { pause(); }
#ifdef STUDIO_UI_TEST
    void checkOrbvi(QString dir) {
        ready = [this, dir, phase = 0]() mutable {
            auto button = findChild<QPushButton *>("orbviLuma");
            if (failures || !button || !mosaic || !mosaic->isChecked() || lastImages.size() != 4) {
                QCoreApplication::exit(40);
                return;
            }
            for (auto &entry : lastImages) {
                auto &item = entry.second;
                if (item.image.isNull() || !displayed(int(entry.first)) ||
                    item.image.format() != (showLuma ? QImage::Format_Grayscale8 : QImage::Format_RGB888)) {
                    QCoreApplication::exit(41);
                    return;
                }
            }
            if (phase == 0 || phase == 1) {
                if (!grab().save(dir + (phase ? "/gray.png" : "/color.png"))) {
                    QCoreApplication::exit(42);
                    return;
                }
                ++phase;
                button->click();
            } else if (phase++ == 2) {
                slider->setValue(slider->maximum());
            } else
                QCoreApplication::exit(showLuma ? 43 : 0);
        };
    }
    void checkSwitching(QString dir, std::function<bool()> intact) {
        ready = [this, dir, intact, stepNo = 0, expected = -1, reads = u64(0)]() mutable {
            auto click = [](Picture *image, QPointF pt) {
                QMouseEvent down(QEvent::MouseButtonPress, pt, pt, Qt::LeftButton, Qt::LeftButton,
                                 Qt::NoModifier);
                QCoreApplication::sendEvent(image, &down);
                QMouseEvent up(QEvent::MouseButtonRelease, pt, pt, Qt::LeftButton, Qt::NoButton,
                               Qt::NoModifier);
                QCoreApplication::sendEvent(image, &up);
            };
            if (failures || !intact() ||
                (expected >= 0 && (focused != expected || !displayed(expected)))) {
                QCoreApplication::exit(11);
                return;
            }
            if (++stepNo == 1) {
                if (!mosaic || !choose[2] || choose[1]->count() != 6) {
                    QCoreApplication::exit(12);
                    return;
                }
                slider->setValue(slider->maximum() / 2);
                mosaic->setChecked(true);
            } else if (stepNo == 2) {
                if (!reads) {
                    if (lastImages.size() != 4 || !imageReads) {
                        QCoreApplication::exit(18);
                        return;
                    }
                    reads = imageReads;
                    --stepNo;
                    refresh();
                    return;
                }
                if (imageReads != reads) {
                    QCoreApplication::exit(19);
                    return;
                }
                if (cameraPages->count() != 2 || cameraPages->isHidden()) {
                    QCoreApplication::exit(13);
                    return;
                }
                expected = choose[1]->itemData(4).toInt();
                cameraPages->setCurrentIndex(1);
                cameraPages->activated(1);
            } else if (stepNo == 3) {
                if (cameraPages->currentIndex() != 1 || !grab().save(dir + "/page2.png")) {
                    QCoreApplication::exit(14);
                    return;
                }
                expected = choose[1]->itemData(5).toInt();
                auto image = panels[expected].image;
                click(image, image->rect().center());
            } else if (stepNo == 4) {
                if (choose[1]->currentData().toInt() != expected) {
                    QCoreApplication::exit(15);
                    return;
                }
                expected = choose[2]->currentData().toInt();
                auto image = panels[expected].image;
                QPointF pt = image->rect().center();
                pt.rx() += ((image->overlay ? 130. : 52.) / 840. - .5) * image->width();
                auto first = image->first;
                click(image, pt);
                if (!pinned || pinned->first != expected || pinned->second != first) {
                    QCoreApplication::exit(16);
                    return;
                }
            } else if (stepNo <= 124) {
                expected = (stepNo - 5) % int(panels.size());
                panels[expected].select->click();
                slider->setValue((stepNo * 71) % (slider->maximum() + 1));
            } else {
                QCoreApplication::exit(cloudReads && imageReads && traceWindow.reads ? 0 : 17);
            }
        };
    }
    void benchmark(QString dir, QElapsedTimer loading) {
        struct Stats {
            QVector<double> seeks, intervals;
            qint64 last = 0;
            std::map<size_t, std::pair<QString, qint64>> displayed;
            double maxImageGap = 0, maxCloudGap = 0;
            QElapsedTimer watch;
            Json report;
            QRandomGenerator random{513};
            int updates = 0;
            bool playback = false;
            u64 previous = 0, previousImages = 0, previousClouds = 0, previousChunks = 0;
        };
        auto stat = std::make_shared<Stats>();
        int duration = qEnvironmentVariableIntValue("STUDIO_BENCH_MS");
        ready = [this, dir, stat, loading, duration] {
            auto &r = stat->report;
            auto &v = stat->seeks;
            // Force actual paint into the hidden test surface before timing the seek.
            if (!stat->playback) {
                auto pix = grab();
                if (!stat->watch.isValid()) {
                    r["first_view_ms"] = loading.elapsed();
                    pix.save(dir + "/viewer.png");
                } else {
                    v.push_back(stat->watch.nsecsElapsed() / 1e6);
                    if (v.size() == 1)
                        r["first_seek_ms"] = v.front();
                }
                if (v.size() < 100) {
                    int target = stat->random.bounded(slider->maximum() + 1);
                    stat->watch.start();
                    if (target == slider->value())
                        refresh();
                    else
                        slider->setValue(target);
                    return;
                }
                std::sort(v.begin(), v.end());
                r["seeks"] = v.size();
                r["p50_ms"] = v[49];
                r["p95_ms"] = v[94];
                stat->playback = true;
                stat->previous = traceWindow.reads;
                stat->previousImages = imageReads;
                stat->previousClouds = cloudReads;
                stat->previousChunks = src.chunkLoads;
                stat->watch.start();
                findChild<QCheckBox *>("loop")->setChecked(true);
                slider->setValue(0);
                play->click();
                return;
            }
            const auto now = stat->watch.nsecsElapsed();
            stat->intervals.append(double(now - stat->last) / 1e6);
            stat->last = now;
            for (size_t i = 0; i < panels.size(); ++i) {
                auto &p = panels[i];
                if (!displayed(int(i)) || p.type == 2 || p.image->badge.isEmpty())
                    continue;
                auto &prev = stat->displayed[i];
                if (prev.first == p.image->badge)
                    continue;
                auto &gap = p.gl ? stat->maxCloudGap : stat->maxImageGap;
                if (prev.second)
                    gap = std::max(gap, double(now - prev.second) / 1e6);
                prev = {p.image->badge, now};
            }
            ++stat->updates;
            if (stat->watch.elapsed() < duration)
                return;
            pause();
            r["elapsed_ms"] = stat->watch.elapsed();
            r["updates"] = stat->updates;
            auto &gaps = stat->intervals;
            std::sort(gaps.begin(), gaps.end());
            r["update_p95_ms"] = gaps[(gaps.size() - 1) * 95 / 100];
            r["update_p99_ms"] = gaps[(gaps.size() - 1) * 99 / 100];
            r["update_max_ms"] = gaps.back();
            r["image_max_gap_ms"] = stat->maxImageGap;
            r["cloud_max_gap_ms"] = stat->maxCloudGap;
            for (int limit : {50, 100})
                r["updates_over_" + std::to_string(limit) + "ms"] =
                    std::count_if(gaps.begin(), gaps.end(), [limit](double ms) { return ms > limit; });
            r["imu_reads"] = traceWindow.reads;
            r["playback_imu_reads"] = traceWindow.reads - stat->previous;
            r["cloud_reads"] = cloudReads;
            r["image_reads"] = imageReads;
            r["playback_image_reads"] = imageReads - stat->previousImages;
            r["playback_cloud_reads"] = cloudReads - stat->previousClouds;
            r["playback_bag_chunk_loads"] = src.chunkLoads - stat->previousChunks;
            r["errors"] = failures;
            QFile outFile(dir + "/playback.json");
            bool ok = outFile.open(QIODevice::WriteOnly) &&
                      outFile.write(QByteArray::fromStdString(r.dump())) > 0;
            outFile.close();
            QCoreApplication::exit(ok ? 0 : 2);
        };
    }
#endif
    QPushButton *clearSelection = nullptr;
    void resetRange() { clearSelection->click(); }
    void syncRange(const QString &a, const QString &b) {
        // The secondary pages accept relative nanoseconds and open bounds.
        auto edge = [this](int k, QString value) {
            if (value.isEmpty())
                return;
            bool ok = false;
            u64 t = value.toULongLong(&ok);
            if (ok && t <= u64(timeline.times.back()) - timeline.times.front())
                tracks->setEdge(k, ns(u64(timeline.times.front()) + t));
        };

        in.reset();
        out.reset();
        tracks->start.reset();
        tracks->end.reset();
        for (auto id : {"rangeIn", "rangeOut"}) {
            auto button = findChild<QPushButton *>(id);
            button->setToolTip({});
            button->setText(button->objectName() == "rangeIn" ? "I 起点" : "O 终点");
        }
        edge(1, a);
        edge(2, b);
        tracks->update();
    }
    void position(size_t topic, u64 row) {
        for (int i = 0; i < int(panels.size()); i++)
            if (timeline.lanes[i].topic == topic) {
                if (solo)
                    isolate(solo);
                focusLane(i, true);
                for (auto &pair : timeline.lanes[i].index)
                    if (pair.second == row) {
                        seek(pair.first);
                        pinned = {{i, row}};
                        refresh();
                        break;
                    }
                return;
            }
    }
    std::function<void(QString)> visibilityChanged;
    QString statusLine() const {
        int visible = 0;
        size_t events = 0;
        for (auto &p : panels)
            visible += p.visible->isChecked();
        for (auto &l : timeline.lanes)
            events += l.anomalies.size();
        return QString("│    %1 / %2 通道可见     │    %3")
                   .arg(visible)
                   .arg(panels.size())
                   .arg(timeline.timed ? "原始采集时间" : "按序号浏览") +
               (events ? QString("      %1 处异常").arg(events) : QString());
    }
    void handle(QKeyEvent *e) { keyPressEvent(e); }
    void sendSelection() {
        if (focused < 0 || !selected)
            return;
        auto &l = timeline.lanes[focused];
        auto now = timeline.times.at(slider->value());
        auto it = std::upper_bound(l.index.begin(), l.index.end(), Key{now, UINT64_MAX});
        selected(l.topic, pinned && pinned->first == focused ? pinned->second
                          : it == l.index.begin()            ? 0
                                                             : (it - 1)->second);
    }
    View(QWidget *parent, std::shared_ptr<Source> s, std::shared_ptr<Timeline> dataPtr,
         std::shared_ptr<QMutex> lock, QString name, QString meta, decltype(render) renderer)
        : QWidget(parent), owner(s), indexOwner(dataPtr), io(lock), src(*s), timeline(*dataPtr),
          render(std::move(renderer)) {
        using namespace skin;
        const auto &data = timeline;
        const bool hasOrbvi = std::any_of(data.lanes.begin(), data.lanes.end(), [&](const Lane &l) {
            return src.topics[l.topic].type == orbvi::messageType;
        });
        auto box = stack(this);
        box->setSpacing(6);
        columns->setHandleWidth(8);
        right->setHandleWidth(8);
        columns->setChildrenCollapsible(false);
        right->setChildrenCollapsible(false);
        box->addWidget(columns, 1);
        side = panel();
        side->setMinimumWidth(178);
        side->setMaximumWidth(360);
        columns->addWidget(side);
        auto left = stack(side);
        auto pane = new QScrollArea;
        pane->setWidgetResizable(true);
        left->addWidget(pane, 1);
        auto content = new QWidget;
        pane->setWidget(content);
        auto items = new QVBoxLayout(content);
        items->setContentsMargins(11, 11, 11, 10);
        items->setSpacing(5);
        auto file = new QHBoxLayout;
        items->addLayout(file);
        file->addWidget(icon("db", QColor("#44e5bc")));
        auto filename = text(name, "section");
        filename->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        filename->setToolTip(name);
        file->addWidget(filename, 1);
        auto edit = tool(file, "settings", "修改话题及字段映射");
        connect(edit, &QPushButton::clicked, this, [this] {
            if (mapping)
                mapping();
        });
        auto metadata = text(meta.section("  ·  ", 1, 1) + "   ·   " +
                                 clockText(u64(data.times.back()) - data.times.front()),
                             "time");
        if (!data.timed || !meta.contains("  ·  "))
            metadata->setText(meta);
        metadata->setToolTip(meta);
        metadata->setStyleSheet("color:#a7b4c6;font:12px Consolas;padding-bottom:6px;");
        metadata->setWordWrap(true);
        items->addWidget(metadata);
        auto separator = [&] {
            auto line = new QFrame;
            line->setStyleSheet("background:#2c333c");
            line->setFixedHeight(1);
            items->addWidget(line);
        };
        separator();
        auto section = new QHBoxLayout;
        items->addLayout(section);
        section->addWidget(text("传感器通道    " + QString::number(data.lanes.size()), "section"));
        section->addStretch();
        auto eye = tool(section, "eye", "全部显示或隐藏");
        connect(eye, &QPushButton::clicked, this, [this] {
            bool show = !std::any_of(panels.begin(), panels.end(),
                                     [](auto &p) { return p.visible->isChecked(); });
            for (auto &p : panels) {
                QSignalBlocker blocker(p.visible);
                p.visible->setChecked(show);
            }
            arrange();
            refresh();
        });
        bool gpu = QGuiApplication::platformName() != "offscreen" &&
                   !qEnvironmentVariableIsSet("SENSORSTUDIO_SOFTWARE");
        if (gpu) {
            QOpenGLContext probe;
            gpu = probe.create();
        }
        auto groupFor = [](const Lane &l) {
            return l.cfg.at("kind") == "imu" ? 2 : l.cfg.at("kind") == "image" ? 1 : 0;
        };
        QHBoxLayout *headers[3]{};
        QVBoxLayout *bodies[3]{};
        for (int g = 0; g < 3; g++) {
            if (std::none_of(data.lanes.begin(), data.lanes.end(),
                             [&](auto &l) { return groupFor(l) == g; }))
                continue;
            groups[g] = panel();
            groups[g]->setProperty("role", QStringList{"lidar", "camera", "imu"}[g]);
            auto wrap = stack(groups[g]);
            bodies[g] = wrap;
            auto h = row(wrap, window()->height() > 870 ? 44 : 38);
            headers[g] = h;
            h->addWidget(icon(QStringList{"box", "camera", "pulse"}[g], QColor(tint(g))));
            h->addWidget(text(QStringList{"三维点云", "相机画面", "IMU 曲线"}[g], "section"));
            auto sel = new skin::Combo;
            choose[g] = sel;
            sel->setMinimumWidth(62);
            sel->setMaximumWidth(124);
            sel->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
            h->addWidget(sel);
            h->addStretch();
            if (g == 1) {
                if (hasOrbvi) {
                    auto gray = new QPushButton("灰度");
                    gray->setObjectName("orbviLuma");
                    gray->setToolTip("ORBVI 灰度预览，NV12 直接读取 Y 平面。导出保留原数据");
                    gray->setCheckable(true);
                    h->addWidget(gray);
                    connect(gray, &QPushButton::toggled, this, [this](bool checked) {
                        showLuma = checked;
                        refresh();
                    });
                }
                mosaic = new QPushButton(symbol("grid"), "");
                mosaic->setToolTip("多画面");
                mosaic->setFixedWidth(26);
                mosaic->setCheckable(true);
                mosaic->setObjectName("tool");
                h->addWidget(mosaic);
                connect(mosaic, &QPushButton::toggled, this, [this](bool) {
                    arrange();
                    refresh();
                });
                cameraPages = new skin::Combo;
                cameraPages->setObjectName("cameraPages");
                wrap->addWidget(cameraPages);
                connect(cameraPages, &QComboBox::activated, this,
                        [this](int k) { focusLane(cameraPages->itemData(k).toInt(), true); });
                auto save = saveFrame = tool(h, "snap", "导出当前相机原帧");
                connect(save, &QPushButton::clicked, this, [this] {
                    int i = choose[1]->currentData().toInt();
                    focusLane(i, true);
                    if (saveCamera)
                        saveCamera();
                });
            }
            if (g == 0) {
                auto b = tool(h, "settings", "点云设置");
                b->setObjectName("cloudOptions");
            }
            auto expand = tool(h, "expand", "放大或还原");
            connect(expand, &QPushButton::clicked, this, [this, g] { isolate(groups[g]); });
            auto grid = new QGridLayout;
            grids[g] = grid;
            grid->setSpacing(2);
            wrap->addLayout(grid, 1);
            none[g] = text("此组通道已隐藏", "muted");
            none[g]->setAlignment(Qt::AlignCenter);
            grid->addWidget(none[g], 0, 0);
            if (!g)
                columns->addWidget(groups[g]);
            else
                right->addWidget(groups[g]);
        }
        columns->addWidget(right);
        right->setVisible(groups[1] || groups[2]);
        columns->setSizes(
            groups[0] ? QList<int>{std::clamp(int(window()->width() * .18), 228, 300), 680, 404}
                      : QList<int>{237, 1030});
        columns->setStretchFactor(0, 0);
        columns->setStretchFactor(1, 1);
        if (groups[0])
            columns->setStretchFactor(2, 1);
        right->setSizes({250, 222});
        for (size_t i = 0; i < data.lanes.size(); ++i) {
            auto &l = data.lanes[i];
            int g = groupFor(l);
            auto id = QString::fromStdString(l.name);
            auto card = new QWidget(groups[g]);
            auto layout = stack(card);
            auto info = text("", "time");
            info->setFixedHeight(23);
            info->setContentsMargins(7, 0, 4, 0);
            info->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
            info->installEventFilter(this);
            auto image = new Picture;
            image->waveform = g == 2;
            if (g == 2) {
                image->setToolTip("点击曲线定位源样本，滚轮缩放，放大后拖动平移");
                image->locate = [this, i](u64 row) { position(timeline.lanes[i].topic, row); };
            }
            image->setParent(card);
            image->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
            image->installEventFilter(this);
            auto gl = g == 0 ? new CloudView(gpu) : nullptr;
            if (gl) {
                image->hide();
                gl->installEventFilter(this);
                layout->addWidget(gl, 1);
            } else
                layout->addWidget(image, 1);
            layout->addWidget(info);
            info->hide();
            choose[g]->addItem(id, int(i));
            primary->addItem(id);
            auto band = new QFrame;
            band->setObjectName("channel");
            band->setFixedHeight(38);
            auto item = new QHBoxLayout(band);
            item->setContentsMargins(3, 1, 5, 1);
            items->addWidget(band);
            item->setSpacing(3);
            auto check = new QCheckBox;
            check->setObjectName("visibility");
            check->setChecked(true);
            check->setToolTip("控制显示，保留导出选择");
            check->setParent(band);
            check->hide();
            auto select = new QPushButton(
                symbol(QStringList{"box", "camera", "pulse"}[g],
                       QColor(g == 1 ? choose[g]->count() % 2 ? "#61a4ff" : "#b696ff" : tint(g))),
                " " + id);
            select->setObjectName("sensor");
            select->setCheckable(true);
            select->setToolTip(QString::fromStdString(src.topics[l.topic].name));
            select->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
            item->addWidget(select, 1);
            auto hz =
                timeline.timed && l.period ? QString::number(1e9 / l.period, 'g', 4) + " Hz" : "—";
            auto frequency = text(hz, "muted");
            frequency->setStyleSheet("color:#c6d1df;font:12px Consolas;");
            item->addWidget(frequency);
            auto toggle = tool(item, "eye", "控制显示，保留导出选择");
            connect(toggle, &QPushButton::clicked, check, &QCheckBox::toggle);
            connect(select, &QPushButton::toggled, band, [band](bool on) {
                band->setProperty("active", on);
                band->style()->unpolish(band);
                band->style()->polish(band);
                band->update();
            });
            toggle->setObjectName("eye");
            toggle->setStyleSheet("border:0;background:transparent;padding:0;");
            panels.push_back({card, info, image, gl, check, select, g});
            connect(check, &QCheckBox::toggled, this, [this] {
                arrange();
                refresh();
            });
            connect(select, &QPushButton::clicked, this, [this, i] { focusLane(int(i), true); });
        }
        for (int g : {0, 2})
            if (choose[g] && choose[g]->count() == 1)
                choose[g]->setProperty("plain", true),
                    choose[g]->setStyleSheet(
                        "QComboBox{border:none;color:#acb7c7;background:transparent;font:12px "
                        "Consolas;padding:0;}QComboBox::drop-down{width:0;}");
        if (mosaic)
            mosaic->setVisible(choose[1]->count() > 1);
        if (mosaic && (hasOrbvi || (!groups[0] && !groups[2])) && choose[1]->count() > 1) {
            QSignalBlocker skip(mosaic);
            mosaic->setChecked(true);
        }
        items->addSpacing(5);
        separator();
        auto props = new QHBoxLayout;
        items->addLayout(props);
        props->addWidget(text("通道属性", "section"), 1);
        auto scan = scanIcon = tool(props, "chart", "分析此通道");
        auto detail = tool(props, "info", "查看源记录");
        channelInfo->setParent(content);
        channelInfo->hide();
        attributes->setTextFormat(Qt::RichText);
        attributes->setTextInteractionFlags(Qt::TextSelectableByMouse);
        attributes->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        items->addWidget(attributes);
        scanButton = new QPushButton(symbol("chart", QColor("#44e5bc")), "  分析此通道");
        scanButton->setObjectName("link");
        scanButton->setFixedHeight(34);
        items->addWidget(scanButton);
        connect(scanButton, &QPushButton::clicked, scan, &QPushButton::click);
        items->addStretch();
        connect(detail, &QPushButton::clicked, this, [this] {
            if (inspect)
                inspect();
        });

        connect(scan, &QPushButton::clicked, this, [this] {
            if (analyze)
                analyze();
        });
        for (int g = 0; g < 3; ++g)
            if (choose[g])
                connect(choose[g], &QComboBox::activated, this,
                        [this, g](int) { focusLane(choose[g]->currentData().toInt(), true); });
        connect(primary, &QComboBox::activated, this, [this](int i) { focusLane(i, true); });
        if (groups[0]) {
            auto colorBy = new skin::Combo;
            colorBy->addItems({"按高度", "强度", "反射率", "线号", "距离", "单色"});
            headers[0]->insertWidget(4, colorBy);
            auto opts = groups[0]->findChild<QPushButton *>("cloudOptions");
            auto menu = new QMenu(opts);
            opts->setMenu(menu);
            auto form = new QWidget;
            auto fields = new QFormLayout(form);
            auto size = new QSpinBox;
            size->setRange(1, 10);
            size->setValue(2);
            fields->addRow("点径", size);
            auto stride = new skin::Combo;
            stride->addItems({"1", "2", "4", "8", "16"});
            fields->addRow("抽稀倍数", stride);
            auto gridOn = new QCheckBox("网格");
            gridOn->setChecked(true);
            fields->addRow(gridOn);
            auto lockFrame = new QCheckBox("固定中心和比例");
            lockFrame->setChecked(true);
            lockFrame->setToolTip(
                "默认使用首帧取景。可按适应窗口重新取景，取消勾选则跟随每帧范围。");
            fields->addRow(lockFrame);
            connect(lockFrame, &QCheckBox::toggled, this, [this](bool on) {
                for (auto &p : panels)
                    if (p.gl)
                        p.gl->lockFrame(on);
            });
            auto wa = new QWidgetAction(menu);
            wa->setDefaultWidget(form);
            menu->addAction(wa);
            connect(colorBy, &QComboBox::currentIndexChanged, this, [this](int k) {
                color = k;
                refresh();
            });
            connect(stride, &QComboBox::currentTextChanged, this, [this](QString k) {
                step = k.toInt();
                refresh();
            });
            auto style = [=] {
                for (auto &p : panels)
                    if (p.gl)
                        p.gl->style(gridOn->isChecked(), size->value());
            };
            connect(size, &QSpinBox::valueChanged, this, style);
            connect(gridOn, &QCheckBox::toggled, this, style);
            style();
            auto footer = new QHBoxLayout;
            fields->addRow(footer);
            auto viewMode = new skin::Combo;
            viewMode->addItems({"视角 · 复位", "俯视", "正视", "侧视"});
            footer->addWidget(viewMode);
            auto change = [this](int mode) {
                for (auto &p : panels)
                    if (p.gl)
                        p.gl->reset(mode);
            };
            connect(viewMode, &QComboBox::activated, this, change);
            auto fit = new QPushButton("适应窗口");
            footer->addWidget(fit);
            for (auto &channel : panels)
                if (channel.gl) {
                    auto rail = new QFrame(channel.gl);
                    rail->setObjectName("rail");
                    auto buttons = new QVBoxLayout(rail);
                    buttons->setContentsMargins(4, 4, 4, 4);
                    buttons->setSpacing(4);
                    auto target = tool(buttons, "target", "复位");
                    auto layers = tool(buttons, "brand", "切换视角");
                    auto grid = tool(buttons, "grid", "显示或隐藏网格");
                    connect(target, &QPushButton::clicked, this, [=] {
                        change(0);
                        viewMode->setCurrentIndex(0);
                    });
                    connect(layers, &QPushButton::clicked, this, [=] {
                        viewMode->setCurrentIndex((viewMode->currentIndex() + 1) % 4);
                        change(viewMode->currentIndex());
                    });
                    connect(grid, &QPushButton::clicked, gridOn, &QCheckBox::toggle);
                    rail->setFixedSize(37, 100);
                }
            connect(fit, &QPushButton::clicked, this, [change] { change(4); });
        }
        if (groups[2]) {
            auto axis = new skin::Combo;
            axis->addItems({"六轴", "加速度", "角速度", "模长"});
            axis->setCurrentIndex(2);
            axes = 2;
            headers[2]->insertWidget(4, axis);
            auto footer = row(bodies[2], 30);
            for (int i = 0; i < 3; i++) {
                auto cb = axisToggles[i] = new QPushButton(QStringList{"X", "Y", "Z"}[i]);
                cb->setCheckable(true);
                cb->setToolTip("切换此轴显示");
                cb->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
                cb->setChecked(true);
                cb->setStyleSheet("QPushButton{border:0;padding:0;background:transparent;color:#"
                                  "666e7b;font:13px Consolas;} QPushButton:checked{color:" +
                                  QStringList{"#ff6c76", "#44e5bc", "#66aaff"}[i] + ";}");
                footer->addWidget(cb, 1);
                connect(cb, &QPushButton::toggled, this, [this, i](bool on) {
                    if (on)
                        mask |= 1 << i;
                    else
                        mask &= ~(1 << i);
                    refresh();
                });
            }
            auto units = text("rad/s", "muted");
            footer->addWidget(units);
            connect(axis, &QComboBox::currentIndexChanged, this, [this, units](int i) {
                axes = i;
                units->setText(i == 1 ? "m/s²" : i == 2 ? "rad/s" : "m/s² · rad/s");
                refresh();
            });
        }
        QString key = "workspace/" + QString::number(bool(groups[0])) +
                      QString::number(bool(groups[1])) + QString::number(bool(groups[2]));
#ifndef STUDIO_UI_TEST
        QSettings prefs("SensorStudio", "Workbench");
        columns->restoreState(prefs.value(key + "/columns").toByteArray());
        right->restoreState(prefs.value(key + "/right").toByteArray());
        for (auto splitter : {columns, right})
            connect(splitter, &QSplitter::splitterMoved, this, [this, key] {
                if (!solo) {
                    QSettings store("SensorStudio", "Workbench");
                    store.setValue(key + "/columns", columns->saveState());
                    store.setValue(key + "/right", right->saveState());
                }
            });
#endif
        focusLane(groups[0] ? choose[0]->currentData().toInt() : 0, false);
        arrange();
        connect(&watcher, &QFutureWatcher<vector<Tile>>::finished, this, [this] {
            pending = false;
            if (active != revision) {
                refresh();
                return;
            }
            for (auto &item : watcher.result()) {
                auto &p = panels[item.lane];
                QString caption = item.note;
                auto prefix = QString::fromStdString(timeline.lanes[item.lane].name) + "  ·  ";
                if ((p.type != 1 || !mosaic || !mosaic->isChecked()) && caption.startsWith(prefix))
                    caption.remove(0, prefix.size());
                caption.replace("  ·  Δ ", "  Δ ").replace("   ", "  ");
                p.info->setText(caption);
                p.info->setToolTip(item.note);
                p.info->setVisible(item.note.contains("前帧过期") ||
                                   (p.gl ? !item.xyz.source : item.image.isNull()));
                const bool sameImage = p.type == 1 && !item.image.isNull() &&
                                       p.image->frameKey() == item.image.cacheKey() &&
                                       p.image->badge == item.badge && p.image->stamp == item.stamp;
                p.image->badge = item.badge;
                p.image->stamp = item.stamp;
                if (p.type == 1)
                    p.image->setToolTip(item.note);
                if (p.type == 2)
                    p.image->setToolTip(item.note + "\n点击曲线定位，滚轮缩放，拖动平移");
                if (p.gl)
                    p.gl->setToolTip(item.note +
                                     "\n左键旋转，右键平移，滚轮缩放，Shift + 单击查点");
                if (p.gl)
                    p.gl->updateCloud(item.xyz);
                else {
                    p.image->overlay = axes == 1 || axes == 2;
                    if (p.type == 2)
                        for (int k = 0; k < 3; ++k) {
                            auto b = axisToggles[k];
                            b->setEnabled(axes != 3);
                            b->setText(QString("━ %1  %2")
                                           .arg(QString("XYZ").mid(k, 1), item.readings[k]));
                        }
                    p.image->first = item.first;
                    p.image->count = item.count;
                    if (!sameImage)
                        p.image->setFrame(item.image);
                }
            }
            if (ready)
                ready();
            // Coalesce missed ticks. Submit the newest due position immediately
            // instead of waiting for another full 16 ms after a slow decode.
            if (tickDue && timer.isActive() && !pending)
                advancePlayback();
        });
        timelinePanel = panel();
        auto transport = stack(timelinePanel);
        box->addWidget(timelinePanel);
        timelinePanel->setVisible(timeline.timed);
        auto bar = row(transport, window()->height() > 870 ? 54 : 47);
        bar->setSpacing(10);
        auto lhs = new QHBoxLayout;
        lhs->setSpacing(10);
        lhs->addSpacing(6);
        clockLabel->setObjectName("clock");
        lhs->addWidget(clockLabel);
        lhs->addWidget(
            text("/  " + clockText(u64(timeline.times.back()) - timeline.times.front()), "time"));
        lhs->addStretch();
        bar->addLayout(lhs, 1);
        auto beginning = tool(bar, "skip", "回到起点");
        connect(beginning, &QPushButton::clicked, this, [this] {
            pause();
            slider->setValue(0);
        });
        auto prev = tool(bar, "prev", "上一个主通道样本");
        connect(prev, &QPushButton::clicked, this, [this] { jump(false); });
        play->setText("");
        play->setObjectName("circle");
        play->setFixedSize(35, 35);
        play->setIconSize(QSize(20, 20));
        play->setToolTip("播放 / 暂停");
        pause();
        bar->addWidget(play);
        auto next = tool(bar, "next", "下一个主通道样本");
        connect(next, &QPushButton::clicked, this, [this] { jump(true); });
        current->setObjectName("time");
        current->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        auto lanes = new QScrollArea;
        tracks = new Tracks(timeline, slider);
        lanes->setWidget(tracks);
        lanes->setWidgetResizable(true);
        lanes->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
        transport->addWidget(lanes, 1);
        auto loop = new QCheckBox("循环", this);
        loop->setObjectName("loop");
        loop->hide();
        auto repeat = tool(bar, "loop", "循环播放");
        repeat->setCheckable(true);
        connect(repeat, &QPushButton::toggled, loop, &QCheckBox::setChecked);
        connect(loop, &QCheckBox::toggled, repeat, &QPushButton::setChecked);
        bar->addWidget(text("│", "muted"));
        for (auto v : QStringList{"0.1", "0.5", "1", "2", "5", "10"})
            rate->addItem(v + "×", v);
        rate->setCurrentIndex(2);
        bar->addWidget(rate);
        auto rhs = new QHBoxLayout;
        rhs->addStretch();
        auto cut = new QPushButton(symbol("cut"), " 区间裁剪");
        cut->setObjectName("flat");
        cut->setCheckable(true);
        rhs->addWidget(cut);
        rhs->addWidget(text("│", "muted"));
        for (auto key : QStringList{"minus", "plus", "fit"}) {
            auto b = tool(rhs, key, key == "fit" ? "显示全部" : key == "plus" ? "放大" : "缩小");
            connect(b, &QPushButton::clicked, this, [this, key] {
                tracks->zoom(key == "fit" ? 1e8 : key == "plus" ? .5 : 2.);
            });
        }
        bar->addLayout(rhs, 1);
        auto edits = row(transport, 36);
        edits->parentWidget()->hide();
        primary->setToolTip("主通道，左右键步进");
        edits->addWidget(primary);
        clearSelection = new QPushButton("清除");
        edits->addWidget(clearSelection);
        edits->addWidget(current, 1);
        slider->setParent(this);
        slider->hide();
        connect(clearSelection, &QPushButton::clicked, this, [this] {
            syncRange("", "");
            if (rangeChanged)
                rangeChanged("", "");
        });
        slider->setRange(0, int(data.times.size() - 1));
        slider->setFocusPolicy(Qt::NoFocus);
        auto setIn = new QPushButton("I 起点"), setOut = new QPushButton("O 终点"),
             apply = new QPushButton("应用选区");
        setIn->setObjectName("rangeIn");
        setOut->setObjectName("rangeOut");
        apply->setObjectName("applyRange");
        for (auto b : {setIn, setOut, apply})
            edits->addWidget(b);
        tracks->pause = [this] { pause(); };
        tracks->setEdge = [this, setIn, setOut](int edge, ns t) {
            if (edge == 1)
                tracks->start = in = t;
            else
                tracks->end = out = t;
            auto b = edge == 1 ? setIn : setOut;
            b->setText(QString(edge == 1 ? "I  " : "O  ") +
                       QString::number(double(u64(t) - timeline.times.front()) / 1e9, 'f', 3) +
                       " s");
            b->setToolTip(QString::number(t) + " ns");
            tracks->update();
        };
        connect(setIn, &QPushButton::clicked, this,
                [this] { tracks->setEdge(1, timeline.times[slider->value()]); });
        connect(setOut, &QPushButton::clicked, this,
                [this] { tracks->setEdge(2, timeline.times[slider->value()]); });
        connect(apply, &QPushButton::clicked, this, [this] {
            if (in && out && *in < *out) {
                if (rangeChanged)
                    rangeChanged(QString::number(u64(*in) - timeline.times.front()),
                                 QString::number(u64(*out) - timeline.times.front()));
            } else
                current->setText("请先设置起点及更晚的终点");
        });
        auto controls = skin::row(transport, 36);
        controls->parentWidget()->hide();
        connect(cut, &QPushButton::toggled, this, [=](bool on) {
            edits->parentWidget()->setVisible(on);
            controls->parentWidget()->setVisible(on);
        });
        connect(clockLabel, &QPushButton::clicked, cut, &QPushButton::click);
        auto timeInput = new QLineEdit;
        timeInput->setMaximumWidth(215);
        timeInput->setPlaceholderText("相对秒或绝对纳秒");
        auto unit = new skin::Combo;
        unit->addItems({"相对秒", "绝对 ns"});
        controls->addWidget(timeInput);
        controls->addWidget(unit);
        auto go = new QPushButton("定位");
        controls->addWidget(go);
        auto locate = [=] {
            bool ok = false;
            ns target = 0;
            if (unit->currentIndex())
                target = timeInput->text().toLongLong(&ok);
            else {
                auto seconds = timeInput->text().toDouble(&ok);
                auto d = std::round(seconds * 1e9);
                ok = ok && d >= 0 && d < 0x1p63 && timeline.times.front() <= INT64_MAX - ns(d);
                if (ok)
                    target = timeline.times.front() + ns(d);
            }
            if (ok && target >= timeline.times.front() && target <= timeline.times.back())
                seek(target);
            else
                current->setText("时刻无效或超出数据范围");
        };
        connect(go, &QPushButton::clicked, this, locate);
        connect(timeInput, &QLineEdit::returnPressed, this, locate);
        for (ns seconds : {5, 15}) {
            auto b = new QPushButton("前后 " + QString::number(seconds) + " s");
            controls->addWidget(b);
            connect(b, &QPushButton::clicked, this, [this, seconds] {
                auto t = timeline.times[slider->value()];
                auto dt = seconds * 1000000000;
                tracks->setEdge(1, t < INT64_MIN + dt ? timeline.times.front()
                                                      : std::max(timeline.times.front(), t - dt));
                tracks->setEdge(2, t > INT64_MAX - dt ? timeline.times.back()
                                                      : std::min(timeline.times.back(), t + dt));
            });
        }
        auto fold = new QPushButton("收起轨道");
        controls->addWidget(fold);
        connect(fold, &QPushButton::clicked, this, [lanes, fold] {
            lanes->setVisible(lanes->isHidden());
            fold->setText(lanes->isHidden() ? "展开轨道" : "收起轨道");
        });
        controls->addStretch();
        auto instructions = new QLabel("滚轮缩放轨道   拖动绿线调整选区");
        instructions->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        controls->addWidget(instructions, 1, Qt::AlignRight);
        for (auto b : findChildren<QPushButton *>())
            b->setAutoDefault(false);
        connect(slider, &QSlider::sliderPressed, this, [this] { pause(); });
        connect(slider, &QSlider::valueChanged, this, [this] {
            pinned.reset();
            refresh();
        });
        connect(play, &QPushButton::clicked, this, [this, loop] {
            if (timer.isActive()) {
                pause();
                return;
            }
            if (slider->value() == slider->maximum())
                slider->setValue(0);
            if (loop->isChecked() && in && out && *in < *out &&
                (timeline.times[slider->value()] < *in || timeline.times[slider->value()] >= *out))
                slider->setValue(
                    int(std::lower_bound(timeline.times.begin(), timeline.times.end(), *in) -
                        timeline.times.begin()));
            base = slider->value();
            elapsed.start();
            timer.setTimerType(Qt::PreciseTimer);
            timer.start(16);
            play->setIcon(skin::symbol("pause", QColor("#072e26")));
        });
        connect(rate, &QComboBox::currentTextChanged, this, [this] { pause(); });
        advancePlayback = [this, loop] {
            tickDue = pending;
            if (pending)
                return;
            auto first = timeline.times[base];
            auto dt = elapsed.nsecsElapsed() * rate->currentData().toDouble();
            auto it = std::upper_bound(
                timeline.times.begin() + base, timeline.times.end(), dt,
                [first](double d, ns t) { return d < double(u64(t) - u64(first)); });
            auto next = int(it - timeline.times.begin() - 1);
            bool reached = out && timeline.times[next] >= *out;
            if (!reached)
                slider->setValue(next);
            if (it == timeline.times.end() || reached) {
                if (!loop->isChecked())
                    pause();
                else {
                    base = in ? int(std::lower_bound(timeline.times.begin(), timeline.times.end(),
                                                     *in) -
                                    timeline.times.begin())
                              : 0;
                    slider->setValue(base);
                    elapsed.restart();
                }
            }
        };
        connect(&timer, &QTimer::timeout, this, [this] { advancePlayback(); });
        for (auto b : findChildren<QComboBox *>())
            b->setFocusPolicy(Qt::ClickFocus);
        initialized = true;
        slider->setValue(slider->maximum() / 2);
        if (!pending)
            refresh();
    }
    ~View() { watcher.waitForFinished(); }
};
} // namespace viewport
