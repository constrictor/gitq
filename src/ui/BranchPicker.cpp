#include "ui/BranchPicker.h"

#include "Settings.h"
#include "ui/Glyphs.h"

#include <QApplication>
#include <QFrame>
#include <QKeyEvent>
#include <QLineEdit>
#include <QListWidget>
#include <QPainter>
#include <QScreen>
#include <QScrollBar>
#include <QStyleOptionToolButton>
#include <QStyledItemDelegate>
#include <QVBoxLayout>
#include <algorithm>

namespace gitq {

namespace {

constexpr int SpecRole = Qt::UserRole;          // the choice an entry stands for
constexpr int HeaderRole = Qt::UserRole + 1;    // a group's heading, not a choice
constexpr int MatchRole = Qt::UserRole + 2;     // the text the filter matches
constexpr int CurrentRole = Qt::UserRole + 3;   // the choice shown now: gets a tick

// Group headings in small dimmed capitals; a tick at the right of the current choice.
class PickerDelegate : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    static QFont headerFont(const QFont &base) {
        QFont f = base;
        f.setBold(true);
        if (f.pointSizeF() > 0) f.setPointSizeF(f.pointSizeF() * 0.85);
        return f;
    }

    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &idx) const override {
        if (idx.data(HeaderRole).toBool()) {
            const QFontMetrics fm(headerFont(option.font));
            return QSize(fm.horizontalAdvance(idx.data().toString().toUpper()) + 12, fm.height() + 10);
        }
        QSize s = QStyledItemDelegate::sizeHint(option, idx);
        s.setHeight(qMax(s.height(), option.fontMetrics.height() + 6));
        if (idx.data(CurrentRole).toBool()) s.rwidth() += tickSpace(option);
        return s;
    }

    void paint(QPainter *p, const QStyleOptionViewItem &option, const QModelIndex &idx) const override {
        if (idx.data(HeaderRole).toBool()) {
            p->save();
            p->setFont(headerFont(option.font));
            p->setPen(Settings::mix(option.palette.color(QPalette::Text), option.palette.color(QPalette::Base), 0.5));
            p->drawText(option.rect.adjusted(6, 0, -6, -2), Qt::AlignLeft | Qt::AlignBottom,
                        idx.data().toString().toUpper());
            p->restore();
            return;
        }
        if (!idx.data(CurrentRole).toBool()) {
            QStyledItemDelegate::paint(p, option, idx);
            return;
        }
        // The row's background over its whole width, its text left of the tick.
        QStyleOptionViewItem panel = option;
        initStyleOption(&panel, idx);
        QStyle *style = option.widget ? option.widget->style() : QApplication::style();
        style->drawPrimitive(QStyle::PE_PanelItemViewItem, &panel, p, option.widget);
        QStyleOptionViewItem text = option;
        text.rect.setRight(option.rect.right() - tickSpace(option));
        QStyledItemDelegate::paint(p, text, idx);
        const int side = qRound(option.fontMetrics.height() * 0.75);
        const QRectF r(option.rect.right() - side - 6, option.rect.center().y() - side / 2.0 + 0.5, side, side);
        const bool selected = option.state & QStyle::State_Selected;
        drawGlyph(p, Glyph::Check, r,
                  option.palette.color(selected ? QPalette::HighlightedText : QPalette::Highlight));
    }

private:
    static int tickSpace(const QStyleOptionViewItem &option) { return option.fontMetrics.height() + 8; }
};

} // namespace

QString chipStyleSheet() {
    return QStringLiteral("QToolButton { border: 1px solid palette(mid); border-radius: 9px;"
                          " padding: 2px 16px 2px 8px; background: palette(base); }"
                          "QToolButton:hover { border-color: palette(highlight); }"
                          "QToolButton::menu-indicator { subcontrol-position: right center;"
                          " subcontrol-origin: padding; right: 4px; }");
}

