// Segmented buttons: a few exclusive, checkable tool buttons drawn as one control (a rounded
// outline with dividers, the checked segment tinted), as the panes' tool bars use them for modes.
// Plain tool buttons would each get the style's push button bevel, which Fusion draws for larger
// buttons and which looks cramped, and disjointed, at tool bar size.
#pragma once

#include <QToolButton>
#include <QWidget>

class QButtonGroup;
class QHBoxLayout;

namespace gitq {

class Segmented : public QWidget {
    Q_OBJECT
public:
    explicit Segmented(QWidget *parent = nullptr);

    // Adds a segment at the right end, showing `text` or, if `icon` isn't null, the icon.
    QToolButton *addButton(const QString &text, const QString &tip, const char *name, const QIcon &icon = QIcon());
    QButtonGroup *group() const { return m_group; }

private:
    QHBoxLayout *m_layout;
    QButtonGroup *m_group;
    QList<QToolButton *> m_buttons;
};

} // namespace gitq
