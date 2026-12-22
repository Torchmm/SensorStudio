#pragma once
#include "points.hpp"
#include "export.hpp"
#include <QtWidgets>
#include <iostream>
#include <QOpenGLFunctions>
#include <QOpenGLShaderProgram>
#include <QOpenGLBuffer>
#include <QOpenGLWidget>
namespace viewport {
using namespace studio;
struct Vertex {
    QVector3D position, color;
    u64 index;
};
struct Geometry {
    QVector<Vertex> vertices;
    std::shared_ptr<Frame> source;
    std::optional<ns> record;
    QVector3D center;
    float radius = 1;
    u64 total = 0;
    QString legend, minimum, maximum;
    bool gradient = false;
};
inline Geometry points(const Frame &f, int mode, int step) {
    PointView p(f);
    auto x = p.index("x"), y = p.index("y"), z = p.index("z");
    valid(x >= 0 && y >= 0 && z >= 0, "XYZ 字段不完整");
    int attr = mode == 1   ? p.index("intensity")
               : mode == 2 ? p.index("reflectivity")
               : mode == 3 ? p.index("ring")
                           : z;
    if (mode == 3 && attr < 0)
        attr = p.index("line");
    Geometry result;
    result.total = p.width * p.height;
    QVector3D lo, hi;
    float low = INFINITY, high = -INFINITY;
    auto stride = std::max<u64>(1, (result.total + 199999) / 200000) * step;
    for (u64 i = 0; i < result.total; i += stride) {
        QVector3D v(float(p.get(i, x)), float(p.get(i, y)), float(p.get(i, z)));
        if (!std::isfinite(v.lengthSquared()))
            continue;
        float value = mode == 4 ? v.length() : float(p.get(i, attr));
        if (std::isfinite(value)) {
            low = std::min(low, value);
            high = std::max(high, value);
        }
        if (result.vertices.empty())
            lo = hi = v;
        for (int j = 0; j < 3; j++) {
            lo[j] = std::min(lo[j], v[j]);
            hi[j] = std::max(hi[j], v[j]);
        }
        result.vertices.push_back({v, {value, 0, 0}, i});
    }
    result.center = (lo + hi) * .5f;
    result.radius = std::max(.01f, (hi - lo).length() * .5f);
    for (auto &v : result.vertices) {
        float a = v.color.x();
        if (mode == 5 || !std::isfinite(a) || high <= low) {
            v.color = {.24f, .88f, .76f};
            continue;
        }
        float r = (a - low) / (high - low);
        auto c = QColor::fromHsvF(.69f * (1 - r), .8f, 1.f);
        v.color = {float(c.redF()), float(c.greenF()), float(c.blueF())};
    }
    result.legend = QStringList{"高度", "强度", "反射率", "线号", "距离", "单色"}[mode];
    if (mode != 5) {
        if (attr < 0 || !std::isfinite(low))
            result.legend += " · 无有效值";
        else {
            result.minimum = QString::number(low, 'g', 4);
            result.maximum = QString::number(high, 'g', 4);
            result.gradient = high > low;
            if (!result.gradient)
                result.legend += "  " + result.minimum;
        }
    }
    return result;
}
struct Scene {
    Geometry cloud;
    QPointF anchor, offset;
    static constexpr float initialYaw = -56, initialPitch = -53;
    float yaw = initialYaw, pitch = initialPitch, zoom = 1;
    int size = 2;
    bool grid = true, lock = true;
    QVector3D center;
    float radius = 0;
    QMatrix4x4 rotation() const {
        QMatrix4x4 m;
        m.rotate(pitch, 1, 0, 0);
        m.rotate(yaw, 0, 0, 1);
        return m;
    }
    QMatrix4x4 matrix(QSize s) const {
        float w = std::max(1, s.width()), h = std::max(1, s.height());
        QMatrix4x4 m;
        m.translate(2 * offset.x() / w, -2 * offset.y() / h, 0);
        m.scale(zoom, zoom, 1);
        m.perspective(42, w / h, .025f, 150.f);
        m.translate(0, 0, -3.1f);
        m *= rotation();
        m.scale(1 / std::max(.01f, radius));
        m.translate(-center);
        return m;
    }
    void fit(QSize size) {
        if (cloud.vertices.isEmpty() || size.isEmpty())
            return;
        center = cloud.center;
        radius = cloud.radius;
        zoom = 1;
        offset = {};
        auto m = matrix(size);
        float left = 1e9f, right = -1e9f, bottom = 1e9f, top = -1e9f;
        for (const auto &v : cloud.vertices) {
            auto pos = m.map(v.position);
            left = std::min(left, pos.x());
            right = std::max(right, pos.x());
            bottom = std::min(bottom, pos.y());
            top = std::max(top, pos.y());
        }
        zoom = std::min(5.f, 1.78f / std::max({.001f, right - left, top - bottom}));
        offset = QPointF(-.25 * (left + right) * zoom * size.width(),
                         .25 * (top + bottom) * zoom * size.height());
    }
    void backdrop(QPainter &p, QSize s, const QMatrix4x4 &m) {
        p.fillRect(QRect({}, s), QColor("#0b141d"));
        if (!grid || radius <= 0)
            return;
        auto project = [&](float x, float y) {
            auto pt = m.map(center + QVector3D(x, y, 0) * radius);
            return QPointF((1 + pt.x()) * s.width() / 2, (1 - pt.y()) * s.height() / 2);
        };
        p.save();
        p.setRenderHint(QPainter::Antialiasing);
        for (int i = -10; i <= 10; i++) {
            p.setPen(QPen(QColor(i ? "#1c303d" : "#395365"), .8));
            float v = i / 10.f;
            p.drawLine(project(v, -1), project(v, 1));
            p.drawLine(project(-1, v), project(1, v));
        }
        p.restore();
    }
    void caption(QPainter &p) {
        p.save();
        p.setRenderHint(QPainter::Antialiasing);
        auto w = p.window().width(), h = p.window().height();
        p.setFont(QFont("Consolas", 10));
        auto count = QLocale(QLocale::English).toString(qulonglong(cloud.vertices.size()));
        if (cloud.vertices.size() != cloud.total)
            count += " / " + QString::number(cloud.total);
        count += " pts";
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(9, 19, 30, 210));
        p.drawRoundedRect(QRect(9, 9, p.fontMetrics().horizontalAdvance(count) + 18, 25), 5, 5);
        p.setPen(QColor("#d2e0ec"));
        p.drawText(18, 27, count);
        if (w >= 270 && h > 125 && !cloud.vertices.empty()) {
            p.setPen(Qt::NoPen);
            p.setPen(QColor("#c6d2dd"));
            if (cloud.gradient) {
                QLinearGradient ramp(0, h - 35, 0, h - 121);
                for (int i = 0; i <= 24; ++i)
                    ramp.setColorAt(i / 24., QColor::fromHsvF(.69 * (1 - i / 24.), .8, 1.));
                p.fillRect(w - 30, h - 121, 7, 86, ramp);
                p.drawText(w - 15 - p.fontMetrics().horizontalAdvance(cloud.maximum), h - 129,
                           cloud.maximum);
                p.drawText(w - 15 - p.fontMetrics().horizontalAdvance(cloud.minimum), h - 17,
                           cloud.minimum);
            } else
                p.drawText(w - 15 - p.fontMetrics().horizontalAdvance(cloud.legend), h - 16,
                           cloud.legend);
            auto rot = rotation();
            QPointF c(52, h - 52);
            for (int i = 0; i < 3; i++) {
                QVector3D v;
                v[i] = 1;
                auto dir = rot.mapVector(v);
                QPointF d(dir.x(), -dir.y());
                auto color = QColor(QStringList{"#ff967d", "#50debd", "#93b1ff"}[i]);
                p.setPen(QPen(color, 2));
                p.drawLine(c, c + d * 27);
                p.drawText(QRectF(c + d * 37 - QPointF(9, 10), QSizeF(18, 20)), Qt::AlignCenter,
                           QString("XYZ").mid(i, 1));
            }
        }
        p.restore();
    }
    void software(QPainter &p, QSize s, const QMatrix4x4 &m) {
        if (s.isEmpty())
            return;
        QImage pixels(s, QImage::Format_ARGB32_Premultiplied);
        pixels.fill(Qt::transparent);
        QVector<float> depth(qsizetype(s.width()) * s.height(), 1.f);
        for (auto &v : cloud.vertices) {
            auto pt = m * QVector4D(v.position, 1);
            if (pt.w() <= 0)
                continue;
            auto ndc = pt.toVector3DAffine();
            if (std::abs(ndc.x()) > 1 || std::abs(ndc.y()) > 1 || std::abs(ndc.z()) > 1)
                continue;
            int u = int((1 + ndc.x()) * s.width() / 2) - size / 2,
                w = int((1 - ndc.y()) * s.height() / 2) - size / 2;
            auto color =
                qRgb(int(v.color.x() * 255), int(v.color.y() * 255), int(v.color.z() * 255));
            for (int y = std::max(0, w); y < std::min(s.height(), w + size); y++)
                for (int x = std::max(0, u); x < std::min(s.width(), u + size); x++) {
                    auto &z = depth[y * s.width() + x];
                    if (ndc.z() < z) {
                        z = ndc.z();
                        pixels.setPixel(x, y, color);
                    }
                }
        }
        p.drawImage(0, 0, pixels);
    }
};
class SoftCloud : public QWidget {
  public:
    Scene scene;
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        auto m = scene.matrix(size());
        scene.backdrop(p, size(), m);
        scene.software(p, size(), m);
        scene.caption(p);
    }
};
class GpuCloud : public QOpenGLWidget, protected QOpenGLFunctions {
    QOpenGLShaderProgram program;
    QOpenGLBuffer buffer;
    bool ready = false;

