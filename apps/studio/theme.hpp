#pragma once
#include <QtWidgets>
namespace skin {
inline QString clockText(qulonglong ns) {
    auto ms = ns / 1000000;
    return QString("%1:%2:%3.%4")
        .arg(ms / 3600000, 2, 10, QChar('0'))
        .arg(ms / 60000 % 60, 2, 10, QChar('0'))
        .arg(ms / 1000 % 60, 2, 10, QChar('0'))
        .arg(ms % 1000, 3, 10, QChar('0'));
}
class Combo : public QComboBox {
  public:
    using QComboBox::QComboBox;
    void paintEvent(QPaintEvent *event) override {
        QComboBox::paintEvent(event);
        if (!isEnabled() || property("plain").toBool())
            return;
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(QPen(QColor("#acbac9"), 1.2, Qt::SolidLine, Qt::RoundCap));
        p.translate(width() - 13, height() / 2);
        p.drawPolyline(QPolygon({{-3, -1}, {0, 2}, {3, -1}}));
    }
};
inline QIcon symbol(QString name, QColor tint = QColor("#aebac9")) {
    QPixmap pix(48, 48);
    pix.fill(Qt::transparent);
    QPainter p(&pix);
    p.scale(2, 2);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(tint, 1.65, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    auto line = [&](std::initializer_list<QPointF> pts) {
        QPolygonF v;
        for (auto a : pts)
            v << a;
        p.drawPolyline(v);
    };
    if (name == "brand") {
        p.setPen(QPen(tint, 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        line({{2, 8}, {12, 2}, {22, 8}, {12, 14}, {2, 8}});
        line({{2, 12}, {12, 18}, {22, 12}});
        line({{2, 16}, {12, 22}, {22, 16}});
        p.setBrush(tint);
        p.setPen(Qt::NoPen);
        p.drawPolygon(QPolygon({{8, 8}, {12, 6}, {16, 8}, {12, 10}}));
    } else if (name == "close") {
        p.drawLine(5, 5, 19, 19);
        p.drawLine(5, 19, 19, 5);
    } else if (name == "info") {
        p.drawEllipse(2, 2, 20, 20);
        p.drawLine(12, 11, 12, 17);
        p.drawPoint(12, 7);
    } else if (name == "grid") {
        p.drawRect(3, 3, 18, 18);
        for (int a : {9, 15}) {
            p.drawLine(3, a, 21, a);
            p.drawLine(a, 3, a, 21);
        }
    } else if (name == "target") {
        p.drawEllipse(5, 5, 14, 14);
        for (int i = 0; i < 4; ++i) {
            p.drawLine(12, 2, 12, 7);
            p.translate(24, 0);
            p.rotate(90);
        }
    } else if (name == "fit") {
        p.drawLine(3, 4, 3, 20);
        p.drawLine(21, 4, 21, 20);
        p.drawLine(6, 12, 18, 12);
        line({{9, 9}, {6, 12}, {9, 15}});
        line({{15, 9}, {18, 12}, {15, 15}});
    } else if (name == "cut") {
        p.drawEllipse(2, 3, 7, 7);
        p.drawEllipse(2, 14, 7, 7);
        p.drawLine(8, 8, 21, 20);
        p.drawLine(8, 16, 21, 4);
    } else if (name == "plus" || name == "minus") {
        p.drawEllipse(3, 3, 14, 14);
        p.drawLine(15, 15, 21, 21);
        p.drawLine(7, 10, 13, 10);
        if (name == "plus")
            p.drawLine(10, 7, 10, 13);
    } else if (name == "loop") {
        line({{3, 11}, {3, 7}, {19, 7}, {15, 3}});
        p.drawLine(19, 7, 15, 11);
        line({{21, 13}, {21, 17}, {5, 17}, {9, 21}});
        p.drawLine(5, 17, 9, 13);
    } else if (name == "skip") {
        line({{19, 5}, {8, 12}, {19, 19}, {19, 5}});
        p.drawLine(4, 5, 4, 19);
    } else if (name == "snap") {
        for (int i = 0; i < 4; ++i) {
            line({{3, 7}, {3, 3}, {7, 3}});
            p.translate(24, 0);
            p.rotate(90);
        }
        p.drawEllipse(7, 7, 10, 10);
    } else if (name == "ok") {
        p.drawEllipse(2, 2, 20, 20);
        line({{7, 12}, {11, 16}, {17, 8}});
    } else if (name == "chart") {
        line({{3, 3}, {3, 21}, {21, 21}});
        p.drawLine(8, 16, 8, 11);
        p.drawLine(13, 16, 13, 5);
        p.drawLine(18, 16, 18, 8);
    } else if (name == "box") {
        line({{3, 7}, {12, 2}, {21, 7}, {21, 17}, {12, 22}, {3, 17}, {3, 7}, {12, 12}, {21, 7}});
        p.drawLine(12, 12, 12, 22);
    } else if (name == "camera") {
        line(
            {{4, 7}, {7, 7}, {9, 4}, {15, 4}, {17, 7}, {21, 7}, {21, 20}, {3, 20}, {3, 7}, {4, 7}});
        p.drawEllipse(QPointF(12, 13), 4, 4);
    } else if (name == "pulse")
        line({{2, 12}, {7, 12}, {10, 4}, {14, 20}, {17, 12}, {22, 12}});
    else if (name == "view") {
        p.drawRoundedRect(3, 3, 18, 18, 2, 2);
        p.drawLine(9, 3, 9, 21);
        p.drawLine(9, 12, 21, 12);
    } else if (name == "swap") {
        line({{3, 7}, {21, 7}, {17, 3}});
        line({{21, 17}, {3, 17}, {7, 21}});
    } else if (name == "compare-old") {
        p.drawRoundedRect(3, 5, 18, 14, 2, 2);
        p.drawLine(12, 2, 12, 22);
    } else if (name == "import" || name == "export") {
        if (name == "export") {
            p.translate(0, 24);
            p.scale(1, -1);
        }
        p.drawLine(12, 3, 12, 15);
        line({{7, 10}, {12, 15}, {17, 10}});
        line({{3, 15}, {3, 20}, {21, 20}, {21, 15}});
    } else if (name == "expand") {
        for (int i = 0; i < 4; i++) {
            line({{4, 9}, {4, 4}, {9, 4}});
            p.translate(24, 0);
            p.rotate(90);
        }
    } else if (name == "eye") {
        p.drawEllipse(QPointF(12, 12), 3, 3);
        QPainterPath path;
        path.moveTo(2, 12);
        path.quadTo(12, -2, 22, 12);
        path.quadTo(12, 26, 2, 12);
        p.drawPath(path);
    } else if (name == "settings" || name == "compare") {
        for (int y : {6, 12, 18}) {
            int x = y == 12 ? 16 : 8;
            p.drawLine(3, y, x - 2, y);
            p.drawLine(x + 2, y, 21, y);
            p.drawEllipse(QPointF(x, y), 2, 2);
        }
    } else if (name == "play") {
        p.setBrush(tint);
        p.drawPolygon(QPolygon({{7, 4}, {20, 12}, {7, 20}}));
    } else if (name == "pause") {
        p.drawLine(8, 5, 8, 19);
        p.drawLine(16, 5, 16, 19);
    } else if (name == "prev" || name == "next") {
        if (name == "prev") {
            p.translate(24, 0);
            p.scale(-1, 1);
        }
        p.setBrush(tint);
        p.drawPolygon(QPolygon({{6, 5}, {17, 12}, {6, 19}}));
    } else if (name == "db") {
        p.drawEllipse(QPointF(12, 6), 8, 3);
        p.drawLine(4, 6, 4, 18);
        p.drawLine(20, 6, 20, 18);
        for (int y : {9, 15})
            p.drawArc(4, y, 16, 6, 180 * 16, 180 * 16);
    } else if (name == "help") {
        p.drawEllipse(3, 3, 18, 18);
        p.setFont(QFont("Segoe UI", 11, QFont::Bold));
        p.drawText(QRect(0, 0, 24, 24), Qt::AlignCenter, "?");
    } else if (name == "folder") {
        line({{3, 6}, {10, 6}, {12, 8}, {21, 8}, {21, 19}, {3, 19}, {3, 6}});
    }
    p.end();
    return QIcon(pix);
}
inline QLabel *icon(QString name, QColor tint) {
    auto l = new QLabel;
    l->setPixmap(symbol(name, tint).pixmap(18, 18));
    return l;
}
inline QLabel *text(QString s, QString id = "") {
    auto l = new QLabel(s);
    l->setObjectName(id);
    l->setTextFormat(Qt::PlainText);
    return l;
}
inline QFrame *panel() {
    auto p = new QFrame;
    p->setObjectName("panel");
    return p;
}
inline QHBoxLayout *row(QVBoxLayout *box, int height = 38) {
    auto bar = new QFrame;
    bar->setObjectName("bar");
    bar->setFixedHeight(height);
    auto layout = new QHBoxLayout(bar);
    layout->setContentsMargins(10, 3, 9, 3);
    layout->setSpacing(6);
    box->addWidget(bar);
    return layout;
}
inline QVBoxLayout *stack(QWidget *w) {
    auto l = new QVBoxLayout(w);
    l->setContentsMargins(1, 1, 1, 1);
    l->setSpacing(0);
    return l;
}
inline QPushButton *tool(QBoxLayout *box, QString key, QString hint) {
    auto b = new QPushButton;
    b->setIcon(symbol(key));
    b->setToolTip(hint);
    b->setObjectName("tool");
    b->setFixedSize(27, 27);
    box->addWidget(b);
    return b;
}
inline QString css() {
    return R"(
QWidget{font:13px 'Microsoft YaHei UI';color:#dce4ef;background:transparent;selection-background-color:#20504a;}
QWidget#studio,QDialog,QMessageBox{background:#0a0d12;}
QWidget#header,QFrame#bar{background:#171c23;border-bottom:1px solid #2b3039;}
QFrame#panel{border:1px solid #2b323d;border-radius:8px;background:#15191f;}
QLabel#brand{font:bold 20px 'Segoe UI';color:#f4f7fb;}
QLabel#section{font-weight:600;font-size:14px;color:#eef2f8;}
QLabel#hero{font-weight:600;font-size:20px;color:#f0f3fa;}
QLabel#muted{color:#96a1b1;font-size:12px;}
QLabel#time{color:#d5deeb;font:13px Consolas;}
QMenu,QComboBox QAbstractItemView{background:#1a2129;border:1px solid #344050;padding:5px;}
QMenu::item{padding:7px 18px;}QMenu::item:selected{background:#203c3b;}
QPushButton,QToolButton,QComboBox,QLineEdit,QSpinBox,QDoubleSpinBox{background:#212730;padding:4px 8px;border:1px solid #343e49;border-radius:5px;min-height:18px;}
QComboBox,QSpinBox,QDoubleSpinBox{padding:3px 5px;}
QPushButton:hover,QToolButton:hover,QLineEdit:focus,QComboBox:hover{border-color:#4ab9a4;background:#263a3e;}
QPushButton#tab{padding:6px 10px;border:none;background:transparent;color:#aeb8c6;}
QPushButton#tab:hover{color:#ffffff;background:#232c36;}
QPushButton#tab:checked,QPushButton#sensor:checked,QPushButton#link{color:#53e7c3;border:1px solid #2d574f;background:#18352f;}
QPushButton#sensor{border:1px solid transparent;padding:5px 6px;text-align:left;background:transparent;}
QPushButton#sensor:hover{background:#202832;}
QPushButton#tool{background:transparent;border:none;padding:2px;}QPushButton#tool:hover{background:#303c48;}
QPushButton#export{background:#44e5bc;color:#072e26;border-color:#44e5bc;font-weight:600;}
QPushButton#export:hover{background:#83f5d7;}
QPushButton:disabled,QPushButton#export:disabled,QComboBox:disabled{background:#1b2027;color:#687786;border-color:#2b3039;}
QTableWidget,QPlainTextEdit,QListWidget{background:#13181f;border:1px solid #2b333e;border-radius:5px;gridline-color:#28313c;selection-background-color:#20433f;}
QTableWidget::item{padding:3px;}
QHeaderView::section{background:#202731;color:#aebecf;padding:7px;border:none;}
QPlainTextEdit{font:13px Consolas;padding:8px;}
QSplitter::handle{background:#0a0d12;}QSplitter::handle:hover{background:#34776d;}
QScrollArea{border:none;}QScrollBar:vertical{width:8px;background:#12171d;}QScrollBar::handle:vertical{background:#35414f;border-radius:3px;min-height:16px;}QScrollBar::add-line:vertical,QScrollBar::sub-line:vertical{height:0;}
QCheckBox::indicator,QTableWidget::indicator{width:15px;height:15px;}
QSlider::groove:horizontal{background:#344151;height:4px;border-radius:2px;}
QSlider::sub-page:horizontal{background:#3fc8a5;border-radius:2px;}
QSlider::handle:horizontal{background:#58ecc8;border-radius:6px;width:12px;margin:-4px 0;}
QWidget#header{background:#14181e;border-bottom:1px solid #2b3039;}
QFrame#bar{background:#191e25;border-bottom:1px solid #2b3039;}
QFrame#panel{background:#15191f;border:1px solid #2b3039;border-radius:9px;}
QPushButton#tab,QPushButton#tab:disabled{background:transparent;padding:0 14px;border:0;border-bottom:2px solid transparent;border-radius:0;font-size:14px;color:#aab5c5;}
QPushButton#tab:hover{background:#1e242c;color:white;}
QPushButton#tab:checked{background:#152426;border:0;border-bottom:2px solid #44e5bc;color:#44e5bc;}
QPushButton#tool:checked{background:#193831;color:#44e5bc;border:none;}
QFrame#sheet,QDialog#sheet{border:1px solid #3b4553;border-radius:13px;background:#181d25;}
QFrame#sheet QPushButton,QDialog#sheet QPushButton,QPushButton#mainButton{padding:5px 12px;min-height:22px;font-size:14px;border-radius:6px;}
QFrame#sheet QPushButton#tool,QDialog#sheet QPushButton#tool{padding:1px;border:none;}
QFrame#sheet QPushButton#flat,QPushButton#flat{background:transparent;color:#b4c0cf;border:none;padding:3px 5px;}
QPushButton#flat:hover{background:#283440;}
QFrame#sheet QPushButton:checked{background:#193831;color:#44e5bc;border:1px solid #2d7569;}
QFrame#sheet QComboBox,QFrame#sheet QLineEdit,QDialog#sheet QComboBox,QDialog#sheet QLineEdit{padding:5px 10px;min-height:22px;}
QFrame#sheet QPushButton#small{padding:2px 7px;font-size:13px;}
QFrame#sheet QPushButton#entry{min-height:72px;max-height:72px;padding:0;border:1px solid #353d49;background:#1f252e;border-radius:6px;}
QFrame#sheet QPushButton#entry:hover{border-color:#449687;background:#233039;}
QFrame#sheet QPushButton#drop{min-height:123px;max-height:123px;padding:0;border:1px dashed #687280;background:#13181f;}
QFrame#sheet QPushButton#drop:hover{border-color:#44e5bc;}
QFrame#block{background:#12171e;border:1px solid #303946;border-radius:7px;}
QLabel#sheetTitle{color:#e6ecf5;font:600 18px 'Microsoft YaHei UI';}
QLabel#field{color:#acb7c7;font-size:13px;}
QLabel#notice{color:#ffbd72;background:#171e26;border-radius:5px;padding:3px 8px;}
QLabel#chip{font:12px Consolas;color:#e6ecf5;padding:5px 8px;border:1px solid #343d4b;background:rgba(10,14,20,210);border-radius:5px;}
QLabel#badge{color:#b3bfd1;background:#262e39;border-radius:4px;padding:2px 6px;font-size:12px;}
QTableWidget#topics{background:transparent;border:0;selection-color:#e8edf4;}
QTableWidget#topics QHeaderView::section{background:#212730;color:#b3bfd1;padding:7px;border:0;border-bottom:1px solid #303742;}
QTableWidget::item:selected,QListWidget::item:selected{background:#193831;color:#e8edf4;}
QTableWidget#details{background:transparent;border:0;font-size:13px;}
QTableWidget#details::item{border-bottom:1px solid #2b3039;padding:2px;}
QLabel#brand{font:bold 21px 'Segoe UI';color:#e8edf4;}
QPushButton#sensor:checked{background:#19332f;color:#f4f7fa;border:1px solid #28574e;}
QPushButton#sensor{font-weight:600;font-size:14px;padding:2px 7px;}
QPushButton#circle{background:#44e5bc;border:0;border-radius:17px;padding:0;}
QPushButton#circle:hover{background:#82f4d8;}
QPushButton#clock{font:bold 17px Consolas;color:#44e5bc;border:0;background:transparent;padding:0;}
QFrame#footer{background:#14181e;border-top:1px solid #2b3039;}

QComboBox::drop-down{border:none;width:18px;}
QPushButton::menu-indicator{width:0;}
QFrame#bar QComboBox{padding:4px 9px;min-width:31px;}
QFrame#bar QComboBox#name{border:none;background:transparent;color:#9eabbb;font:12px Consolas;padding:0;}
QFrame#bar QComboBox#name::drop-down{width:0;}
QFrame#bar QPushButton#cloudOptions{background:transparent;border:none;padding:0;}
QFrame#bar QPushButton#cloudOptions:hover{background:#26313b;}
QFrame#rail{background:rgba(19,24,31,228);border:1px solid #323946;border-radius:6px;}
QFrame#channel[active=true]{background:#19332f;border:1px solid #28574e;border-radius:6px;}
QFrame#channel QPushButton#sensor,QFrame#channel QPushButton#sensor:checked{background:transparent;border:none;}
QListWidget#channelList{border:none;background:transparent;}
QListWidget#channelList::item{background:#1c222b;border-radius:6px;border:1px solid transparent;padding:0 7px;}
QListWidget#channelList::item:selected{color:#44e5bc;background:#193831;border:1px solid #28574e;}
QListWidget#channelList::item:hover{background:#23333a;}
QFrame#sheet QComboBox::drop-down{width:28px;}
QComboBox::down-arrow{width:0;height:0;}
QFrame#sheet QCheckBox::indicator{width:18px;height:18px;}
QToolTip{color:#ebeef4;background:#18232b;border:1px solid #4a5b6d;padding:5px;})";
}
} // namespace skin
