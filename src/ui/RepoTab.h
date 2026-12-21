// One open repository: its commit list, diff and file list, and everything behind them.
// MainWindow shows one RepoTab per tab. The RepoTab widget itself is the content of the Commits
// pane; diffPane() and filesPane() are the contents of the Diff and Files panes.
#pragma once

#include "Settings.h"
#include "git/DiffEngine.h"
#include "git/LogLoader.h"
#include "git/Ops.h"
#include "git/NearbyRefs.h"
#include "git/Repository.h"
#include "git/Search.h"
#include "git/Staging.h"
#include "git/Stashes.h"
#include "model/FileListModel.h"
#include "ui/DiffView.h"

#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QPointer>
#include <QSet>
#include <QTemporaryDir>
#include <QWidget>
#include <functional>
#include <memory>
#include <optional>

class QAction;
class QCheckBox;
class QFileSystemWatcher;
class QComboBox;
class QLabel;
class QLineEdit;
class QProgressBar;
class QRadioButton;
class QSpinBox;
class QTimer;
class QToolButton;
class QTreeView;

namespace gitq {

class BranchPicker;
class BusyOverlay;
class Choice;
class CommitPane;
class FileListDelegate;
class CommitListView;
class CommitModel;
class GraphDelegate;
class RangeDiffWindow;
class ReflogWindow;
class ReviewWindow;

class RepoTab : public QWidget {
    Q_OBJECT
public:
    // `prefix`: directory that relative paths in `args` are relative to (empty: repo root).
    RepoTab(Repository repo, const QStringList &args, const QString &prefix, QWidget *parent = nullptr);
    ~RepoTab() override;

    QWidget *diffPane() const { return m_diffPane; }
    QWidget *filesPane() const { return m_filesPane; }
    QWidget *commitPane() const;

    QString repoPath() const { return m_repoPath; }   // .git directory: identifies the repository
    QString displayPath() const;                      // work tree (or .git directory if bare)
    QString title() const;                            // short name for the tab
    QStringList args() const { return m_args; }
    QString prefix() const { return m_prefix; }

    // Loads the commits the first time the tab is shown.
    void activate();
    bool isActivated() const { return m_activated; }

    // Select a commit if it is in the view; returns false otherwise.
    bool selectCommit(const Oid &id, bool addToHistory = true);
    // Select a commit once it is loaded (now, if it is), and scroll its diff to `line` of `file`
    // (new side) if given; reports in the status bar if the view doesn't contain it.
    void revealCommit(const Oid &id, const QString &file = {}, int line = 0);

    // Commands of the window's menus.
    void startLoad(bool keepSelection);
    void rereadRefs();
    void showRefsDialog();
    // The reflog window, showing the reflog of `ref` (a full ref name, or HEAD).
    void showReflog(const QString &ref = QStringLiteral("HEAD"));
    ReflogWindow *reflogWindow() const;
    // Compares an earlier version of `ref` (a full ref name, or HEAD) with where it is now, like git
    // range-diff: `oldTip` named `oldLabel`, or with a null `oldTip` its previous position.
    void compareVersions(const QString &ref, const Oid &oldTip = {}, const QString &oldLabel = {});
    RangeDiffWindow *rangeDiffWindow() const;
    // The review window, reviewing `ref` (a full ref name; empty: the branch the list shows, else
    // the one checked out): the changes it makes since it left its base, file by file.
    void reviewBranch(const QString &ref = {});
    ReviewWindow *reviewWindow() const;
    void startGitGui();
    const QList<ViewDef> &views() const { return m_views; }
    int currentView() const { return m_currentView; }
    void showView(int index);
    void newView();
    void editView();
    void deleteView();
    // Whose commits the list shows in place of the view's revisions (the branch picker's choice):
    // empty for the view's own, HEAD, --branches, --all or a full ref name; or the stashes instead
    // of commits (BranchPicker::stashesSpec()). Kept across views.
    QString branch() const { return m_branch; }
    void setBranch(const QString &spec);
    // The list shows the stashes, one row each (stash@{0} first), instead of commits. A stash's
    // diff has two sections: what was staged and what was not (DiffEngine::diffStash()).
    bool showingStashes() const;
    const QList<StashEntry> &stashes() const { return m_stashes; }

