// Comparing two versions of a branch, like `git range-diff`: before and after a rebase, an amend or
// a force-push. The old version is one of the branch's earlier positions (its reflog) or its
// upstream; the new one is where it is now. A list pairs the commits of the two versions (unchanged,
// changed, removed, added), and below it each pair that differs shows the diff of its two patches.
#pragma once

#include "git/RangeDiff.h"

#include <QFutureWatcher>
#include <QWidget>
#include <atomic>
#include <memory>

class QCheckBox;
class QComboBox;
class QLabel;
class QTreeWidget;

namespace gitq {

class DiffView;

class RangeDiffWindow : public QWidget {
    Q_OBJECT
public:
    RangeDiffWindow(const QString &repoPath, const RefSet &refs, QWidget *parent = nullptr);
    ~RangeDiffWindow() override;

    // Compares an earlier version of `ref` (a full ref name, or HEAD) with where it is now: `oldTip`,
    // named `oldLabel`, or with a null `oldTip` the newest earlier position in its reflog.
    void compare(const QString &ref, const Oid &oldTip = {}, const QString &oldLabel = {});
    QString ref() const { return m_ref; }
    // The refs moved: compares again if the branch did.
    void setRefs(const RefSet &refs);
    const RangeDiff &result() const { return m_result; }
    bool isComputing() const { return m_watcher.isRunning(); }

signals:
    // A commit of either version, for the commit list; `label` names it ("topic@{1}~2").
    void commitActivated(const gitq::Oid &id, const QString &label);

private:
    struct Version {
        Oid id;
        QString label;    // "topic@{1}", "origin/topic"
        QString detail;   // the reflog message and when, or "upstream"
    };
    struct Job {
        quint64 seq = 0;
        Oid newTip;
        Oid oldTip;
        QString oldLabel;
        QList<Version> versions;
        RangeDiffBase base;
        RangeDiff diff;
        QString error;
    };
    void recompute();
    void onComputed();
    void fillPairs();
    void showDiff();
    QString refShort() const;
    Oid tipOf(const RefSet &refs) const;
    QString commitLabel(bool oldSide, int index) const;
    void pairMenu(const QPoint &pos);
    void activatePair(bool oldSide);

    QString m_repoPath;
    RefSet m_refs;
    QString m_ref;
    Oid m_oldTip, m_newTip;
    QString m_oldLabel;
    QString m_base;   // empty: automatic, else the full name of the branch to leave out
    QList<Version> m_versions;
    RangeDiff m_result;
    RangeDiffBase m_resultBase;

    QComboBox *m_oldCombo, *m_baseCombo;
    QLabel *m_newLabel;
    QCheckBox *m_sideBySide;
    QTreeWidget *m_pairs;
    DiffView *m_diff;
    QFutureWatcher<Job> m_watcher;
    std::shared_ptr<std::atomic<bool>> m_cancel;
    quint64 m_seq = 0;
    bool m_filling = false;   // the combos or the pairs list are filled by the program
    bool m_syncing = false;   // the pairs list and the diff follow each other
};

} // namespace gitq
