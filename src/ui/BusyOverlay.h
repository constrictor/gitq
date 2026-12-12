// A spinner over a widget whose content is about to change, e.g. the diff and the file list while a
// staging operation runs: the widget is dimmed and a turning arc, with a short text under it, is
// drawn in its middle. It fades in and out, so that a short wait shows as a brief dimming rather
// than a flash. Mouse events go through to the widget.
#pragma once

#include <QElapsedTimer>
#include <QWidget>

class QTimer;
class QVariantAnimation;

namespace gitq {

class BusyOverlay : public QWidget {
    Q_OBJECT
public:
    // Covers `target` (as its child) and follows its size.
    explicit BusyOverlay(QWidget *target);

    void start(const QString &text = {});
    void stop();
    bool isRunning() const { return m_running; }
    QString text() const { return m_text; }

protected:
    void paintEvent(QPaintEvent *e) override;
    bool eventFilter(QObject *o, QEvent *e) override;

private:
    void fadeTo(double opacity);

    QTimer *m_frames;
    QVariantAnimation *m_fade;
    QElapsedTimer m_clock;
    QString m_text;
    double m_opacity = 0;
    bool m_running = false;
};

} // namespace gitq
