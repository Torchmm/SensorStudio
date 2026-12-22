#pragma once
#include "source.hpp"
#include <QtWidgets>
namespace panels {
using namespace studio;
class Trend : public QWidget {
    struct Point {
        double x, y;
        u64 row = UINT64_MAX;
    };
    QString title, axis;
    QVector<Point> values;
    double left = 0, fraction = 1, origin = 0;
    int hover = -1;
    bool integerAxis = true;
    bool bars = false, dragging = false, suppress = false;
    QPointF anchor;
    QTimer click;
    QRectF plotRect() const { return QRectF(72, 32, width() - 90, height() - 59); }
    double span() const { return std::max(1e-9, values.last().x - values.first().x); }
    double start() const { return values.first().x + span() * left; }
    double project(double x) const {
        auto r = plotRect();
        return values.first().x == values.last().x
                   ? r.center().x()
                   : r.left() + (x - start()) / (span() * fraction) * r.width();
    }
    double low = 0, high = 1;
    double y(double v) const {
        return plotRect().bottom() - (v - low) / (high - low) * plotRect().height();
    }
    int nearest(QPointF pos) const {
        if (values.empty() || !plotRect().adjusted(-5, -5, 5, 5).contains(pos))
            return -1;
        double best = 1e30;
        int found = -1;
        auto center =
            start() + (pos.x() - plotRect().left()) * span() * fraction / plotRect().width();
        auto it = std::lower_bound(values.begin(), values.end(), center,
                                   [](auto a, double x) { return a.x < x; });
        int i = int(it - values.begin());
        for (int k = std::max(0, i - 3); k < std::min(int(values.size()), i + 3); ++k) {
            auto &v = values[k];
            auto d = std::abs(project(v.x) - pos.x());
            if (d > 18)
                continue;
            double score = d + std::abs(y(v.y) - pos.y()) * .025;
            if (score < best) {
                best = score;
                found = k;
            }
        }
        return found;
    }