  public:
    Scene scene;
    bool dirty = true;
    ~GpuCloud() {
        if (context()) {
            makeCurrent();
            buffer.destroy();
            program.removeAllShaders();
            doneCurrent();
        }
    }
    void initializeGL() override {
        initializeOpenGLFunctions();
        ready = program.addShaderFromSourceCode(
                    QOpenGLShader::Vertex,
                    "attribute vec3 pos; attribute vec3 rgb; uniform mat4 mvp; uniform float "
                    "diameter; varying vec3 tint; void "
                    "main(){gl_Position=mvp*vec4(pos,1.);gl_PointSize=diameter;tint=rgb;}") &&
                program.addShaderFromSourceCode(
                    QOpenGLShader::Fragment,
                    "varying highp vec3 tint; void main(){gl_FragColor=vec4(tint,1.);}") &&
                program.link() && buffer.create();
#ifdef STUDIO_UI_TEST
        std::cerr << "OpenGL renderer " << reinterpret_cast<const char *>(glGetString(GL_RENDERER))
                  << " shader " << ready << " " << program.log().toStdString() << std::endl;
#endif
        dirty = true;
    }
    void paintGL() override {
        QPainter p(this);
        auto m = scene.matrix(size());
        scene.backdrop(p, size(), m);
        if (ready) {
            p.beginNativePainting();
            glEnable(GL_DEPTH_TEST);
            glDepthMask(GL_TRUE);
            glClear(GL_DEPTH_BUFFER_BIT);
            if (!context()->isOpenGLES())
                glEnable(0x8642);
            program.bind();
            buffer.bind();
            if (dirty) {
                buffer.allocate(scene.cloud.vertices.constData(),
                                int(scene.cloud.vertices.size() * sizeof(Vertex)));
                dirty = false;
            }
            program.setUniformValue("mvp", m);
            program.setUniformValue("diameter", float(scene.size * devicePixelRatioF()));
            program.enableAttributeArray("pos");
            program.enableAttributeArray("rgb");
            program.setAttributeBuffer("pos", GL_FLOAT, offsetof(Vertex, position), 3,
                                       sizeof(Vertex));
            program.setAttributeBuffer("rgb", GL_FLOAT, offsetof(Vertex, color), 3, sizeof(Vertex));
            glDrawArrays(GL_POINTS, 0, int(scene.cloud.vertices.size()));
            program.disableAttributeArray("pos");
            program.disableAttributeArray("rgb");
            buffer.release();
            program.release();
            if (!context()->isOpenGLES())
                glDisable(0x8642);
            glDisable(GL_DEPTH_TEST);
            p.endNativePainting();
        } else
            scene.software(p, size(), m);
        scene.caption(p);
    }
};
class CloudView : public QWidget {
    GpuCloud *gpu = nullptr;
    SoftCloud *soft = nullptr;
    QWidget *surface = nullptr;
    Scene &scene() { return gpu ? gpu->scene : soft->scene; }

