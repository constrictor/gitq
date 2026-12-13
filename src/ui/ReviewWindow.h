// Reviewing a branch: the changes it makes since it left its base branch (the diff from their merge
// base to the branch), with a "Viewed" checkbox on each file, in the file list and in the file's
// header bar in the diff. The progress is shown above the file list. The marks are kept in the
// repository (Reviews): a file whose changes differ from the ones viewed (the branch got a commit,
// was amended) is unchecked again. Everything stays local.
#pragma once

#include "git/DiffEngine.h"
#include "git/Repository.h"
#include "git/Review.h"

#include <QFutureWatcher>
#include <QHash>
#include <QWidget>

class QCheckBox;
class QComboBox;
class QLabel;
class QProgressBar;
class QPushButton;
class QTreeView;

namespace gitq {

class DiffView;
class FileListDelegate;
class FileListModel;

class ReviewWindow : public QWidget {
    Q_OBJECT
public:
    ReviewWindow(const QString &repoPath, const RefSet &refs, QWidget *parent = nullptr);
    ~ReviewWindow() override;

    // Reviews `topic` (a full ref name; HEAD: the branch checked out) against `base` if given, else
    // the base chosen for it before, else a likely one (Reviews::defaultBase).
    void review(const QString &topic, const QString &base = {});
    // The refs moved: shows the review again if the branch or its base did (files changed since
    // they were viewed are unchecked).
    void setRefs(const RefSet &refs);

    QString topic() const { return m_topic; }
    QString base() const { return m_state.base; }
    bool isComputing() const { return m_watcher.isRunning(); }
    // The files the branch changes, in the diff's order, and how far the review is.
    QStringList files() const { return m_files; }
    int viewState(const QString &path) const;   // DiffView::ViewedState
    int viewedCount() const;
    QString error() const { return m_error; }
    // Marks a file viewed (with its changes as they are now) or not; saved at once.
    void setViewed(const QString &path, bool viewed);
    // Shows the first file after the current one that is not viewed (wrapping around).
    void nextUnviewed();

protected:
    bool eventFilter(QObject *o, QEvent *e) override;

private:
    struct Job {
        quint64 seq = 0;
        Oid topicTip, baseTip, mergeBase;
        QList<QPair<Oid, QString>> commits;   // the branch's own, newest first
        bool truncated = false;
        DiffResult diff;
        QHash<QString, QString> fingerprints;   // path -> Reviews::fingerprint
        QString error;
    };
    static QString shortName(const QString &ref);
    Oid tipOf(const RefSet &refs, const QString &ref) const;
    void fillBaseCombo();
    void recompute();
    void onComputed();
    QHash<QString, int> viewStates() const;
    // The marks changed: the file list, the diff's checkboxes and the progress follow.
    void updateViewed();
    // Shows the diff (the files not viewed, with "Hide viewed files"), keeping the place in it.
    void showDiff();
    QString headerText() const;
    void selectInList(const QString &path);
    void save();

    Repository m_repo;
    QString m_repoPath;
    RefSet m_refs;
    QString m_topic;
    ReviewState m_state;
    QString m_error;
    QString m_saveError;   // the marks could not be saved

    // The review shown.
    Oid m_topicTip, m_baseTip, m_mergeBase;
    QList<QPair<Oid, QString>> m_commits;
    bool m_truncated = false;
    DiffResult m_diffResult;
    QHash<QString, QString> m_fingerprints;
    QStringList m_files;
    QString m_shownExtra;   // "Hide viewed files": a viewed file shown anyway, the one chosen in the list

    QLabel *m_topicLabel;
    QComboBox *m_baseCombo;
    QCheckBox *m_hideViewed, *m_sideBySide;
    QPushButton *m_nextButton;
    QLabel *m_progressLabel;
    QProgressBar *m_progress;
    QTreeView *m_fileView;
    FileListModel *m_fileModel;
    FileListDelegate *m_fileDelegate;
    DiffView *m_diff;
    QFutureWatcher<Job> m_watcher;
    quint64 m_seq = 0;
    bool m_filling = false;   // the base combo or the file list are filled by the program
    bool m_syncing = false;   // the file list and the diff follow each other
};

} // namespace gitq
