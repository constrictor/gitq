// Paints the file list's rows: a status badge, the name (its directory part dimmed), and the added / removed line counts with a small bar
// (a folder's are its files' together). For local changes, the row under the mouse (a file or a folder) gets a Stage / Unstage button.
#pragma once

#include <QStyledItemDelegate>

namespace gitq {

class FileListDelegate : public QStyledItemDelegate {
    Q_OBJECT
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    enum RowAction { NoRowAction, StageRow, UnstageRow };
    void setRowAction(RowAction a) { m_action = a; }
    RowAction rowAction() const { return m_action; }
    // A staging operation runs: the row button isn't shown, and a click where it was does nothing.
    void setBusy(bool on) { m_busy = on; }
    bool isBusy() const { return m_busy; }

    void paint(QPainter *p, const QStyleOptionViewItem &opt, const QModelIndex &idx) const override;
    QSize sizeHint(const QStyleOptionViewItem &opt, const QModelIndex &idx) const override;

signals:
    // The row button of the file or folder row `idx` was clicked.
    void rowActionClicked(const QModelIndex &idx);
    // Reviewing: the "Viewed" checkbox of the file row `idx` was clicked.
    void viewedClicked(const QModelIndex &idx);

protected:
    bool editorEvent(QEvent *e, QAbstractItemModel *model, const QStyleOptionViewItem &opt,
                     const QModelIndex &idx) override;

private:
    // Where the row's button is (null if the row has none).
    QRectF buttonRect(const QStyleOptionViewItem &opt, const QModelIndex &idx) const;
public:
    // Where the row's "Viewed" checkbox is, at its left end (null if the row has none).
    static QRectF checkRect(const QStyleOptionViewItem &opt, const QModelIndex &idx);
private:
    QString buttonText() const;
    // Paints the row button on the row under the mouse; returns where the content to its left must end.
    double paintButton(QPainter *p, const QStyleOptionViewItem &opt, const QModelIndex &idx, const QColor &fg,
                       const QColor &bg, double right) const;
    // Paints the row's added / removed line counts (a file's or a folder's), or "bin", ending at `right`; returns
    // where the content to their left must end.
    double paintCounts(QPainter *p, const QStyleOptionViewItem &opt, const QModelIndex &idx, const QColor &fg,
                       const QColor &dim, double right) const;

    RowAction m_action = NoRowAction;
    bool m_busy = false;
};

} // namespace gitq