BranchPicker::BranchPicker(QWidget *parent) : QToolButton(parent) {
    setObjectName(QStringLiteral("branchPicker"));
    setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    setStyleSheet(chipStyleSheet());

    m_popup = new QFrame(this, Qt::Popup);
    m_popup->setObjectName(QStringLiteral("branchPopup"));
    m_popup->setFrameShape(QFrame::StyledPanel);
    auto *l = new QVBoxLayout(m_popup);
    l->setContentsMargins(4, 4, 4, 4);
    l->setSpacing(4);
    m_filter = new QLineEdit;
    m_filter->setObjectName(QStringLiteral("branchFilter"));
    m_filter->setClearButtonEnabled(true);
    m_filter->setPlaceholderText(tr("Filter branches and tags"));
    m_filter->addAction(glyphIcon(Glyph::Search), QLineEdit::LeadingPosition);
    l->addWidget(m_filter);
    m_list = new QListWidget;
    m_list->setObjectName(QStringLiteral("branchList"));
    m_list->setFocusPolicy(Qt::NoFocus);   // the keys go to the filter field, which moves in the list
    m_list->setFrameShape(QFrame::NoFrame);
    m_list->setMouseTracking(true);
    m_list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_list->setTextElideMode(Qt::ElideMiddle);
    m_list->setItemDelegate(new PickerDelegate(m_list));
    l->addWidget(m_list, 1);
    m_popup->setFocusProxy(m_filter);

    connect(this, &QToolButton::clicked, this, &BranchPicker::showPopup);
    connect(m_filter, &QLineEdit::textChanged, this, &BranchPicker::refilter);
    connect(m_list, &QListWidget::itemClicked, this, &BranchPicker::choose);
    connect(m_list, &QListWidget::itemEntered, this, [this](QListWidgetItem *it) {
        if (it->flags() & Qt::ItemIsSelectable) m_list->setCurrentItem(it);
    });
    m_filter->installEventFilter(this);
    m_popup->installEventFilter(this);
    updateChip();
}

void BranchPicker::setRefs(const RefSet &refs) {
    m_refs = refs;
    updateChip();
}

void BranchPicker::setViewRevisions(const QString &text) {
    m_viewRevs = text;
    updateChip();
}

void BranchPicker::setChoice(const QString &spec) {
    m_choice = spec;
    updateChip();
}

bool BranchPicker::isPopupVisible() const { return m_popup->isVisible(); }

void BranchPicker::initStyleOption(QStyleOptionToolButton *option) const {
    QToolButton::initStyleOption(option);
    option->features |= QStyleOptionToolButton::HasMenu;   // the arrow of a drop-down
}

QString BranchPicker::label() const {
    const QString head = m_refs.headBranch.isEmpty() ? QStringLiteral("HEAD") : m_refs.headBranch;
    if (m_choice.isEmpty()) return m_viewRevs.isEmpty() ? head : m_viewRevs;
    if (m_choice == headSpec()) return head;
    if (m_choice == branchesSpec()) return tr("All branches");
    if (m_choice == allSpec()) return tr("All refs");
    if (m_choice == stashesSpec()) return tr("Stashes");
    for (const RefInfo &r : m_refs.refs)
        if (r.fullName == m_choice) return r.name;
    for (const char *prefix : {"refs/heads/", "refs/remotes/", "refs/tags/"})
        if (m_choice.startsWith(QLatin1String(prefix))) return m_choice.mid(int(qstrlen(prefix)));
    return m_choice;
}

void BranchPicker::updateChip() {
    Glyph g = Glyph::Branch;
    if (m_choice == allSpec() || (m_choice.isEmpty() && !m_viewRevs.isEmpty())) g = Glyph::Ref;
    else if (m_choice.startsWith(QLatin1String("refs/remotes/"))) g = Glyph::Cloud;
    else if (m_choice.startsWith(QLatin1String("refs/tags/"))) g = Glyph::Tag;
    else if (m_choice == stashesSpec()) g = Glyph::Stash;
    setIcon(glyphIcon(g));
    const QString text = label();
    setText(fontMetrics().elidedText(text, Qt::ElideMiddle, fontMetrics().averageCharWidth() * 28));
    if (m_choice == stashesSpec())
        setToolTip(tr("The list shows the stashes instead of commits\nClick to show a branch's commits again"));
    else
        setToolTip(tr("Commits listed: %1\nClick to show another branch, all branches or a tag").arg(text));
}

