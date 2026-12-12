// The reflog of HEAD or of a branch: where it pointed before, newest first, with the commits that no
// branch holds any more marked as lost. From here a commit can be shown in the commit list (lost
// ones are added to it), diffed against the ref's current commit, kept with a new branch, checked
// out or reset to.
#pragma once

#include "git/Reflog.h"

#include <QFutureWatcher>
#include <QWidget>
#include <optional>

class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;
class QTreeWidget;

namespace gitq {

class ReflogWindow : public QWidget {
    Q_OBJECT
public:
    ReflogWindow(const QString &repoPath, const RefSet &refs, QWidget *parent = nullptr);

    // Shows the reflog of `ref` (a full ref name, or HEAD).
    void showRef(const QString &ref);
    QString ref() const { return m_ref; }
    // The refs moved: reads the reflogs again, keeping the entry selected.
    void refresh(const RefSet &refs);
    const Reflog &reflog() const { return m_log; }
    bool isLoading() const { return m_watcher.isRunning(); }

signals:
    // "Show in list": the commit of the entry `label` ("HEAD@{2}").
    void showCommitRequested(const gitq::Oid &id, const QString &label);
    void diffRequested(const gitq::Oid &from, const gitq::Oid &to, const QString &header);
    void createBranchRequested(const gitq::Oid &id);
    void resetRequested(const gitq::Oid &id);
    void checkoutRequested(const gitq::Oid &id);
    // Compare versions: the entry's commit, as an earlier version of `ref`, with where it is now.
    void compareRequested(const QString &ref, const gitq::Oid &oldTip, const QString &label);

private:
    struct Job {
        QStringList refs;
        Reflog log;
        quint64 seq = 0;
    };
    void reload();
    void onLoaded();
    void populate();
    const ReflogEntry *currentEntry() const;
    // The commit the ref points to now (null if it is gone).
    Oid currentTip() const;
    QString label(const ReflogEntry &e) const;
    void updateButtons();
    void entryMenu(const QPoint &pos);
    void showInList();
    void diffWithCurrent();
    void compareWithCurrent();

    QString m_repoPath;
    RefSet m_refs;
    QString m_ref = QStringLiteral("HEAD");
    Reflog m_log;
    QComboBox *m_refCombo;
    QCheckBox *m_onlyLost;
    QLabel *m_summary;
    QTreeWidget *m_table;
    QPushButton *m_showBtn, *m_diffBtn, *m_compareBtn, *m_branchBtn;
    QFutureWatcher<Job> m_watcher;
    quint64 m_seq = 0;
    bool m_settingCombo = false;
    // Selected before a reload: selected again (the same commit and action, its index may have moved).
    struct Keep {
        Oid id;
        QString message;
    };
    std::optional<Keep> m_keep;
};

} // namespace gitq