    // Re-reads the local changes (index, work tree, HEAD) and updates the local changes rows, their
    // diff and the Commit pane if they changed. Called when the git directory changes, when the
    // window is activated and after staging operations.
    void refreshLocalChanges();
    // Restores the files of the last discard / delete.
    bool canUndoDiscard() const { return !m_discards.isEmpty() && !localOpBusy(); }
    void undoDiscard();

    // Settings changed (preferences, font size, theme): re-apply them and redisplay.
    void applySettings();
    void settingsChanged(bool reload);
    QByteArray listHeaderState() const;

signals:
    void statusMessage(const QString &text, int timeout);
    void viewsChanged();
    void branchChanged();
    void raiseRequested();   // a blame window navigated to a commit of this tab
    // Open the repository at `path` (a submodule's) in a tab and reveal `commit` there (if not null).
    void openRepositoryRequested(const QString &path, const gitq::Oid &commit, const QString &file, int line);

private:
    struct DiffJob {
        DiffResult diff;
        QStringList tree;
        quint64 seq = 0;
    };
    struct LocalState {
        bool index = false, workdir = false;   // local changes rows that should exist
        Oid head;
        QString headBranch;
        StagedSummary staged;
        Oid stash;            // Repository::stash()
        int stashCount = 0;
    };
    struct LocalOpJob {
        OpResult result;
        QList<DiscardBackup> backups;
    };
    // The git commands of a staging operation, run in the background with a repository of its own.
    using LocalWork = std::function<OpResult(const Repository &repo, QList<DiscardBackup> *backups)>;

    // construction
    void buildUi();
    void buildShortcuts();

    // loading
    void onCommitsLoaded(const CommitPtrList &batch);
    void onLoadFinished(const QString &error);
    void refreshAfterChange();
    // The options of the view shown with the branch picker's choice applied; `viewRevisions` gets
    // the view's own revisions as text.
    LogOptions currentOptions(QString *error, QString *viewRevisions = nullptr);
    // The user picked `spec` in the branch picker (or a ref label's menu): list its commits.
    void chooseBranch(const QString &spec);
    // The ref the branch picker chose is gone: back to the view's revisions (and say so).
    bool dropMissingBranch();
    // Whether the local changes rows may be listed with the branch picker's choice. They belong to
    // the branch checked out: not with another branch, a remote branch or a tag chosen, even one
    // with HEAD among its commits.
    bool choiceShowsLocalChanges() const;
    // The refs the commit list labels: the repository's, and a label for each extra tip.
    RefSet modelRefs() const;
    // A commit from the reflog: selected in the list, which first gets it as an extra tip (labelled
    // `label`) if the view doesn't contain it.
    void showFromReflog(const Oid &id, const QString &label);
    // The stash listed with commit `id` (nullptr if the list doesn't show stashes, or not that one).
    const StashEntry *stashOf(const Oid &id) const;
    // The parent links of the header of `c`: a stash's is the commit it was made on.
    QList<DiffView::Link> parentLinks(const CommitInfo &c);
    // A commit link of the diff's header followed: selected, or with the stashes listed, shown
    // among the commits the list showed before (its base, say).
    void followCommitLink(const Oid &id);
    // Back from the stashes to the commits the list showed before them.
    void leaveStashes();
    void stashMenu(const StashEntry &s, const QPoint &pos);
    // The file of the diff shown whose FileDiff::id() is `id` (nullptr if none).
    const FileDiff *shownFile(const QString &id) const;