void BranchPicker::fillList() {
    m_list->clear();
    const bool viewRevs = !m_viewRevs.isEmpty();
    // Without revisions of the view's own, "Current branch" is no choice at all.
    QString current = m_choice;
    if (!viewRevs && current == headSpec()) current.clear();

    auto add = [&](const QString &text, const QString &spec, Glyph g, const QString &match, bool bold = false) {
        auto *it = new QListWidgetItem(glyphIcon(g), text, m_list);
        it->setData(SpecRole, spec);
        it->setData(MatchRole, match);
        it->setData(CurrentRole, spec == current);
        if (bold) {
            QFont f = m_list->font();
            f.setBold(true);
            it->setFont(f);
        }
        return it;
    };
    auto header = [&](const QString &text) {
        auto *it = new QListWidgetItem(text, m_list);
        it->setFlags(Qt::NoItemFlags);
        it->setData(HeaderRole, true);
    };

    if (viewRevs) {
        const QString t = tr("The view's revisions: %1").arg(m_viewRevs);
        add(t, QString(), Glyph::Ref, t);
    }
    QString head = m_refs.headBranch;
    if (head.isEmpty()) head = m_refs.head.isNull() ? QStringLiteral("HEAD") : tr("detached at %1").arg(m_refs.head.shortHex(7));
    const QString cur = tr("Current branch (%1)").arg(head);
    add(cur, viewRevs ? headSpec() : QString(), Glyph::Branch, cur);
    add(tr("All branches"), branchesSpec(), Glyph::Branch, tr("All branches"));
    add(tr("All refs"), allSpec(), Glyph::Ref, tr("All refs"));
    // The stashes, when there are some (or they are shown).
    if (m_refs.stashCount > 0 || current == stashesSpec()) {
        const QString t = m_refs.stashCount > 0 ? tr("Stashes (%1)").arg(m_refs.stashCount) : tr("Stashes");
        add(t, stashesSpec(), Glyph::Stash, tr("Stashes"));
    }

    QList<RefInfo> groups[3];
    for (const RefInfo &r : m_refs.refs) {
        if (r.kind == RefInfo::LocalBranch) groups[0] << r;
        else if (r.kind == RefInfo::RemoteBranch) groups[1] << r;
        else if (r.kind == RefInfo::Tag) groups[2] << r;
    }
    const QString titles[3] = {tr("Local branches"), tr("Remote branches"), tr("Tags")};
    const Glyph glyphs[3] = {Glyph::Branch, Glyph::Cloud, Glyph::Tag};
    for (int k = 0; k < 3; ++k) {
        if (groups[k].isEmpty()) continue;
        std::sort(groups[k].begin(), groups[k].end(), [](const RefInfo &a, const RefInfo &b) {
            const int c = a.name.compare(b.name, Qt::CaseInsensitive);
            return c != 0 ? c < 0 : a.name < b.name;
        });
        header(titles[k]);
        for (const RefInfo &r : std::as_const(groups[k]))
            add(r.name, r.fullName, glyphs[k], r.name, k == 0 && r.name == m_refs.headBranch);
    }
    refilter(m_filter->text());
}

void BranchPicker::refilter(const QString &textIn) {
    const QString text = textIn.trimmed();
    int header = -1;
    bool groupShown = false;
    auto endGroup = [&] {
        if (header >= 0) m_list->setRowHidden(header, !groupShown);
    };
    for (int i = 0; i < m_list->count(); ++i) {
        QListWidgetItem *it = m_list->item(i);
        if (it->data(HeaderRole).toBool()) {
            endGroup();
            header = i;
            groupShown = false;
            continue;
        }
        const bool show = text.isEmpty() || it->data(MatchRole).toString().contains(text, Qt::CaseInsensitive);
        m_list->setRowHidden(i, !show);
        groupShown |= show;
    }
    endGroup();

    // Unfiltered, the current choice is highlighted; filtered, the first match (Return takes it).
    int row = -1;
    for (int i = 0; i < m_list->count() && row < 0; ++i)
        if (text.isEmpty() ? m_list->item(i)->data(CurrentRole).toBool() : !m_list->isRowHidden(i) &&
                                                                               (m_list->item(i)->flags() & Qt::ItemIsSelectable))
            row = i;
    if (row < 0 && text.isEmpty()) row = stepRow(-1, 1, 1);
    if (row >= 0) {
        m_list->setCurrentRow(row);
        m_list->scrollToItem(m_list->item(row), text.isEmpty() ? QAbstractItemView::PositionAtCenter
                                                               : QAbstractItemView::EnsureVisible);
    } else {
        m_list->setCurrentRow(-1);
        m_list->clearSelection();
    }
}

