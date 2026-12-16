#include "ui/Segmented.h"

#include "Settings.h"

#include <QButtonGroup>
#include <QHBoxLayout>
#include <QPainter>

namespace gitq {

namespace {

constexpr double kRadius = 4;   // as the diff's own switches (Source | Rendered)

class SegmentButton : public QToolButton {
public:
    explicit SegmentButton(QWidget *parent) : QToolButton(parent) {
        setCheckable(true);
        setAttribute(Qt::WA_Hover);
        // As tall as the row: the line edits and spin boxes next to it.
        setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    }

    bool first = true, last = true;

    QSize sizeHint() const override {
        const QFontMetrics fm = fontMetrics();
        const int h = fm.height() + 6;
        const int w = icon().isNull() ? fm.horizontalAdvance(text()) + 2 * fm.averageCharWidth() + 4
                                      : iconSize().width() + 14;
        return QSize(qMax(w, h + 2), h);
    }
    QSize minimumSizeHint() const override { return sizeHint(); }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const QPalette &pal = palette();
        const QColor base = pal.color(QPalette::Base), fg = pal.color(QPalette::Text);
        const bool on = isChecked(), enabled = isEnabled();
        QColor fill = on ? Settings::mix(base, pal.color(QPalette::Highlight), 0.22) : base;
        if (enabled && isDown()) fill = Settings::mix(fill, fg, 0.12);
        else if (enabled && !on && underMouse()) fill = Settings::mix(base, fg, 0.06);
        QColor line = Settings::mix(pal.color(QPalette::Window), pal.color(QPalette::WindowText), 0.35);
        if (!enabled) line = Settings::mix(pal.color(QPalette::Window), line, 0.5);

        // One rounded outline across the segments: each draws its part, its inner sides past its
        // edges (clipped), and the divider on its left.
        QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
        if (!first) r.setLeft(r.left() - 2 * kRadius);
        if (!last) r.setRight(r.right() + 2 * kRadius);
        p.setClipRect(rect());
        p.setPen(QPen(line, 1));
        p.setBrush(fill);
        p.drawRoundedRect(r, kRadius, kRadius);
        if (!first) p.drawLine(QPointF(0.5, 0), QPointF(0.5, height()));
        if (hasFocus()) {
            p.setPen(QPen(pal.color(QPalette::Highlight), 1));
            p.setBrush(Qt::NoBrush);
            p.drawRoundedRect(QRectF(rect()).adjusted(first ? 1.5 : 2.5, 1.5, last ? -1.5 : -0.5, -1.5), 2, 2);
        }

        if (!icon().isNull()) {
            QRect ir(QPoint(), iconSize());
            ir.moveCenter(rect().center());
            icon().paint(&p, ir, Qt::AlignCenter, enabled ? QIcon::Normal : QIcon::Disabled, on ? QIcon::On : QIcon::Off);
        } else {
            p.setPen(enabled ? fg : Settings::mix(base, fg, 0.45));
            p.drawText(rect(), Qt::AlignCenter, text());
        }
    }
};

} // namespace

Segmented::Segmented(QWidget *parent) : QWidget(parent) {
    m_layout = new QHBoxLayout(this);
    m_layout->setContentsMargins(0, 0, 0, 0);
    m_layout->setSpacing(0);
    m_group = new QButtonGroup(this);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
}

QToolButton *Segmented::addButton(const QString &text, const QString &tip, const char *name, const QIcon &icon) {
    auto *b = new SegmentButton(this);
    b->setText(text);
    b->setIcon(icon);
    b->setToolTip(tip);
    b->setObjectName(QLatin1String(name));
    if (!m_buttons.isEmpty()) {
        static_cast<SegmentButton *>(m_buttons.last())->last = false;
        b->first = false;
    }
    m_buttons << b;
    m_group->addButton(b);
    m_layout->addWidget(b);
    return b;
}

} // namespace gitq