    // selection & display
    void onCurrentRowChanged(int row);
    // The selection of the commit list changed: one commit, or the combined diff of a range of rows.
    void onListSelectionChanged();
    void showCommit(const Oid &id);
    // Combined diff of the rows `top` (newest) to `bottom` (oldest): from bottom's parent to top.
    void showCommitRange(int top, int bottom);
    void showRangeDiff(const Oid &from, const Oid &to, const QString &header = {});
    void startDiff();
    void onDiffReady();
    // Shows the header of the commit or range shown (keeping the scroll position); the diff is
    // appended after it.
    void showDiffHeader();
    // Redisplays the header and the diff shown (the header's content changed).
    void redisplayDiff();
    void fillFileList();
    // The file list shows the changes (Flat / Grouped), not the commit's tree.
    bool changesMode() const;
    FileListModel::Mode fileListMode() const;
    void onFileListModeChanged();
    // Re-expands the file list's nodes after a refill (folders as the user left them, submodules
    // whose files are in the diff).
    void restoreFileExpansion();
    void onFileNodeExpanded(const QModelIndex &idx, bool expanded);
    // `idx`, or its outermost collapsed ancestor if it is hidden.
    QModelIndex visibleFileIndex(QModelIndex idx) const;
    // The file list's selection, kept across refills of the list by node: "f:<path>" a file or
    // submodule, "d:<path>" a folder, "c" the "Comments" row.
    struct FileSelection {
        QStringList keys;
        QString current;
        QHash<QString, QStringList> folderFiles;   // the files of each folder selected
        QSet<QString> files;                       // every file selected, folders' files included
        FileListModel::Mode mode = FileListModel::Flat;
        bool fullTree = false;
    };
    static QString fileNodeKey(const QModelIndex &idx);
    QModelIndex fileNodeIndex(const QString &key) const;
    FileSelection saveFileSelection() const;
    // The same nodes; in another layout, the same files (under the outermost folders that hold
    // only selected files).
    void restoreFileSelection(const FileSelection &s);
    // Selects the row of `path` ("Comments" if empty; no row without it), the file the diff shows,
    // unless the selection already holds it. Not with "Selected files only": there the list picks
    // the files.
    void selectFileRow(const QString &path);
    // The diff was scrolled: the file on top is `path`.
    void followDiffTop(const QString &path);
    // `paths` in the order of the diff (those not in it last).
    QStringList inDiffOrder(const QStringList &paths) const;
    DiffOptions diffOptions() const;
    QString headlineOf(const Oid &id);
    int selectedRow() const;
    void selectRow(int row);
    void moveSelection(int delta);
    void goHistory(int delta);
    void goToParent(int n);
    void gotoCommitFromField();
    // The user moved to the row `idx` of the file list (click or keys): show its file in the diff
    // (a folder: its first file there), or in Full tree mode, the file's contents.
    void onFileClicked(const QModelIndex &idx);

    // find
    void findChanged();
    void runFind();
    void findNext(int dir);
    FindSpec currentFindSpec() const;

    // context menus / commands
    void rowMenu(int row, const QPoint &pos);
    void refMenu(int row, const RefInfo &ref, const QPoint &pos);
    void fileMenu(const QPoint &pos);
    void diffMenu(const DiffLineInfo &info, const QPoint &pos);
    void makePatch(const Oid &id);
    void writeCommit(const Oid &id);
    void createTag(const Oid &id);
    void createBranch(const Oid &id);
    void cherryPick(const Oid &id);
    void revertCommit(const Oid &id);
    void resetHere(const Oid &id);
    void findCommonDescendant(const Oid &id);
    void compareWithMarked(const Oid &id);
    void copyReference(const Oid &id);
    void checkoutBranch(const RefInfo &ref);
    void renameBranch(const RefInfo &ref);
    void removeBranch(const RefInfo &ref);
    void externalDiff(const QString &path);
    // Commit of the diff's old side (first parent) or new side of the file `id` (its
    // FileDiff::id()), or none if there is none. A stash's: by the file's section (its base and
    // index commits for a staged file, the index and stash commits for an unstaged one, its
    // untracked files' commit for an untracked one).
    std::optional<Oid> sideCommit(bool oldSide, const QString &id = {}) const;
    // Blame the file `id` on the old or new side of the diff; inside a submodule, in the submodule.
    void blame(const QString &id, bool oldSide, int line);
    // Open the submodule at or containing `path` in a tab, at `commit` (null: the one shown).
    void openSubmodule(const QString &path, const Oid &commit);
    bool canOpenSubmodule(const QString &path) const;
    void showLineOrigin(const DiffLineInfo &info);
    void reportOp(const OpResult &r, const QString &what);

