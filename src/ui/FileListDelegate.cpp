#include "ui/FileListDelegate.h"

#include "Settings.h"
#include "model/FileListModel.h"
#include "ui/Glyphs.h"

#include <QApplication>
#include <QMouseEvent>
#include <QPainter>
#include <QTreeView>

namespace gitq {

QSize FileListDelegate::sizeHint(const QStyleOptionViewItem &opt, const QModelIndex &idx) const {
    QSize s = QStyledItemDelegate::sizeHint(opt, idx);
    s.setHeight(qMax(s.height(), opt.fontMetrics.height() + 6));
    return s;
}

QString FileListDelegate::buttonText() const { return m_action == StageRow ? tr("Stage") : tr("Unstage"); }

QRectF FileListDelegate::buttonRect(const QStyleOptionViewItem &opt, const QModelIndex &idx) const {
    if (m_action == NoRowAction ||
        (idx.data(FileListModel::PathRole).toString().isEmpty() && !idx.data(FileListModel::IsFolderRole).toBool()))
        return {};
    QFont small = opt.font;
    if (small.pointSizeF() > 0) small.setPointSizeF(small.pointSizeF() * 0.85);
    const QFontMetricsF sm(small);
    const QRectF r = QRectF(opt.rect).adjusted(4, 0, -6, 0);
    const double w = sm.horizontalAdvance(buttonText()) + 14, h = qMin(r.height() - 4, sm.height() + 4);
    return QRectF(r.right() - w, r.center().y() + 0.5 - h / 2, w, h);
}

QRectF FileListDelegate::checkRect(const QStyleOptionViewItem &opt, const QModelIndex &idx) {
    if (!idx.data(FileListModel::ViewedRole).isValid()) return {};
    const QRect r = opt.rect.adjusted(4, 0, -6, 0);
    const double s = qRound(QFontMetricsF(opt.font).height() * 0.8);
    return QRectF(r.left() + 1, r.center().y() + 0.5 - s / 2, s, s);
}

bool FileListDelegate::editorEvent(QEvent *e, QAbstractItemModel *model, const QStyleOptionViewItem &opt,
                                   const QModelIndex &idx) {
    if (e->type() == QEvent::MouseButtonPress || e->type() == QEvent::MouseButtonRelease ||
        e->type() == QEvent::MouseButtonDblClick) {
        auto *me = static_cast<QMouseEvent *>(e);
        const QRectF c = checkRect(opt, idx);
        if (me->button() == Qt::LeftButton && !c.isNull() && c.adjusted(-3, -3, 3, 3).contains(me->position())) {
            if (e->type() == QEvent::MouseButtonRelease) emit viewedClicked(idx);
            return true;   // the click doesn't select the row
        }
        const QRectF b = buttonRect(opt, idx);
        if (me->button() == Qt::LeftButton && !b.isNull() && b.contains(me->position())) {
            if (e->type() == QEvent::MouseButtonRelease && !m_busy) emit rowActionClicked(idx);
            return true;   // the click doesn't select the row (nor, while busy, a second click of a double click)
        }
    }
    return QStyledItemDelegate::editorEvent(e, model, opt, idx);
}

double FileListDelegate::paintButton(QPainter *p, const QStyleOptionViewItem &opt, const QModelIndex &idx,
                                     const QColor &fg, const QColor &bg, double right) const {
    if (m_busy || !(opt.state & QStyle::State_MouseOver)) return right;
    const QRectF b = buttonRect(opt, idx);
    if (b.isNull()) return right;
    QFont small = opt.font;
    if (small.pointSizeF() > 0) small.setPointSizeF(small.pointSizeF() * 0.85);
    p->save();
    p->setRenderHint(QPainter::Antialiasing, true);
    p->setPen(Settings::mix(bg, fg, 0.3));
    p->setBrush(Settings::mix(bg, fg, 0.08));
    const QRectF br = b.adjusted(0.5, 0.5, -0.5, -0.5);
    p->drawRoundedRect(br, br.height() * 0.3, br.height() * 0.3);
    p->setFont(small);
    p->setPen(fg);
    p->drawText(b, Qt::AlignCenter, buttonText());
    p->restore();
    return b.left() - 8;
}

double FileListDelegate::paintCounts(QPainter *p, const QStyleOptionViewItem &opt, const QModelIndex &idx,
                                     const QColor &fg, const QColor &dim, double right) const {
    const QRect r = opt.rect.adjusted(4, 0, -6, 0);
    const double cy = r.center().y() + 0.5;
    const bool selected = opt.state & QStyle::State_Selected;
    const int added = idx.data(FileListModel::AddedRole).toInt(), removed = idx.data(FileListModel::RemovedRole).toInt();
    QFont small = opt.font;
    if (small.pointSizeF() > 0) small.setPointSizeF(small.pointSizeF() * 0.85);
    const QFontMetricsF sm(small);
    p->save();
    if (idx.data(FileListModel::BinaryRole).toBool()) {
        const QString t = tr("bin");
        right -= sm.horizontalAdvance(t);
        p->setFont(small);
        p->setPen(dim);
        p->drawText(QRectF(right, r.top(), sm.horizontalAdvance(t) + 1, r.height()), Qt::AlignVCenter, t);
        right -= 8;
    } else if (added >= 0 && removed >= 0 && r.width() > 140) {
        // The bar only when there is room to spare for it.
        if (r.width() > 260)
            right = drawChangeBar(p, right, cy, qMax(4.0, QFontMetricsF(opt.font).height() * 0.4), added, removed,
                                  selected ? fg : QColor()) - 6;
        p->setFont(small);
        const QString m = QStringLiteral("−%1").arg(removed), a = QStringLiteral("+%1").arg(added);
        right -= sm.horizontalAdvance(m);
        p->setPen(selected ? fg : removedColor());
        p->drawText(QRectF(right, r.top(), sm.horizontalAdvance(m) + 1, r.height()), Qt::AlignVCenter, m);
        right -= sm.horizontalAdvance(a) + 4;
        p->setPen(selected ? fg : addedColor());
        p->drawText(QRectF(right, r.top(), sm.horizontalAdvance(a) + 1, r.height()), Qt::AlignVCenter, a);
        right -= 8;
    }
    p->restore();
    return right;
}

// A collapsed node holding selected rows: it shows them.
static bool holdsHiddenSelection(const QStyleOptionViewItem &opt, const QModelIndex &idx) {
    const auto *view = qobject_cast<const QTreeView *>(opt.widget);
    if (!view || !view->selectionModel() || view->isExpanded(idx) || !idx.model()->hasChildren(idx)) return false;
    for (const QModelIndex &s : view->selectionModel()->selectedIndexes())
        for (QModelIndex a = s.parent(); a.isValid(); a = a.parent())
            if (a == idx) return true;
    return false;
}

void FileListDelegate::paint(QPainter *p, const QStyleOptionViewItem &optIn, const QModelIndex &idx) const {
    QStyleOptionViewItem opt = optIn;
    initStyleOption(&opt, idx);
    if (!(opt.state & QStyle::State_Selected) && holdsHiddenSelection(opt, idx))
        p->fillRect(opt.rect, Settings::mix(opt.palette.color(QPalette::Base), opt.palette.color(QPalette::Highlight), 0.35));
    // Background, selection and hover from the style; the content is ours.
    const QString text = opt.text;
    opt.text.clear();
    opt.icon = QIcon();
    const QWidget *w = opt.widget;
    QStyle *style = w ? w->style() : QApplication::style();
    style->drawControl(QStyle::CE_ItemViewItem, &opt, p, w);

    const bool selected = opt.state & QStyle::State_Selected;
    const QColor fg = opt.palette.color(selected ? QPalette::HighlightedText : QPalette::Text);
    const QColor bg = opt.palette.color(selected ? QPalette::Highlight : QPalette::Base);
    const QColor dim = Settings::mix(fg, bg, 0.45);
    const QRect r = opt.rect.adjusted(4, 0, -6, 0);
    const QFontMetricsF fm(opt.font);
    const double cy = r.center().y() + 0.5;
    double x = r.left();
    double right = r.right();

    p->save();
    p->setFont(opt.font);
    if (idx.data(FileListModel::IsCommentsRole).toBool()) {
        p->setPen(fg);
        p->drawText(QRectF(x, r.top(), r.width(), r.height()), Qt::AlignVCenter, text);
        p->restore();
        return;
    }
    const QString name = idx.data(FileListModel::NameRole).toString();
    if (idx.data(FileListModel::IsFolderRole).toBool()) {
        // A section of the diff: its title in the text colour, without the folder glyph.
        const bool section = idx.data(FileListModel::IsSectionRole).toBool();
        if (!section) {
            const double s = fm.height() * 0.9;
            drawGlyph(p, Glyph::Folder, QRectF(x, cy - s / 2, s, s), dim);
            x += s + 6;
        }
        right = paintButton(p, opt, idx, fg, bg, right);
        right = paintCounts(p, opt, idx, fg, dim, right);
        QFont bold = opt.font;
        bold.setBold(true);
        p->setFont(bold);
        p->setPen(section ? fg : dim);
        p->drawText(QRectF(x, r.top(), right - x, r.height()), Qt::AlignVCenter,
                    QFontMetricsF(bold).elidedText(name, Qt::ElideLeft, right - x));
        p->restore();
        return;
    }

    // Reviewing: the "Viewed" checkbox; a viewed file's name is dimmed.
    const QVariant viewedState = idx.data(FileListModel::ViewedRole);
    const bool viewed = viewedState.toInt() == 1;
    if (const QRectF c = checkRect(opt, idx); !c.isNull()) {
        const QColor accent = Settings::instance().diffHunkColor;
        p->save();
        p->setRenderHint(QPainter::Antialiasing, true);
        p->setPen(QPen(viewed ? (selected ? fg : accent) : dim, 1.2));
        p->setBrush(viewed ? (selected ? fg : accent) : bg);
        p->drawRoundedRect(c.adjusted(0.5, 0.5, -0.5, -0.5), 2, 2);
        if (viewed) {
            const QColor tickColor = selected || Settings::darkTheme() ? bg : QColor(Qt::white);
            QPen tick(tickColor, qMax(1.5, c.width() / 7));
            tick.setCapStyle(Qt::RoundCap);
            tick.setJoinStyle(Qt::RoundJoin);
            p->setPen(tick);
            p->setBrush(Qt::NoBrush);
            const double s = c.width();
            const QPointF pts[3] = {c.topLeft() + QPointF(s * 0.22, s * 0.52), c.topLeft() + QPointF(s * 0.43, s * 0.72),
                                    c.topLeft() + QPointF(s * 0.78, s * 0.3)};
            p->drawPolyline(pts, 3);
        } else if (viewedState.toInt() == 2) {
            // Viewed before, changed since.
            p->setPen(Qt::NoPen);
            p->setBrush(selected ? fg : accent);
            p->drawEllipse(c.center(), c.width() * 0.2, c.width() * 0.2);
        }
        p->restore();
        x = c.right() + 7;
    }

    // Status badge (changes).
    const QString status = idx.data(FileListModel::StatusRole).toString();
    if (!status.isEmpty()) {
        const double s = fm.height() - 1;
        drawStatusBadge(p, QRectF(x, cy - s / 2, s, s), status.at(0));
        x += s + 6;
        p->setFont(opt.font);
    }

    // The row button, on the row under the mouse.
    right = paintButton(p, opt, idx, fg, bg, right);

    // Line counts on the right.
    right = paintCounts(p, opt, idx, fg, dim, right);

    // The name: grouped, the file name; otherwise the directory dimmed and the file name.
    p->setFont(opt.font);
    const double avail = right - x;
    if (avail > 4) {
        const int slash = int(name.lastIndexOf(QLatin1Char('/')));
        QString dir = slash < 0 ? QString() : name.left(slash + 1);
        QString file = name.mid(slash + 1);
        const double fw = fm.horizontalAdvance(file);
        if (fw >= avail) {
            file = fm.elidedText(file, Qt::ElideMiddle, avail);
            dir.clear();
        } else {
            dir = fm.elidedText(dir, Qt::ElideLeft, avail - fw);
        }
        const double dw = fm.horizontalAdvance(dir);
        p->setPen(viewed ? Settings::mix(dim, bg, 0.3) : dim);
        p->drawText(QRectF(x, r.top(), dw + 1, r.height()), Qt::AlignVCenter, dir);
        p->setPen(viewed ? dim : fg);
        p->drawText(QRectF(x + dw, r.top(), avail - dw, r.height()), Qt::AlignVCenter, file);
    }
    p->restore();
}

} // namespace gitq