int BranchPicker::stepRow(int row, int dir, int steps) const {
    auto choosable = [this](int i) {
        return !m_list->isRowHidden(i) && (m_list->item(i)->flags() & Qt::ItemIsSelectable);
    };
    const int n = m_list->count();
    int r = row;
    int at = row < 0 && dir < 0 ? n : row;
    for (int s = 0; s < steps; ++s) {
        int next = at + dir;
        while (next >= 0 && next < n && !choosable(next)) next += dir;
        if (next < 0 || next >= n) break;
        r = at = next;
    }
    return r;
}

void BranchPicker::choose(QListWidgetItem *item) {
    if (!item || !(item->flags() & Qt::ItemIsSelectable)) return;
    const QString spec = item->data(SpecRole).toString();
    m_popup->hide();
    emit chosen(spec);
}

void BranchPicker::showPopup() {
    m_filter->clear();
    fillList();

    // As tall as the entries (up to a limit), as wide as the widest one.
    const QMargins m = m_popup->layout()->contentsMargins();
    int listHeight = 2 * m_list->frameWidth();
    for (int i = 0; i < m_list->count() && listHeight < 440; ++i) listHeight += m_list->sizeHintForRow(i);
    listHeight = qMin(listHeight, 440);
    const int contentWidth = m_list->sizeHintForColumn(0) + m_list->verticalScrollBar()->sizeHint().width() + 8;
    const int frame = 2 * m_popup->frameWidth();
    const QSize size(qBound(qMax(width(), 260), contentWidth + m.left() + m.right() + frame, 480),
                     m.top() + m_filter->sizeHint().height() + m_popup->layout()->spacing() + listHeight + m.bottom() + frame);
    m_popup->resize(size);

    // Below the chip, or above it if there is no room on the screen.
    QPoint pos = mapToGlobal(QPoint(0, height()));
    if (QScreen *s = screen()) {
        const QRect avail = s->availableGeometry();
        if (pos.y() + size.height() > avail.bottom() && mapToGlobal(QPoint(0, 0)).y() - size.height() >= avail.top())
            pos.setY(mapToGlobal(QPoint(0, 0)).y() - size.height());
        pos.setX(qBound(avail.left(), pos.x(), qMax(avail.left(), avail.right() - size.width())));
    }
    m_popup->move(pos);
    m_popup->show();
    m_filter->setFocus(Qt::PopupFocusReason);
    if (QListWidgetItem *it = m_list->currentItem()) m_list->scrollToItem(it, QAbstractItemView::PositionAtCenter);
}

bool BranchPicker::eventFilter(QObject *watched, QEvent *event) {
    if (watched == m_popup && event->type() == QEvent::MouseButtonPress) {
        // A click on the chip closes the popup without opening it again.
        auto *me = static_cast<QMouseEvent *>(event);
        m_popup->setAttribute(Qt::WA_NoMouseReplay, rect().contains(mapFromGlobal(me->globalPosition().toPoint())));
    }
    if (watched == m_filter && event->type() == QEvent::KeyPress) {
        auto *ke = static_cast<QKeyEvent *>(event);
        const int page = qMax(1, m_list->viewport()->height() / qMax(1, m_list->sizeHintForRow(m_list->currentRow() < 0 ? 0 : m_list->currentRow())) - 1);
        auto move = [&](int dir, int steps) {
            const int row = stepRow(m_list->currentRow(), dir, steps);
            if (row >= 0) {
                m_list->setCurrentRow(row);
                m_list->scrollToItem(m_list->item(row));
            }
            return true;
        };
        switch (ke->key()) {
        case Qt::Key_Down: return move(1, 1);
        case Qt::Key_Up: return move(-1, 1);
        case Qt::Key_PageDown: return move(1, page);
        case Qt::Key_PageUp: return move(-1, page);
        case Qt::Key_Return:
        case Qt::Key_Enter:
            choose(m_list->currentItem());
            return true;
        case Qt::Key_Escape:
            m_popup->hide();
            return true;
        default: break;
        }
    }
    return QToolButton::eventFilter(watched, event);
}

} // namespace gitq