    // commit preparation
    // Which local changes row (if any) the diff shows, i.e. which buttons it gets.
    DiffView::ActionSet localActionSet() const;
    void updateLocalUi();
    void updateCommitPane();
    void onLocalStateReady();
    // The files selected in the file list (folder rows: their files), or just `clicked` if it is
    // not among them.
    QStringList selectedFiles(const QString &clicked) const;
    // The files listed under the folder node `folder` (full path).
    QStringList folderFiles(const QString &folder) const;
    // `paths` plus the old paths of renamed files among them.
    QStringList withOldPaths(const QStringList &paths) const;
    QStringList allLocalFiles() const;
    void fileAction(const QStringList &paths, int action);
    void hunkAction(const QString &path, int hunk, int action);
    // A staging operation (stage, unstage, discard, delete, undo discard): `work` runs in the
    // background. Until the view shows its outcome no other one can be started: the buttons of the
    // files `files`, or of hunk `hunk` of `hunkFile`, disappear, the other buttons are disabled, and
    // the Diff and Files panes show a spinner with `busyText`. `what` names the operation in a failure
    // message, `okMessage` is shown in the status bar when it succeeds.
    void startLocalOp(const QString &what, const QString &busyText, const QString &okMessage, LocalWork work,
                      const QStringList &files, const QString &hunkFile = {}, int hunk = -1);
    void onLocalOpDone();
    bool localOpBusy() const { return m_opPhase != LocalOpPhase::None; }
    // After the operation: ends it once nothing that shows its outcome is still to come (the local
    // state being read, the diff of the row shown, the reload that brings rows back).
    void settleLocalOp();
    void endLocalOp();
    void afterLocalOp(const OpResult &r, const QString &what, const QList<DiscardBackup> &backups);
    void onCommitted(const OpResult &r);

    // state
    Repository m_repo;
    QString m_repoPath;
    QStringList m_args;
    QString m_prefix;
    bool m_activated = false;
    RefSet m_refs;
    QList<ViewDef> m_views;
    int m_currentView = 0;
    QString m_branch;   // see branch()
    // Commits the list shows besides the view's (lost commits from the reflog), with the label
    // shown on each ("HEAD@{2}"); until another view or branch is chosen.
    struct ExtraTip {
        Oid id;
        QString label;
    };
    QList<ExtraTip> m_extraTips;
    QPointer<ReflogWindow> m_reflogWindow;
    QPointer<RangeDiffWindow> m_rangeDiffWindow;
    QPointer<ReviewWindow> m_reviewWindow;
    // The stashes listed (with the stashes shown), and the choice the list had before them.
    QList<StashEntry> m_stashes;
    QString m_branchBeforeStashes;
    LogOptions m_opts;
    QElapsedTimer m_loadTimer;

    CommitModel *m_model;
    GraphDelegate *m_delegate;
    CommitListView *m_list;
    LogLoader *m_loader;
    SearchWorker *m_searcher;

    // Pane contents other than this widget; owned by this tab but parented to the window's panes.
    QPointer<QWidget> m_diffPane, m_filesPane;
    QToolButton *m_backBtn, *m_fwdBtn;
    BranchPicker *m_branchPicker;
    QProgressBar *m_progress;
    QLineEdit *m_findEdit;
    QAction *m_findUp, *m_findDown, *m_findCase, *m_findRegex;
    Choice *m_findWhat;   // all fields, headline, message, author, committer, paths, -S, -G, go to commit
    QTimer *m_findTimer;
    QLineEdit *m_searchEdit;
    QToolButton *m_modeDiff, *m_modeOld, *m_modeNew;
    QToolButton *m_unified, *m_split;
    QSpinBox *m_contextSpin;
    QToolButton *m_ignoreSpace;   // -b; the other white space options are in the ⋯ menu
    QAction *m_ignoreSpaceAction, *m_ignoreAllSpace, *m_ignoreSpaceAtEol, *m_ignoreBlankLines;
    Choice *m_diffAlgorithm;
    QAction *m_indentHeuristic;
    QCheckBox *m_onlySelected;
    Choice *m_wordDiff;
    Choice *m_submoduleMode;
    DiffView *m_diff;
    QToolButton *m_flatMode, *m_groupedMode, *m_treeMode, *m_fullTreeMode;
    bool m_showingFullTree = false;   // the file list shows all files of the commit
    QTreeView *m_files;
    FileListModel *m_fileModel;
    FileListDelegate *m_fileDelegate;
    QToolButton *m_stageAllBtn, *m_unstageAllBtn;
    QPointer<CommitPane> m_commitPane;

