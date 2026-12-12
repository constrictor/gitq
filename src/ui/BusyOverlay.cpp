#include "ui/BusyOverlay.h"

#include "Settings.h"

#include <QEvent>
#include <QPainter>
#include <QTimer>
#include <QVariantAnimation>

namespace gitq {

namespace {
constexpr int kFadeMs = 150;     // fully in or out
constexpr int kTurnMs = 900;     // one turn of the arc
constexpr double kVeil = 0.55;   // how much the widget is dimmed
} // namespace

BusyOverlay::BusyOverlay(QWidget *target) : QWidget(target) {
    setObjectName(QStringLiteral("busyOverlay"));
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setFocusPolicy(Qt::NoFocus);
    hide();
    target->installEventFilter(this);
    m_frames = new QTimer(this);
    m_frames->setInterval(16);
    connect(m_frames, &QTimer::timeout, this, qOverload<>(&QWidget::update));
    m_fade = new QVariantAnimation(this);
    connect(m_fade, &QVariantAnimation::valueChanged, this, [this](const QVariant &v) {
        m_opacity = v.toDouble();
        update();
    });
    connect(m_fade, &QVariantAnimation::finished, this, [this] {
        if (m_running) return;
        hide();
        m_frames->stop();
    });
}

void BusyOverlay::start(const QString &text) {
    m_text = text;
    if (!isVisible()) {
        m_opacity = 0;
        m_clock.start();
    }
    m_running = true;
    setGeometry(parentWidget()->rect());
    raise();
    show();
    m_frames->start();
    fadeTo(1);
    update();
}

void BusyOverlay::stop() {
    if (!m_running) return;
    m_running = false;
    fadeTo(0);
}

void BusyOverlay::fadeTo(double opacity) {
    m_fade->stop();
    m_fade->setStartValue(m_opacity);
    m_fade->setEndValue(opacity);
    m_fade->setDuration(qMax(1, int(kFadeMs * qAbs(opacity - m_opacity))));
    m_fade->start();
}

bool BusyOverlay::eventFilter(QObject *o, QEvent *e) {
    if (o == parentWidget() && e->type() == QEvent::Resize) setGeometry(parentWidget()->rect());
    return QWidget::eventFilter(o, e);
}

void BusyOverlay::paintEvent(QPaintEvent *) {
    if (m_opacity <= 0) return;
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setOpacity(m_opacity);
    const QPalette pal = parentWidget()->palette();
    const QColor base = pal.color(QPalette::Base), text = pal.color(QPalette::Text);
    QColor veil = base;
    veil.setAlphaF(kVeil);
    p.fillRect(rect(), veil);

    // A ring, and an arc on it turning clockwise; the text under it.
    const QFontMetricsF fm(font());
    const double size = qBound(18.0, fm.height() * 1.6, 36.0), pen = qMax(2.0, size / 9);
    const double textH = m_text.isEmpty() ? 0 : fm.height() + 6;
    QRectF ring(0, 0, size - pen, size - pen);
    ring.moveCenter(QRectF(rect()).center() - QPointF(0, textH / 2));
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(Settings::mix(base, text, 0.15), pen));
    p.drawEllipse(ring);
    p.setPen(QPen(pal.color(QPalette::Highlight), pen, Qt::SolidLine, Qt::RoundCap));
    const int angle = int(m_clock.elapsed() % kTurnMs * 360 / kTurnMs);
    p.drawArc(ring, -angle * 16, 100 * 16);
    if (!m_text.isEmpty()) {
        p.setPen(Settings::mix(text, base, 0.3));
        p.drawText(QRectF(0, ring.bottom() + pen / 2 + 6, width(), fm.height()), Qt::AlignHCenter | Qt::AlignTop,
                   fm.elidedText(m_text, Qt::ElideRight, width() - 8));
    }
}

} // namespace gitq
