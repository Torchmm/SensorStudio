#pragma once
#include "theme.hpp"
namespace skin {
inline void rule(QBoxLayout *layout) {
    auto line = new QFrame;
    line->setFixedHeight(1);
    line->setStyleSheet("background:#2b3039;");
    layout->addWidget(line);
}
inline QLabel *muted(QString caption) {
    auto l = text(caption, "muted");
    l->setWordWrap(true);
    return l;
}
inline QFrame *block() {
    auto w = new QFrame;
    w->setObjectName("block");
    return w;
}
inline void field(QBoxLayout *parent, QString label, QWidget *control) {
    auto box = new QVBoxLayout;
    box->setSpacing(7);
    box->addWidget(text(label, "field"));
    box->addWidget(control);
    parent->addLayout(box, 1);
}
class Sheet : public QFrame {
  public:
    QHBoxLayout *head = new QHBoxLayout, *foot = new QHBoxLayout;
    QVBoxLayout *body = nullptr;
    QScrollArea *area = new QScrollArea;
    QPushButton *closeButton = new QPushButton;
    explicit Sheet(QString title, int width = 660, int height = 660) : ideal(width, height) {
        setObjectName("sheet");
        auto layout = stack(this);
        auto heading = text(title, "sheetTitle");
        head->setContentsMargins(22, 14, 20, 14);
        head->addWidget(heading, 1);
        closeButton->setObjectName("tool");
        closeButton->setFixedSize(34, 34);
        closeButton->setStyleSheet("min-height:32px;max-height:32px;");
        closeButton->setIcon(symbol("close"));
        closeButton->setToolTip("关闭 (Esc)");
        head->addWidget(closeButton);
        layout->addLayout(head);
        rule(layout);
        area->setFrameShape(QFrame::NoFrame);
        area->setWidgetResizable(true);
        area->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        auto content = new QWidget;
        body = new QVBoxLayout(content);
        body->setContentsMargins(22, 20, 22, 20);
        body->setSpacing(16);
        area->setWidget(content);
        layout->addWidget(area, 1);
        rule(layout);
        foot->setContentsMargins(22, 16, 22, 16);
        foot->setSpacing(10);
        layout->addLayout(foot);
    }
    QSize ideal;
};
class Shade : public QWidget {
    QPixmap background;
    QPointer<Sheet> sheet;
    void fit() {
        if (!sheet)
            return;
        QSize sz = sheet->ideal.boundedTo(QSize(int(width() * .94), int(height() * .9)));
        sheet->setGeometry((width() - sz.width()) / 2, (height() - sz.height()) / 2, sz.width(),
                           sz.height());
    }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::SmoothPixmapTransform);
        p.drawPixmap(rect(), background);
        p.fillRect(rect(), QColor(3, 6, 11, 182));
    }
    void resizeEvent(QResizeEvent *) override { fit(); }

  public:
    QLabel *hint = text("", "notice");
    QPushButton *stop = new QPushButton("取消任务");
    explicit Shade(QWidget *owner) : QWidget(owner) {
        hide();
        hint->setParent(this);
        stop->setParent(this);
        stop->hide();
        hint->hide();
    }
    Sheet *current() const { return sheet; }
    void notice(QString msg, bool busy = false) {
        hint->setText(hint->fontMetrics().elidedText(msg, Qt::ElideMiddle, width() - 160));
        hint->setToolTip(msg);
        hint->setGeometry(12, height() - 30, width() - 126, 28);
        stop->setGeometry(width() - 108, height() - 32, 98, 30);
        hint->setVisible(!msg.isEmpty());
        stop->setVisible(busy);
        hint->raise();
        stop->raise();
    }
    void showSheet(Sheet *w) {
        if (isHidden()) {
            auto owner = parentWidget();
            setGeometry(owner->rect());
            auto snap = owner->grab();
            background =
                snap.scaled(owner->size() / 7, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        }
        if (sheet)
            sheet->hide();
        sheet = w;
        w->setParent(this);
        fit();
        show();
        raise();
        w->show();
        w->raise();
        w->closeButton->setFocus();
        notice({});
    }
    void dismiss() {
        hide();
        if (sheet)
            sheet->hide();
        sheet = nullptr;
        background = {};
    }
};
class Style final : public QProxyStyle {
  public:
    void drawPrimitive(PrimitiveElement e, const QStyleOption *o, QPainter *p,
                       const QWidget *w = nullptr) const override {
        if (e == PE_IndicatorCheckBox || e == PE_IndicatorArrowDown || e == PE_IndicatorArrowUp) {
            p->save();
            p->setRenderHint(QPainter::Antialiasing);
            p->translate(o->rect.center() + QPointF(.5, .5));
            if (e == PE_IndicatorCheckBox) {
                bool on = o->state & State_On;
                p->setPen(QColor(on ? "#44e5bc" : "#536171"));
                p->setBrush(QColor(on ? "#44e5bc" : "#171e27"));
                p->drawRoundedRect(QRectF(-7, -7, 14, 14), 2, 2);
                if (on) {
                    p->setPen(
                        QPen(QColor("#144138"), 2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                    p->drawPolyline(QPolygon({{-4, 0}, {-1, 3}, {4, -3}}));
                }
            } else {
                p->setPen(QPen(QColor("#aebacc"), 1.25, Qt::SolidLine, Qt::RoundCap));
                if (e == PE_IndicatorArrowUp)
                    p->scale(1, -1);
                p->drawPolyline(QPolygon({{-3, -1}, {0, 2}, {3, -1}}));
            }
            p->restore();
            return;
        }
        QProxyStyle::drawPrimitive(e, o, p, w);
    }
};
class Wipe final : public QWidget {
    double split = .5;
    void mousePressEvent(QMouseEvent *e) override { mouseMoveEvent(e); }
    void mouseMoveEvent(QMouseEvent *e) override {
        if (e->buttons() & Qt::LeftButton) {
            split = std::clamp(e->position().x() / std::max(1, width()), 0., 1.);
            update();
        }
    }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setRenderHint(QPainter::SmoothPixmapTransform);
        QPainterPath mask;
        mask.addRoundedRect(rect(), 7, 7);
        p.setClipPath(mask);
        p.fillRect(rect(), QColor("#090d12"));
        if (a.isNull() || b.isNull()) {
            p.setPen(Qt::white);
            p.drawText(rect(), Qt::AlignCenter, "此档不可用");
            return;
        }
        auto target = QStyle::alignedRect(Qt::LeftToRight, Qt::AlignCenter,
                                          a.size().scaled(size(), Qt::KeepAspectRatio), rect());
        p.drawImage(target, heat ? diff : b);
        if (!heat && !raw) {
            auto x = qRound(width() * split);
            p.save();
            p.setClipRect(0, 0, x, height(), Qt::IntersectClip);
            p.drawImage(target, a);
            p.restore();
            p.setPen(QPen(Qt::white, 2));
            p.drawLine(x, 0, x, height());
            p.setBrush(QColor(12, 20, 30, 231));
            p.setPen(QColor("#98a5b5"));
            p.drawEllipse(QPoint(x, height() / 2), 17, 17);
            p.translate(x, height() / 2);
            p.setPen(Qt::white);
            p.drawLine(-7, 0, 7, 0);
            for (int sign : {-1, 1})
                for (int y : {-3, 3})
                    p.drawLine(7 * sign, 0, 4 * sign, y);
            p.resetTransform();
        }
        for (int k = 0; k < 2; ++k) {
            QRect r(k ? width() - 108 : 10, 10, 98, 25);
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(11, 16, 24, 220));
            p.drawRoundedRect(r, 5, 5);
            p.setPen(QColor(k ? "#44e5bc" : "#e8edf4"));
            p.drawText(r, Qt::AlignCenter, k ? (heat ? "绝对差 × 8" : label) : "原图");
        }
    }