    // The all-zero id is a valid selection (local uncommitted changes), hence the flag.
    Oid m_selected;
    bool m_hasSelection = false;
    std::optional<Oid> m_pendingSelect;
    std::optional<Oid> m_revealId;   // revealCommit() before / while loading
    struct PendingLine {
        Oid commit;
        QString path;
        int line = 0;
    };
    std::optional<PendingLine> m_pendingLine;   // scroll there once that commit's diff is shown
    // A hunk staged / unstaged / discarded: once the local changes are shown again, the hunk that
    // follows it is shown where it was (`lineOffset` lines below the top of the diff view).
    struct HunkAnchor {
        Oid commit;
        QString path;
        int hunk = 0;
        int lineOffset = 0;
        QStringList filesBefore, filesAfter;   // the other files shown then, in order
    };
    std::optional<HunkAnchor> m_hunkAnchor;
    // Returns the file it scrolled to (empty: none).
    QString applyHunkAnchor();
    // "Selected files only": the files the diff shows (empty: all), the files of the diff they
    // were picked from in order, and that diff's commit / range. When the files go away (staged,
    // say), the next file still there is shown, else the one before.
    QStringList m_onlyFiles, m_onlyOrder;
    QString m_onlyKey;
    // The file list is being refilled or its selection set by the program: not a selection by the user.
    bool m_fillingFiles = false;
    bool m_scrollingFromList = false;   // the diff scrolls to what the file list selected: keep the selection
    // The diff is being rendered again (its scroll position kept): not a scroll by the user.
    bool m_renderingDiff = false;
    QString m_filesKey;   // diffKey() of the diff the file list was last filled for
    // Where the diff is: the file on top and the lines into it (or the scroll value, above the
    // files), to come back to it once it is rendered again with files added or gone.
    struct DiffPlace {
        QString file;
        int offset = 0;
        int value = 0;
    };
    DiffPlace diffPlace() const;
    void restoreDiffPlace(const DiffPlace &p);
    // The commit list is reloaded (after staging, say): the place in the diff and the file list's
    // selection, for when the same diff is shown again.
    struct ReloadKeep {
        QString key;
        DiffPlace place;
        FileSelection files;
    };
    std::optional<ReloadKeep> m_reloadKeep;
    bool m_filledFullTree = false;   // the file list holds all files of the commit (Full tree)
    bool onlySelectedActive() const;
    QString diffKey() const;
    // Picks the files to show of `diff` (updating m_onlyFiles), returns the diff to display.
    DiffResult onlySelectedDiff(const DiffResult &diff, bool *switched = nullptr);
    void onFileSelectionChanged();
    void selectFilesInList(const QStringList &paths);
    // The file list's nodes for the commit shown (reset for another one, see startDiff()):
    QSet<QString> m_expandedSubmodules;         // submodules whose files are shown (SubmoduleLog)
    QSet<QString> m_treeExpanded;               // Full tree mode: expanded folders
    QSet<QString> m_collapsedFolders;           // Grouped / Tree modes: collapsed folders
    QSet<QString> m_collapsedSubmodules;        // collapsed submodule nodes whose files are in the diff anyway
    bool m_selectFirstWhenDone = false;
    QList<Oid> m_history;
    int m_historyIndex = -1;
    bool m_navigating = false;

    bool m_rangeDiff = false;
    bool m_rangeValid = false;
    QString m_rangeHeader;
    Oid m_diffFrom, m_diffTo;
    DiffResult m_lastDiff;
    quint64 m_diffSeq = 0;
    QFutureWatcher<DiffJob> m_diffWatcher;
    QFutureWatcher<NearbyRefs> m_nearbyWatcher;
    QFutureWatcher<LocalState> m_localWatcher;
    bool m_localPending = false;    // refresh again when the running one is done
    quint64 m_quietDiffSeq = 0;     // a refresh of the diff shown: redisplay only if it changed
    QFileSystemWatcher *m_gitWatcher = nullptr;
    QTimer *m_refreshTimer = nullptr;
    QList<QList<DiscardBackup>> m_discards;   // backups of discards / deletes, oldest first
    // The staging operation in progress: its git commands run, then the view is refreshed (the
    // diffs started after m_opDiffSeq show its outcome).
    enum class LocalOpPhase { None, Running, Refreshing };
    LocalOpPhase m_opPhase = LocalOpPhase::None;
    QFutureWatcher<LocalOpJob> m_opWatcher;
    QString m_opWhat, m_opOkMessage;
    quint64 m_opDiffSeq = 0;
    bool m_opStatePending = false;   // Refreshing: the local state is still being read
    quint64 m_diffDoneSeq = 0;       // the last diff onDiffReady() took (shown, or unchanged)
    bool m_loading = false;          // startLoad() until onLoadFinished()
    BusyOverlay *m_diffBusy = nullptr, *m_filesBusy = nullptr;
    std::shared_ptr<std::atomic<bool>> m_nearbyCancel;
    FindSpec m_findSpec;
    bool m_contentSearchDone = true;

    QList<std::shared_ptr<QTemporaryDir>> m_tempDirs;
};

} // namespace gitq