  public:
    std::function<void(u64)> locate;
    Trend() {
        setMinimumHeight(130);
        setMouseTracking(true);
        setCursor(Qt::CrossCursor);
        setToolTip("悬停读数 · 单击样本定位 · 滚轮缩放 · 拖动平移 · 双击恢复");
        click.setSingleShot(true);
    }
    void reset() {
        click.stop();
        hover = -1;
        left = 0;
        fraction = 1;
        update();
    }
    void leaveEvent(QEvent *) override {
        hover = -1;
        update();
    }
    void mouseDoubleClickEvent(QMouseEvent *) override {
        suppress = true;
        reset();
    }
    void mousePressEvent(QMouseEvent *e) override {
        anchor = e->position();
        origin = left;
        dragging = false;
        suppress = false;
    }
    void mouseMoveEvent(QMouseEvent *e) override {
        if (e->buttons() & Qt::LeftButton) {
            double delta = e->position().x() - anchor.x();
            if (std::abs(delta) > 3)
                dragging = true;
            if (dragging) {
                click.stop();
                hover = -1;
                left =
                    std::clamp(origin - delta * fraction / plotRect().width(), 0., 1. - fraction);
            }
        } else
            hover = nearest(e->position());
        update();
    }
    void mouseReleaseEvent(QMouseEvent *e) override {
        if (e->button() != Qt::LeftButton || dragging || suppress)
            return;
        hover = nearest(e->position());
        update();
        if (hover < 0 || values[hover].row == UINT64_MAX)
            return;
        auto row = values[hover].row;
        click.disconnect(this);
        connect(&click, &QTimer::timeout, this, [this, row] {
            if (locate)
                locate(row);
        });
        click.start(QApplication::doubleClickInterval());
    }
    void wheelEvent(QWheelEvent *e) override {
        if (values.size() < 2 || values.first().x == values.last().x)
            return;
        auto r = plotRect();
        auto at = std::clamp((e->position().x() - r.left()) / r.width(), 0., 1.);
        double next = std::clamp(fraction * std::pow(.997, e->angleDelta().y()), .001, 1.);
        left = std::clamp(left + (fraction - next) * at, 0., 1. - next);
        fraction = next;
        hover = -1;
        click.stop();
        update();
    }
    void set(const Json &j, int mode, QString label) {
        title = label;
        axis =
            QStringList{"源行", "间隔 ms", "秒", "秒", "灰度", "源序号", "源序号", "源序号"}[mode];
        integerAxis = mode != 1;
        bars = mode == 1 || mode == 4;
        values.clear();
        if (mode == 0) {
            auto &rows = j.at("interval_extrema_rows");
            int i = 0;
            for (auto &v : j.at("interval_envelope_ns")) {
                for (int k = 0; k < 2; ++k) {
                    auto row = rows[i][k].get<u64>();
                    if (!k || rows[i][0] != rows[i][1])
                        values.push_back({double(row), v[k + 1].get<double>() / 1e6, row});
                }
                ++i;
            }
        } else if (mode == 1) {
            for (auto &v : j.at("interval_histogram_ns").items())
                values.push_back({std::stod(v.key()) / 1e6, v.value().get<double>()});
        } else if (mode == 2 || mode == 3) {
            for (auto &v : j.at("per_second"))
                values.push_back(
                    {double(integer(v.at("second"))),
                     mode == 2 ? v.at("messages").get<double>() : double(integer(v.at("bytes"))),
                     v.at("first_row").get<u64>()});
        } else if (mode == 4) {
            if (j.contains("gray_histogram_8bit"))
                for (auto &v : j.at("gray_histogram_8bit"))
                    values.push_back({double(values.size()), v.get<double>()});
        } else if (j.contains("frames")) {
            auto key = mode == 5 ? "sharpness" : mode == 6 ? "gray_mean" : "points";
            for (auto &v : j.at("frames"))
                if (v.contains(key) && v.at(key).is_number())
                    values.push_back({double(integer(v.at("ordinal"))), v.at(key).get<double>(),
                                      v.at("row").get<u64>()});
        }
        std::stable_sort(values.begin(), values.end(), [](auto &a, auto &b) { return a.x < b.x; });
        reset();
    }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.fillRect(rect(), QColor("#15191f"));
        p.setPen(QColor("#a0b7ce"));
        if (values.empty()) {
            p.drawText(rect(), Qt::AlignCenter, "此通道无相应数据");
            return;
        }
        auto r = plotRect();
        auto first = std::lower_bound(values.begin(), values.end(), start(),
                                      [](auto v, double x) { return v.x < x; });
        auto last = std::upper_bound(first, values.end(), start() + span() * fraction,
                                     [](double x, auto v) { return x < v.x; });
        low = 0;
        high = 0;
        for (auto i = first; i != last; ++i) {
            low = std::min(low, i->y);
            high = std::max(high, i->y);
        }
        if (low == high)
            high = low + 1;
        p.drawText(12, 19, title + (bars ? "   ·   次数" : ""));
        p.drawText(QRectF(0, 0, width() - 14, 26), Qt::AlignRight | Qt::AlignVCenter,
                   axis + "    ×" + QString::number(1 / fraction, 'g', 3));
        auto tick = [](double raw) {
            double scale = std::pow(10., std::floor(std::log10(raw)));
            double value = raw / scale;
            return scale * (value <= 1 ? 1 : value <= 2 ? 2 : value <= 5 ? 5 : 10);
        };
        double stepY = tick((high - low) / std::max(2, int(r.height() / 23)));
        if (bars)
            stepY = std::max(stepY, 1.);
        low = std::floor(low / stepY) * stepY;
        high = std::ceil(high / stepY) * stepY;
        for (int i = 0; i <= int(std::round((high - low) / stepY)); i++) {
            double a = low + stepY * i;
            if (std::abs(a) < stepY * 1e-8)
                a = 0;
            p.setPen(QColor(a == 0 ? "#435768" : "#213343"));
            p.drawLine(QPointF(r.left(), y(a)), QPointF(r.right(), y(a)));
            p.setPen(QColor("#97adc5"));
            p.drawText(QRectF(0, y(a) - 10, 65, 20), Qt::AlignRight | Qt::AlignVCenter,
                       QString::number(a, 'g', 5));
        }
        double stepX = tick(span() * fraction /
                            std::max(1, int(r.width() / (std::abs(start()) > 1e7 ? 128 : 76))));
        if (integerAxis)
            stepX = std::max(1., stepX);
        double firstTick = std::ceil(start() / stepX) * stepX;
        for (int i = 0; i <= int(std::ceil(span() * fraction / stepX)); ++i) {
            auto value = firstTick + i * stepX;
            if (value > start() + span() * fraction)
                break;
            double x = project(value);
            auto label = QString::number(value, integerAxis ? 'f' : 'g', integerAxis ? 0 : 6);
            p.setPen(QColor("#192c3b"));
            p.drawLine(QPointF(x, r.top()), QPointF(x, r.bottom()));
            p.setPen(QColor("#97adc5"));
            auto size = p.fontMetrics().horizontalAdvance(label) + 4;
            p.drawText(QRectF(std::max(0., std::min(x - size * .5, double(width() - size))),
                              r.bottom() + 4, size, 20),
                       Qt::AlignHCenter, label);
        }
        p.save();
        p.setClipRect(r.adjusted(-4, -4, 4, 4));
        p.setRenderHint(QPainter::Antialiasing);
        QPolygonF line;
        for (auto i = first; i != last; ++i)
            line << QPointF(project(i->x), y(i->y));
        p.setPen(QPen(QColor("#43d9bb"), 1.6));
        if (bars) {
            for (auto v : line)
                p.drawLine(v, QPointF(v.x(), r.bottom()));
        } else {
            p.drawPolyline(line);
            if (line.size() < r.width() / 4) {
                p.setPen(QPen(QColor("#6ce9ce"), 4, Qt::SolidLine, Qt::RoundCap));
                p.drawPoints(line);
            }
        }
        p.restore();
        if (hover >= 0) {
            auto &v = values[hover];
            QPointF pt(project(v.x), y(v.y));
            p.setPen(QPen(QColor("#ffbc68"), 1, Qt::DashLine));
            p.drawLine(QPointF(pt.x(), r.top()), QPointF(pt.x(), r.bottom()));
            p.setBrush(QColor("#ffbc68"));
            p.drawEllipse(pt, 4., 4.);
            p.setPen(QColor("#ffd692"));
            p.drawText(QRectF(0, 0, width(), 26), Qt::AlignCenter,
                       axis + "  " + QString::number(v.x, 'g', 14) + "     ·     " +
                           QString::number(v.y, 'g', 9) + (bars ? " 次" : ""));
        }
    }
};
} // namespace panels