  public:
    QImage a, b, diff;
    bool heat = false, raw = false;
    QString label;
    Wipe() {
        setCursor(Qt::SplitHCursor);
        setMinimumHeight(300);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    }
};
class TopicStyle : public QStyledItemDelegate {
  public:
    using QStyledItemDelegate::QStyledItemDelegate;
    void paint(QPainter *p, const QStyleOptionViewItem &opt,
               const QModelIndex &idx) const override {
        p->save();
        auto r = opt.rect;
        if (opt.state & QStyle::State_Selected)
            p->fillRect(r, QColor("#193831"));
        p->setPen(QColor("#303742"));
        p->drawLine(r.bottomLeft(), r.bottomRight());
        p->setRenderHint(QPainter::Antialiasing);
        if (idx.column() == 0) {
            auto pos = QRect(r.left() + 10, r.center().y() - 8, 16, 16);
            bool on = idx.data(Qt::CheckStateRole).toInt() == Qt::Checked;
            p->setPen(QColor(on ? "#44e5bc" : "#626d7b"));
            p->setBrush(QColor(on ? "#44e5bc" : "#13181f"));
            p->drawRoundedRect(pos, 2, 2);
            if (on) {
                p->setPen(QPen(QColor("#123a2c"), 2.3));
                p->drawPolyline(
                    QPolygon({pos.topLeft() + QPoint(3, 8), pos.topLeft() + QPoint(7, 12),
                              pos.topLeft() + QPoint(13, 4)}));
            }
        } else {
            auto value = idx.data().toString();
            if (idx.column() == 4) {
                auto status = idx.siblingAtColumn(6);
                auto box = QRect(r.left() + 6, r.center().y() - 15, r.width() - 14, 30);
                p->setPen(
                    QColor(status.data().toString().contains("非法") ? "#ff776f" : "#353d49"));
                p->setBrush(QColor("#212730"));
                p->drawRoundedRect(box, 5, 5);
                r = box;
            }
            auto ink = idx.data(Qt::ForegroundRole);
            p->setPen(ink.isValid() ? qvariant_cast<QBrush>(ink).color() : QColor("#e8edf4"));
            p->drawText(r.adjusted(7, 0, -4, 0), Qt::AlignVCenter | Qt::AlignLeft,
                        opt.fontMetrics.elidedText(value, Qt::ElideMiddle, r.width() - 12));
        }
        p->restore();
    }
    bool editorEvent(QEvent *e, QAbstractItemModel *model, const QStyleOptionViewItem &opt,
                     const QModelIndex &idx) override {
        if (idx.column() == 0 && e->type() == QEvent::MouseButtonRelease &&
            static_cast<QMouseEvent *>(e)->button() == Qt::LeftButton &&
            (idx.flags() & Qt::ItemIsUserCheckable))
            return model->setData(
                idx,
                idx.data(Qt::CheckStateRole).toInt() == Qt::Checked ? Qt::Unchecked : Qt::Checked,
                Qt::CheckStateRole);
        return QStyledItemDelegate::editorEvent(e, model, opt, idx);
    }
};
} // namespace skin