  public:
    CloudView(bool useGL) {
        auto layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        if (useGL)
            surface = gpu = new GpuCloud;
        else
            surface = soft = new SoftCloud;
        surface->setAttribute(Qt::WA_TransparentForMouseEvents);
        layout->addWidget(surface);
        setToolTip("左键旋转   右键平移   滚轮缩放   双击放大   Shift+左键查点");
    }
    void updateCloud(Geometry data) {
        if (data.source && scene().cloud.vertices.constData() == data.vertices.constData() &&
            scene().cloud.source == data.source)
            return;
        auto &s = scene();
#ifdef STUDIO_UI_TEST
        const auto priorMatrix = s.matrix(size());
        const bool fixed = s.lock && s.radius > 0;
#endif
        bool first = s.radius == 0 && !data.vertices.empty();
        if (!data.vertices.empty() && (!s.lock || s.radius == 0)) {
            s.center = data.center;
            s.radius = data.radius;
        }
        scene().cloud = std::move(data);
        if (first)
            s.fit(size());
#ifdef STUDIO_UI_TEST
        if (fixed && priorMatrix != s.matrix(size()))
            qFatal("cloud frame moved locked camera");
#endif
        if (gpu)
            gpu->dirty = true;
        surface->update();
    }
    void style(bool grid, int size) {
        scene().grid = grid;
        scene().size = size;
        surface->update();
    }
    void lockFrame(bool on) { scene().lock = on; }
    void reset(int view) {
        auto &s = scene();
        if (view != 4) {
            s.yaw = view == 0 ? Scene::initialYaw : view == 3 ? -90 : 0;
            s.pitch = view == 0 ? Scene::initialPitch : view == 1 ? 0 : -90;
        }
        s.fit(size());
        surface->update();
    }
    void mousePressEvent(QMouseEvent *e) override {
        auto &s = scene();
        s.anchor = e->position();
        if (!(e->modifiers() & Qt::ShiftModifier) || !s.cloud.source)
            return;
        auto m = s.matrix(size());
        float near = 1;
        const Vertex *hit = nullptr;
        for (auto &v : s.cloud.vertices) {
            auto clip = m * QVector4D(v.position, 1);
            if (clip.w() <= 0)
                continue;
            auto p = clip.toVector3DAffine();
            if (p.z() < -1 || p.z() > near)
                continue;
            QPointF pos((1 + p.x()) * width() / 2, (1 - p.y()) * height() / 2);
            if (QLineF(pos, s.anchor).length() <= std::max(4, s.size)) {
                hit = &v;
                near = p.z();
            }
        }
        if (hit)
            try {
                auto j = inspectPoint(*s.cloud.source, hit->index, s.cloud.record);
                QToolTip::showText(e->globalPosition().toPoint(), QString::fromStdString(j.dump(2)),
                                   this);
            } catch (std::exception &ex) {
                QToolTip::showText(e->globalPosition().toPoint(), QString::fromUtf8(ex.what()),
                                   this);
            }
    }
    void mouseMoveEvent(QMouseEvent *e) override {
        auto &s = scene();
        auto d = e->position() - s.anchor;
        s.anchor = e->position();
        if (e->buttons() & Qt::RightButton)
            s.offset += d;
        else {
            s.yaw += float(d.x() / 2);
            s.pitch += float(d.y() / 2);
        }
        surface->update();
    }
    void wheelEvent(QWheelEvent *e) override {
        auto &s = scene();
        auto old = s.zoom;
        s.zoom = std::clamp(old * float(std::pow(1.001, e->angleDelta().y())), .05f, 40.f);
        auto anchor = e->position() - QPointF(width() * .5, height() * .5);
        s.offset = anchor + (s.offset - anchor) * (s.zoom / old);
        surface->update();
    }
};
} // namespace viewport
