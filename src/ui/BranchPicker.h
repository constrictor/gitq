// The chip above the commit list choosing whose commits the list shows: the view's own revisions,
// the current branch, all branches, all refs, or one local branch, remote branch or tag; or the
// stashes instead of commits. Clicking it opens a popup with a filter field over the list of
// choices.
#pragma once

#include "git/Repository.h"

#include <QToolButton>

class QFrame;
class QLineEdit;
class QListWidget;
class QListWidgetItem;

namespace gitq {

// A rounded "chip" look for tool buttons with a menu (or a popup of their own) in the find bar.
QString chipStyleSheet();

class BranchPicker : public QToolButton {
    Q_OBJECT
public:
    // A choice ("spec") is one of these, or a full ref name (refs/heads/x, refs/remotes/o/x,
    // refs/tags/v1). Empty: no choice, the view's own revisions.
    static QString headSpec() { return QStringLiteral("HEAD"); }
    static QString branchesSpec() { return QStringLiteral("--branches"); }
    static QString allSpec() { return QStringLiteral("--all"); }
    // The stashes (stash@{0}, stash@{1}, ...) instead of commits.
    static QString stashesSpec() { return QStringLiteral("--stashes"); }

    explicit BranchPicker(QWidget *parent = nullptr);

    void setRefs(const RefSet &refs);
    // The revisions of the view shown as text ("--all", "master..topic"); empty if it has none
    // (it shows the current branch).
    void setViewRevisions(const QString &text);
    QString choice() const { return m_choice; }
    // Shows `spec` as the choice; doesn't emit chosen().
    void setChoice(const QString &spec);

    void showPopup();
    bool isPopupVisible() const;

signals:
    // The user picked `spec` (possibly the one already shown).
    void chosen(const QString &spec);

protected:
    void initStyleOption(QStyleOptionToolButton *option) const override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    QString label() const;
    void updateChip();
    void fillList();
    void refilter(const QString &text);
    // The next visible, selectable row from `row` in direction `dir` (+1 / -1), `steps` times;
    // `row` if there is none.
    int stepRow(int row, int dir, int steps) const;
    void choose(QListWidgetItem *item);

    RefSet m_refs;
    QString m_viewRevs;
    QString m_choice;
    QFrame *m_popup;
    QLineEdit *m_filter;
    QListWidget *m_list;
};

} // namespace gitq
