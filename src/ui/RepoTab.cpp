#include "ui/RepoTab.h"

#include "git/Blame.h"
#include "git/Ops.h"
#include "git/Reflog.h"
#include "model/CommitModel.h"
#include "model/FileListModel.h"
#include "ui/BlameWindow.h"
#include "ui/BranchPicker.h"
#include "ui/BusyOverlay.h"
#include "ui/Choice.h"
#include "ui/CommitListView.h"
#include "ui/CommitPane.h"
#include "ui/Dialogs.h"
#include "ui/FileListDelegate.h"
#include "ui/Glyphs.h"
#include "ui/GraphDelegate.h"
#include "ui/RangeDiffWindow.h"
#include "ui/ReviewWindow.h"
#include "ui/ReflogWindow.h"
#include "ui/Segmented.h"
#include "ui/ViewDialog.h"

#include <QAction>
#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QScopedValueRollback>
#include <QClipboard>
#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QTreeView>
#include <QMenu>
#include <QMessageBox>
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QRadioButton>
#include <QScrollBar>
#include <QScopeGuard>
#include <QSettings>
#include <QShortcut>
#include <QSpinBox>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QtConcurrent>

#ifdef __GLIBC__
#include <malloc.h>
#endif

namespace gitq {

namespace {
constexpr int kFindPaths = 5;   // "touching paths" in the find bar's choice
constexpr int kFindGoto = 8;    // "go to commit" (id prefix, ref or revision) in the find bar's choice

QString fileCount(int n) { return n == 1 ? RepoTab::tr("1 file") : RepoTab::tr("%1 files").arg(n); }
}

RepoTab::RepoTab(Repository repo, const QStringList &args, const QString &prefix, QWidget *parent)
    : QWidget(parent), m_repo(std::move(repo)), m_args(args), m_prefix(prefix) {
    m_repoPath = m_repo.path();

    // View 0: "All files" (command line revisions without paths); view 1: full command line if it has paths.
    ViewDef all;
    all.name = tr("All files");
    int dd = int(args.indexOf(QStringLiteral("--")));
    all.args = dd >= 0 ? args.mid(0, dd) : args;
    m_views << all;
    QString err;
    LogOptions parsed = RevArgs::parse(args, &m_repo, &err);
    if (!parsed.paths.isEmpty()) {
        ViewDef cmd;
        cmd.name = tr("Command line");
        cmd.args = args;
        if (dd < 0) {   // paths were recognised without "--": normalise
            QStringList revArgs;
            for (const QString &a : args)
                if (!parsed.paths.contains(a)) revArgs << a;
            m_views[0].args = revArgs;
            cmd.args = revArgs;
            cmd.args << QStringLiteral("--") << parsed.paths;
        }
        m_views << cmd;
        m_currentView = 1;
    }
    for (const ViewDef &v : Settings::instance().views) m_views << v;

    m_model = new CommitModel(this);
    m_model->setDateFormat(Settings::instance().dateFormat);
    m_model->setRelativeDates(Settings::instance().relativeDates);
    m_loader = new LogLoader(this);
    m_searcher = new SearchWorker(this);
    m_fileModel = new FileListModel(this);

    buildUi();
    buildShortcuts();
    QByteArray hdr = QSettings().value(QStringLiteral("window/listHeader")).toByteArray();
    if (!hdr.isEmpty()) m_list->header()->restoreState(hdr);
    applySettings();

    // Relative dates age: repaint the list now and then.
    auto *dateTimer = new QTimer(this);
    dateTimer->setInterval(60 * 1000);
    connect(dateTimer, &QTimer::timeout, this, [this] {
        if (m_model->relativeDates() && isVisible()) m_list->viewport()->update();
    });
    dateTimer->start();

    connect(m_loader, &LogLoader::commitsLoaded, this, &RepoTab::onCommitsLoaded);
    connect(m_loader, &LogLoader::finished, this, &RepoTab::onLoadFinished);
    connect(m_searcher, &SearchWorker::matched, this, [this](const QList<Oid> &ids) { m_model->addHighlighted(ids); });
    connect(m_searcher, &SearchWorker::finished, this, [this] { m_contentSearchDone = true; });
    connect(&m_diffWatcher, &QFutureWatcher<DiffJob>::finished, this, &RepoTab::onDiffReady);
    connect(&m_nearbyWatcher, &QFutureWatcher<NearbyRefs>::finished, this, [this] {
        NearbyRefs n = m_nearbyWatcher.result();
        if (n.id == m_selected && !m_rangeDiff) m_diff->showNearby(n, Settings::instance().maxRefs);
    });

    // Local changes: re-read them when git changes the repository (index, HEAD, refs written by the
    // command line or another tool), shortly after the changes stop.
    connect(&m_localWatcher, &QFutureWatcher<LocalState>::finished, this, &RepoTab::onLocalStateReady);
    connect(&m_opWatcher, &QFutureWatcher<LocalOpJob>::finished, this, &RepoTab::onLocalOpDone);
    m_refreshTimer = new QTimer(this);
    m_refreshTimer->setSingleShot(true);
    m_refreshTimer->setInterval(300);
    connect(m_refreshTimer, &QTimer::timeout, this, &RepoTab::refreshLocalChanges);
    if (!m_repo.isBare()) {
        m_gitWatcher = new QFileSystemWatcher(this);
        const QString gitDir = QDir(m_repoPath).absolutePath();
        m_gitWatcher->addPaths({gitDir, QDir(gitDir).filePath(QStringLiteral("index")), QDir(gitDir).filePath(QStringLiteral("HEAD"))});
        // The folders of refs/stash and of its reflog: git stash drop and clear write only there
        // (a branch's ref and reflog are in folders below them).
        auto watchStash = [this, gitDir] {
            for (const QString &d : {QStringLiteral("refs"), QStringLiteral("logs/refs")}) {
                const QString path = QDir(gitDir).filePath(d);
                if (!m_gitWatcher->directories().contains(path) && QFileInfo(path).isDir()) m_gitWatcher->addPath(path);
            }
        };
        watchStash();
        auto changed = [this, gitDir, watchStash] {
            // Files replaced by renaming (index.lock -> index) drop out of the watch: watch them again.
            for (const QString &f : {QStringLiteral("index"), QStringLiteral("HEAD")}) {
                const QString path = QDir(gitDir).filePath(f);
                if (!m_gitWatcher->files().contains(path) && QFile::exists(path)) m_gitWatcher->addPath(path);
            }
            watchStash();   // logs/refs appears with the first reflog
            if (m_activated) m_refreshTimer->start();
        };
        connect(m_gitWatcher, &QFileSystemWatcher::directoryChanged, this, changed);
        connect(m_gitWatcher, &QFileSystemWatcher::fileChanged, this, changed);
    }

    if (!err.isEmpty()) {
        // Shown once the tab is in a window.
        QTimer::singleShot(0, this, [this, err] { emit statusMessage(err, 10000); });
    }
}

RepoTab::~RepoTab() {
    m_loader->cancel();
    m_searcher->cancel();
    if (m_nearbyCancel) m_nearbyCancel->store(true);
    m_diffWatcher.waitForFinished();
    m_nearbyWatcher.waitForFinished();
    m_localWatcher.waitForFinished();
    m_opWatcher.waitForFinished();   // git changing the index or the work tree
    delete m_diffPane;
    delete m_filesPane;
    delete m_commitPane;
}

QString RepoTab::displayPath() const {
    QString p = m_repo.workdir().isEmpty() ? m_repoPath : m_repo.workdir();
    return QDir::cleanPath(QFileInfo(p).absoluteFilePath());
}

QWidget *RepoTab::commitPane() const { return m_commitPane; }

QString RepoTab::title() const { return QFileInfo(displayPath()).fileName(); }

void RepoTab::activate() {
    if (m_activated) return;
    m_activated = true;
    startLoad(false);
}

QByteArray RepoTab::listHeaderState() const { return m_list->header()->saveState(); }

// ---------------------------------------------------------------------------
// Construction

void RepoTab::buildUi() {
    // --- commits pane: commit list + bars (this widget)
    auto *tl = new QVBoxLayout(this);
    tl->setContentsMargins(0, 0, 0, 0);
    tl->setSpacing(2);
    m_list = new CommitListView;
    m_list->setObjectName(QStringLiteral("commitList"));
    m_list->setModel(m_model);
    m_delegate = new GraphDelegate(m_model, m_list);
    m_list->setGraphDelegate(m_delegate);
    m_list->header()->setSectionResizeMode(CommitModel::SubjectColumn, QHeaderView::Stretch);
    m_list->header()->setSectionResizeMode(CommitModel::AuthorColumn, QHeaderView::Interactive);
    m_list->header()->setSectionResizeMode(CommitModel::DateColumn, QHeaderView::Interactive);
    m_list->header()->resizeSection(CommitModel::AuthorColumn, 180);
    m_list->header()->resizeSection(CommitModel::DateColumn, 160);

    // Find bar, above the list: back / forward through the selection history; a chip choosing whose
    // commits are listed (a branch, all branches, a tag...); one field, with match-case and regex
    // toggles and previous / next arrows inside it; a chip choosing what to search (or go to a commit
    // by id or revision); a progress bar while commits load.
    auto *fbar = new QHBoxLayout;
    fbar->setContentsMargins(2, 2, 2, 0);
    fbar->setSpacing(4);
    m_backBtn = new QToolButton;
    m_backBtn->setObjectName(QStringLiteral("backButton"));
    m_backBtn->setArrowType(Qt::LeftArrow);
    m_backBtn->setAutoRaise(true);
    m_backBtn->setEnabled(false);
    m_backBtn->setToolTip(tr("Back (Alt-Left)"));
    m_fwdBtn = new QToolButton;
    m_fwdBtn->setObjectName(QStringLiteral("forwardButton"));
    m_fwdBtn->setArrowType(Qt::RightArrow);
    m_fwdBtn->setAutoRaise(true);
    m_fwdBtn->setEnabled(false);
    m_fwdBtn->setToolTip(tr("Forward (Alt-Right)"));
    fbar->addWidget(m_backBtn);
    fbar->addWidget(m_fwdBtn);
    m_branchPicker = new BranchPicker;
    fbar->addWidget(m_branchPicker);
    m_findEdit = new QLineEdit;
    m_findEdit->setObjectName(QStringLiteral("findEdit"));
    m_findEdit->setClearButtonEnabled(true);
    m_findEdit->addAction(glyphIcon(Glyph::Search), QLineEdit::LeadingPosition);
    // Trailing actions are placed right to left.
    m_findDown = m_findEdit->addAction(glyphIcon(Glyph::ArrowDown), QLineEdit::TrailingPosition);
    m_findDown->setToolTip(tr("Find next, older (Return)"));
    m_findUp = m_findEdit->addAction(glyphIcon(Glyph::ArrowUp), QLineEdit::TrailingPosition);
    m_findUp->setToolTip(tr("Find previous, newer (Shift-Up, ?)"));
    m_findRegex = m_findEdit->addAction(QIcon(), QLineEdit::TrailingPosition);
    m_findRegex->setObjectName(QStringLiteral("findRegex"));
    m_findRegex->setCheckable(true);
    m_findRegex->setToolTip(tr("Regular expression"));
    m_findCase = m_findEdit->addAction(QIcon(), QLineEdit::TrailingPosition);
    m_findCase->setObjectName(QStringLiteral("findCase"));
    m_findCase->setCheckable(true);
    m_findCase->setChecked(true);   // gitk's default mode, "Exact"
    m_findCase->setToolTip(tr("Match case"));
    fbar->addWidget(m_findEdit, 1);

    m_findWhat = new Choice({tr("All fields"), tr("Headline"), tr("Message"), tr("Author"), tr("Committer"),
                             tr("Touching paths"), tr("Adding/removing string"), tr("Changing lines matching"),
                             tr("Commit id or revision")},
                            0, this);
    m_findWhat->setObjectName(QStringLiteral("findWhat"));
    auto *whatBtn = new QToolButton;
    whatBtn->setObjectName(QStringLiteral("findWhatButton"));
    whatBtn->setPopupMode(QToolButton::InstantPopup);
    whatBtn->setToolTip(tr("What to search"));
    whatBtn->setStyleSheet(chipStyleSheet());   // a rounded "chip" rather than a button
    auto *whatMenu = new QMenu(whatBtn);
    const QList<QAction *> what = m_findWhat->actions();
    whatMenu->addSection(tr("Commits whose text matches, in"));
    whatMenu->addActions(what.mid(0, 5));
    whatMenu->addSection(tr("Commits whose changes"));
    what[5]->setText(tr("Touch paths"));
    what[6]->setText(tr("Add or remove the string (-S)"));
    what[7]->setText(tr("Change lines matching (-G)"));
    whatMenu->addActions(what.mid(5, 3));
    whatMenu->addSection(tr("Go to"));
    what[kFindGoto]->setText(tr("Commit id, ref or revision"));
    whatMenu->addAction(what[kFindGoto]);
    whatBtn->setMenu(whatMenu);
    fbar->addWidget(whatBtn);
    m_progress = new QProgressBar;
    m_progress->setRange(0, 0);
    m_progress->setMaximumWidth(100);
    m_progress->setTextVisible(false);
    m_progress->hide();
    fbar->addWidget(m_progress);
    tl->addLayout(fbar);
    tl->addWidget(m_list, 1);

    // The chip shows the current choice; the toggles show their state by colour (line edit
    // actions have no checked look of their own).
    auto updateFindChrome = [this, whatBtn] {
        static const char *const chips[] = {QT_TR_NOOP("in: all fields"), QT_TR_NOOP("in: headline"),
                                            QT_TR_NOOP("in: message"), QT_TR_NOOP("in: author"),
                                            QT_TR_NOOP("in: committer"), QT_TR_NOOP("paths"),
                                            QT_TR_NOOP("-S string"), QT_TR_NOOP("-G regex"), QT_TR_NOOP("commit id")};
        static const char *const hints[] = {QT_TR_NOOP("Find commits"), QT_TR_NOOP("Find commits by headline"),
                                            QT_TR_NOOP("Find commits by message"), QT_TR_NOOP("Find commits by author"),
                                            QT_TR_NOOP("Find commits by committer"),
                                            QT_TR_NOOP("Find commits touching paths (space separated)"),
                                            QT_TR_NOOP("Find commits adding or removing a string"),
                                            QT_TR_NOOP("Find commits changing lines matching"),
                                            QT_TR_NOOP("Go to commit: id prefix, ref or revision")};
        const int i = qBound(0, m_findWhat->currentIndex(), kFindGoto);
        whatBtn->setText(tr(chips[i]));
        m_findEdit->setPlaceholderText(tr(hints[i]));
        const bool text = i != kFindPaths && i != kFindGoto;   // paths are matched as pathspecs
        m_findCase->setVisible(text);
        m_findRegex->setVisible(text);
        m_findUp->setVisible(i != kFindGoto);
        m_findDown->setToolTip(i == kFindGoto ? tr("Go to commit (Return)") : tr("Find next, older (Return)"));
        const QPalette pal = palette();
        auto tint = [&](QAction *a, Glyph g) {
            a->setIcon(glyphIcon(g, a->isChecked() ? pal.color(QPalette::Highlight)
                                                   : Settings::mix(pal.color(QPalette::Text), pal.color(QPalette::Base), 0.55)));
        };
        tint(m_findCase, Glyph::CaseSensitive);
        tint(m_findRegex, Glyph::Regex);
    };
    updateFindChrome();
    connect(m_findWhat, &Choice::currentIndexChanged, this, updateFindChrome);
    connect(m_findCase, &QAction::toggled, this, updateFindChrome);
    connect(m_findRegex, &QAction::toggled, this, updateFindChrome);

    // --- diff pane: one compact tool bar above the diff
    m_diffPane = new QWidget;
    auto *ll = new QVBoxLayout(m_diffPane);
    ll->setContentsMargins(0, 0, 0, 0);
    ll->setSpacing(2);
    auto *mbar = new QHBoxLayout;
    mbar->setContentsMargins(2, 2, 2, 0);
    mbar->setSpacing(4);
    // What to show: the diff, or the old or new version of the files (segmented buttons).
    auto *modes = new Segmented;
    m_modeDiff = modes->addButton(tr("Diff"), tr("Show the diff"), "modeDiff");
    m_modeOld = modes->addButton(tr("Old"), tr("Show the old version of the changed lines"), "modeOld");
    m_modeNew = modes->addButton(tr("New"), tr("Show the new version of the changed lines"), "modeNew");
    m_modeDiff->setChecked(true);
    mbar->addWidget(modes);
    mbar->addSpacing(6);

    // Unified or side-by-side diff.
    auto *layouts = new Segmented;
    m_unified = layouts->addButton(QString(), tr("Unified diff"), "viewUnified", glyphIcon(Glyph::Unified));
    m_split = layouts->addButton(QString(), tr("Side by side"), "viewSplit", glyphIcon(Glyph::Split));
    (Settings::instance().sideBySide ? m_split : m_unified)->setChecked(true);
    mbar->addWidget(layouts);
    mbar->addSpacing(6);

    m_contextSpin = new QSpinBox;
    m_contextSpin->setObjectName(QStringLiteral("contextSpin"));
    m_contextSpin->setRange(0, 1000);
    m_contextSpin->setValue(Settings::instance().diffContext);
    m_contextSpin->setPrefix(tr("Context "));
    m_contextSpin->setToolTip(tr("Lines of context around each change"));
    mbar->addWidget(m_contextSpin);

    m_ignoreSpace = new QToolButton;
    m_ignoreSpace->setObjectName(QStringLiteral("ignoreSpace"));
    m_ignoreSpace->setCheckable(true);
    m_ignoreSpace->setAutoRaise(true);
    m_ignoreSpace->setIcon(glyphIcon(Glyph::Whitespace));
    m_ignoreSpace->setToolTip(tr("Ignore changes in the amount of white space (git diff -b)"));
    m_ignoreSpace->setChecked(Settings::instance().ignoreSpace);
    mbar->addWidget(m_ignoreSpace);

    m_wordDiff = new Choice({tr("Line diff"), tr("Markup words"), tr("Color words")}, Settings::instance().wordDiff,
                            m_diffPane);
    m_wordDiff->setObjectName(QStringLiteral("wordDiff"));
    auto *wordBtn = new QToolButton;
    wordBtn->setObjectName(QStringLiteral("wordDiffButton"));
    wordBtn->setPopupMode(QToolButton::InstantPopup);
    wordBtn->setStyleSheet(chipStyleSheet());   // as the find bar's choices
    wordBtn->setToolTip(tr("Line or word diff"));
    auto *wordMenu = new QMenu(wordBtn);
    wordMenu->addActions(m_wordDiff->actions());
    wordBtn->setMenu(wordMenu);
    wordBtn->setText(m_wordDiff->currentText());
    connect(m_wordDiff, &Choice::currentIndexChanged, wordBtn, [this, wordBtn] { wordBtn->setText(m_wordDiff->currentText()); });
    mbar->addWidget(wordBtn);
    m_onlySelected = new QCheckBox(tr("Selected files only"));
    m_onlySelected->setObjectName(QStringLiteral("onlySelectedFiles"));
    m_onlySelected->setToolTip(tr("Show only the diff of the files selected in the file list"));
    m_onlySelected->setChecked(Settings::instance().onlySelectedFiles);
    mbar->addWidget(m_onlySelected);
    mbar->addSpacing(6);

    // Search in the diff: the field finds as you type; the arrows (Ctrl-R / Ctrl-S) go to the
    // previous / next hit.
    m_searchEdit = new QLineEdit;
    m_searchEdit->setObjectName(QStringLiteral("searchEdit"));
    m_searchEdit->setClearButtonEnabled(true);
    m_searchEdit->setPlaceholderText(tr("Search diff"));
    m_searchEdit->setMinimumWidth(QFontMetrics(font()).horizontalAdvance(QLatin1Char('x')) * 20);
    m_searchEdit->addAction(glyphIcon(Glyph::Search), QLineEdit::LeadingPosition);
    // Trailing actions are placed right to left.
    QAction *searchNext = m_searchEdit->addAction(glyphIcon(Glyph::ArrowDown), QLineEdit::TrailingPosition);
    searchNext->setToolTip(tr("Next match (Ctrl-S)"));
    QAction *searchPrev = m_searchEdit->addAction(glyphIcon(Glyph::ArrowUp), QLineEdit::TrailingPosition);
    searchPrev->setToolTip(tr("Previous match (Ctrl-R)"));
    mbar->addWidget(m_searchEdit, 1);

    // Less frequent options behind an overflow button.
    m_submoduleMode = new Choice({tr("Summary (the recorded commits)"), tr("Commits in between"), tr("Full diff")},
                                 qBound(0, Settings::instance().submoduleDiff, 2), m_diffPane);
    m_submoduleMode->setObjectName(QStringLiteral("submoduleMode"));
    auto *more = new QToolButton;
    more->setObjectName(QStringLiteral("diffMore"));
    more->setIcon(glyphIcon(Glyph::More));
    more->setAutoRaise(true);
    more->setPopupMode(QToolButton::InstantPopup);
    // The glyph says it opens a menu; the style's arrow would sit cramped in its corner.
    more->setStyleSheet(QStringLiteral("QToolButton::menu-indicator { image: none; width: 0; }"));
    more->setToolTip(tr("More diff options"));
    auto *moreMenu = new QMenu(more);
    QAction *wrap = moreMenu->addAction(tr("Wrap long lines"));
    wrap->setCheckable(true);
    wrap->setChecked(Settings::instance().wrapDiff);
    connect(wrap, &QAction::toggled, this, [this](bool on) {
        Settings::instance().wrapDiff = on;
        m_diff->applyFonts();
    });
    connect(moreMenu, &QMenu::aboutToShow, wrap, [wrap] { wrap->setChecked(Settings::instance().wrapDiff); });
    QAction *wsErrors = moreMenu->addAction(tr("Mark white space errors"));
    wsErrors->setObjectName(QStringLiteral("whitespaceErrors"));
    wsErrors->setToolTip(tr("Trailing white space, a space before a tab in the indent and carriage returns on "
                            "added lines, as git diff --check finds them"));
    wsErrors->setCheckable(true);
    wsErrors->setChecked(Settings::instance().whitespaceErrors);
    connect(wsErrors, &QAction::toggled, this, [this](bool on) {
        Settings::instance().whitespaceErrors = on;
        m_diff->setWhitespaceErrors(on);
    });
    connect(moreMenu, &QMenu::aboutToShow, wsErrors,
            [wsErrors] { wsErrors->setChecked(Settings::instance().whitespaceErrors); });
    QAction *folds = moreMenu->addAction(tr("Fold symbol renames"));
    folds->setObjectName(QStringLiteral("foldRenames"));
    folds->setToolTip(tr("Show each changed line where only a rename (the same word swapped on %1 lines or more) "
                         "changed as one row, so that the other changes stand out")
                          .arg(DiffView::kMinRenameLines));
    folds->setCheckable(true);
    folds->setChecked(Settings::instance().foldRenames);
    connect(folds, &QAction::toggled, this, [this](bool on) { m_diff->setFoldRenames(on); });
    connect(moreMenu, &QMenu::aboutToShow, folds, [folds] {
        const QSignalBlocker quiet(folds);   // the banner's button may have changed it
        folds->setChecked(Settings::instance().foldRenames);
    });
    // How lines are matched up (LineCompare): white space, then the algorithm.
    moreMenu->addSection(tr("White space"));
    auto option = [&](const QString &text, const QString &tip, bool on, const char *name) {
        QAction *a = moreMenu->addAction(text);
        a->setObjectName(QLatin1String(name));
        a->setToolTip(tip);
        a->setCheckable(true);
        a->setChecked(on);
        return a;
    };
    const Settings &st = Settings::instance();
    m_ignoreSpaceAction = option(tr("Ignore changes in amount of white space"), m_ignoreSpace->toolTip(),
                                 st.ignoreSpace, "ignoreSpaceAction");
    connect(m_ignoreSpaceAction, &QAction::toggled, m_ignoreSpace, &QToolButton::setChecked);
    connect(m_ignoreSpace, &QToolButton::toggled, m_ignoreSpaceAction, &QAction::setChecked);
    m_ignoreAllSpace = option(tr("Ignore all white space"), tr("Ignore white space when comparing lines (git diff -w)"),
                              st.ignoreAllSpace, "ignoreAllSpace");
    m_ignoreSpaceAtEol = option(tr("Ignore white space at line ends"),
                                tr("Ignore changes in white space at the end of lines (git diff --ignore-space-at-eol)"),
                                st.ignoreSpaceAtEol, "ignoreSpaceAtEol");
    m_ignoreBlankLines = option(tr("Ignore blank lines"),
                                tr("Ignore changes whose lines are all blank (git diff --ignore-blank-lines)"),
                                st.ignoreBlankLines, "ignoreBlankLines");
    moreMenu->addSection(tr("Diff algorithm"));
    m_diffAlgorithm = new Choice({tr("Myers"), tr("Minimal"), tr("Patience")}, st.diffAlgorithm, m_diffPane);
    m_diffAlgorithm->setObjectName(QStringLiteral("diffAlgorithm"));
    const QStringList algorithmTips = {tr("git's default"), tr("Spend extra time to make the smallest possible diff"),
                                       tr("Match up unique lines first: often clearer when code was reordered")};
    for (QAction *a : m_diffAlgorithm->actions()) a->setToolTip(algorithmTips.value(a->data().toInt()));
    moreMenu->addActions(m_diffAlgorithm->actions());
    m_indentHeuristic = option(tr("Indent heuristic"),
                               tr("Shift the boundaries of changes to where the indentation suggests they are, as "
                                  "git diff does by default"),
                               st.indentHeuristic, "indentHeuristic");
    moreMenu->setToolTipsVisible(true);
    moreMenu->addSection(tr("Submodule changes"));
    moreMenu->addActions(m_submoduleMode->actions());
    more->setMenu(moreMenu);
    mbar->addWidget(more);
    ll->addLayout(mbar);
    m_diff = new DiffView;
    m_diff->setObjectName(QStringLiteral("diffView"));
    m_diff->setSideBySide(Settings::instance().sideBySide);
    wordBtn->setEnabled(!Settings::instance().sideBySide);
    connect(m_split, &QToolButton::toggled, this, [this, wordBtn](bool on) {
        Settings::instance().sideBySide = on;
        m_diff->setSideBySide(on);
        wordBtn->setEnabled(!on);   // side by side always shows changed words
        startDiff();
    });
    ll->addWidget(m_diff, 1);

    // --- files pane
    m_filesPane = new QWidget;
    auto *rl = new QVBoxLayout(m_filesPane);
    rl->setContentsMargins(0, 0, 0, 0);
    auto *rbar = new QHBoxLayout;
    rbar->setContentsMargins(2, 2, 2, 0);
    rbar->setSpacing(0);
    // The files changed by the commit, or all files of its tree (segmented buttons).
    auto *fileModes = new Segmented;
    m_flatMode = fileModes->addButton(tr("Flat"), tr("The files the commit changes"), "flatMode");
    m_groupedMode = fileModes->addButton(tr("Grouped"), tr("The files the commit changes, by folder"), "groupedMode");
    m_treeMode = fileModes->addButton(tr("Tree"), tr("The files the commit changes, in folders"), "treeMode");
    m_fullTreeMode = fileModes->addButton(tr("Full tree"), tr("All files of the commit"), "fullTreeMode");
    rbar->addWidget(fileModes);
    const int savedMode = Settings::instance().fileListMode;
    (savedMode == 1 ? m_groupedMode : savedMode == 2 ? m_treeMode : m_flatMode)->setChecked(true);
    m_fileModel->setMode(fileListMode());
    rbar->addStretch(1);
    // Local changes rows: stage / unstage every file listed.
    auto barButton = [&](const QString &text, const QString &tip, const char *name) {
        auto *b = new QToolButton;
        b->setText(text);
        b->setToolTip(tip);
        b->setObjectName(QLatin1String(name));
        b->setAutoRaise(true);
        b->hide();
        rbar->addWidget(b);
        return b;
    };
    m_stageAllBtn = barButton(tr("Stage all"), tr("Add the changes of all files listed to the index"), "stageAll");
    m_unstageAllBtn = barButton(tr("Unstage all"), tr("Take all files listed out of the index"), "unstageAll");
    rl->addLayout(rbar);
    m_files = new QTreeView;
    m_files->setHeaderHidden(true);
    m_files->setUniformRowHeights(true);
    m_files->setIndentation(qMax(12, m_files->fontMetrics().height()));
    m_files->setExpandsOnDoubleClick(true);
    m_files->setObjectName(QStringLiteral("fileList"));
    m_files->setModel(m_fileModel);
    m_fileDelegate = new FileListDelegate(m_files);
    m_files->setItemDelegate(m_fileDelegate);
    m_files->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_files->setMouseTracking(true);
    m_files->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_files->setContextMenuPolicy(Qt::CustomContextMenu);
    rl->addWidget(m_files, 1);
    m_filesBusy = new BusyOverlay(m_files);   // while staging operations run
    m_filesBusy->setObjectName(QStringLiteral("filesBusy"));
    m_diffBusy = new BusyOverlay(m_diff);
    m_diffBusy->setObjectName(QStringLiteral("diffBusy"));

    // --- commit pane
    m_commitPane = new CommitPane(&m_repo);
    m_commitPane->setEnabled(!m_repo.isBare());

    // --- wiring
    // Qt emits these in either order (a click moves the current row first, setCurrentIndex() with a
    // selection command selects first): act once both agree.
    connect(m_list->selectionModel(), &QItemSelectionModel::currentRowChanged, this, &RepoTab::onListSelectionChanged);
    connect(m_list->selectionModel(), &QItemSelectionModel::selectionChanged, this, &RepoTab::onListSelectionChanged);
    connect(m_list, &CommitListView::rowContextMenu, this, &RepoTab::rowMenu);
    connect(m_list, &CommitListView::refContextMenu, this, &RepoTab::refMenu);
    connect(m_backBtn, &QToolButton::clicked, this, [this] { goHistory(-1); });
    connect(m_fwdBtn, &QToolButton::clicked, this, [this] { goHistory(1); });
    connect(m_branchPicker, &BranchPicker::chosen, this, &RepoTab::chooseBranch);

    m_findTimer = new QTimer(this);
    m_findTimer->setSingleShot(true);
    m_findTimer->setInterval(300);
    connect(m_findTimer, &QTimer::timeout, this, &RepoTab::runFind);
    connect(m_findEdit, &QLineEdit::textChanged, this, &RepoTab::findChanged);
    connect(m_findWhat, &Choice::currentIndexChanged, this, &RepoTab::findChanged);
    connect(m_findCase, &QAction::toggled, this, &RepoTab::findChanged);
    connect(m_findRegex, &QAction::toggled, this, &RepoTab::findChanged);
    connect(m_findEdit, &QLineEdit::returnPressed, this, [this] { findNext(1); });
    connect(m_findDown, &QAction::triggered, this, [this] { findNext(1); });
    connect(m_findUp, &QAction::triggered, this, [this] { findNext(-1); });

    connect(searchNext, &QAction::triggered, this, [this] { m_diff->searchNext(false); });
    connect(searchPrev, &QAction::triggered, this, [this] { m_diff->searchNext(true); });
    connect(m_searchEdit, &QLineEdit::textChanged, m_diff, &DiffView::setSearchText);
    connect(m_searchEdit, &QLineEdit::returnPressed, this, [this] { m_diff->searchNext(false); });

    auto redisplay = [this] {
        Settings &st = Settings::instance();
        st.diffContext = m_contextSpin->value();
        st.ignoreSpace = m_ignoreSpace->isChecked();
        st.ignoreAllSpace = m_ignoreAllSpace->isChecked();
        st.ignoreSpaceAtEol = m_ignoreSpaceAtEol->isChecked();
        st.ignoreBlankLines = m_ignoreBlankLines->isChecked();
        st.diffAlgorithm = m_diffAlgorithm->currentIndex();
        st.indentHeuristic = m_indentHeuristic->isChecked();
        st.wordDiff = m_wordDiff->currentIndex();
        st.submoduleDiff = m_submoduleMode->currentIndex();
        startDiff();
    };
    connect(m_contextSpin, &QSpinBox::valueChanged, this, redisplay);
    connect(m_ignoreSpace, &QToolButton::toggled, this, redisplay);
    for (QAction *a : {m_ignoreAllSpace, m_ignoreSpaceAtEol, m_ignoreBlankLines, m_indentHeuristic})
        connect(a, &QAction::toggled, this, redisplay);
    connect(m_diffAlgorithm, &Choice::currentIndexChanged, this, redisplay);
    connect(m_wordDiff, &Choice::currentIndexChanged, this, redisplay);
    connect(m_submoduleMode, &Choice::currentIndexChanged, this, redisplay);
    for (QToolButton *b : {m_modeDiff, m_modeOld, m_modeNew})
        connect(b, &QToolButton::toggled, this, [this, redisplay](bool on) {
            if (on) redisplay();
        });
    for (QToolButton *b : {m_flatMode, m_groupedMode, m_treeMode, m_fullTreeMode})
        connect(b, &QToolButton::toggled, this, [this](bool on) {
            if (on) onFileListModeChanged();
        });

    connect(m_files, &QTreeView::clicked, this, &RepoTab::onFileClicked);
    // Moved with the keys (a click is handled once the button is released, above).
    connect(m_files->selectionModel(), &QItemSelectionModel::currentChanged, this, [this](const QModelIndex &cur) {
        if (m_fillingFiles || !cur.isValid() || QGuiApplication::mouseButtons() != Qt::NoButton) return;
        onFileClicked(cur);
    });
    connect(m_files, &QTreeView::expanded, this, [this](const QModelIndex &i) { onFileNodeExpanded(i, true); });
    connect(m_files, &QTreeView::collapsed, this, [this](const QModelIndex &i) { onFileNodeExpanded(i, false); });
    connect(m_files->selectionModel(), &QItemSelectionModel::selectionChanged, this, &RepoTab::onFileSelectionChanged);
    // Collapsed nodes show the selected rows inside them (FileListDelegate): repaint them all.
    connect(m_files->selectionModel(), &QItemSelectionModel::selectionChanged, m_files->viewport(),
            qOverload<>(&QWidget::update));
    connect(m_onlySelected, &QCheckBox::toggled, this, [this](bool on) {
        Settings::instance().onlySelectedFiles = on;
        m_onlyFiles.clear();
        if (on) m_onlyFiles = selectedFiles(QString());
        m_onlyKey = diffKey();
        redisplayDiff();   // the commit message is left out while on
        if (on && !m_onlyFiles.isEmpty()) m_diff->scrollToFile(m_onlyFiles.first());
    });
    connect(m_files, &QTreeView::customContextMenuRequested, this, &RepoTab::fileMenu);
    connect(m_diff, &DiffView::commitLinkActivated, this, &RepoTab::followCommitLink);
    connect(m_diff, &DiffView::submoduleOpenRequested, this, &RepoTab::openSubmodule);
    connect(m_diff, &DiffView::fileAtTopChanged, this, &RepoTab::followDiffTop);
    // The unchanged lines between hunks come from the files' versions, read when first wanted.
    m_diff->setVersionsReader([this](const DiffResult &d, const FileDiff &f, QStringList *oldLines, QStringList *newLines) {
        return m_repo.isValid() && DiffEngine::fileVersions(m_repo, d, f, oldLines, newLines);
    });
    connect(m_diff, &DiffView::diffContextMenu, this, &RepoTab::diffMenu);
    connect(m_diff, &DiffView::fileActionRequested, this,
            [this](const QString &path, int action) { fileAction({path}, action); });
    connect(m_diff, &DiffView::hunkActionRequested, this, &RepoTab::hunkAction);
    connect(m_fileDelegate, &FileListDelegate::rowActionClicked, this, [this](const QModelIndex &idx) {
        const int action = localActionSet() == DiffView::IndexActions ? DiffView::UnstageAction : DiffView::StageAction;
        if (idx.data(FileListModel::IsFolderRole).toBool()) {
            // A folder row: the selection if the row is part of it, otherwise the folder's files.
            fileAction(m_files->selectionModel()->isSelected(idx)
                           ? selectedFiles(QString())
                           : folderFiles(idx.data(FileListModel::FolderPathRole).toString()),
                       action);
            return;
        }
        const QString path = idx.data(FileListModel::PathRole).toString();
        if (m_diff->fileActions(path) & action) fileAction(selectedFiles(path), action);
    });
    connect(m_stageAllBtn, &QToolButton::clicked, this, [this] { fileAction(allLocalFiles(), DiffView::StageAction); });
    connect(m_unstageAllBtn, &QToolButton::clicked, this, [this] { fileAction(allLocalFiles(), DiffView::UnstageAction); });
    connect(m_commitPane, &CommitPane::committed, this, &RepoTab::onCommitted);
    connect(m_commitPane, &CommitPane::statusMessage, this, &RepoTab::statusMessage);
    connect(m_diff, &DiffView::statusMessage, this, &RepoTab::statusMessage);
}

void RepoTab::buildShortcuts() {
    // Window-wide keys. The actions belong to the three pane contents so that they also work while
    // focus is in a floating pane (a separate top-level window); a WindowShortcut fires when one of
    // its widgets is visible in the active window, so only the tab on display reacts.
    auto key = [this](const QKeySequence &seq, auto fn) {
        auto *a = new QAction(this);
        a->setShortcut(seq);
        a->setShortcutContext(Qt::WindowShortcut);
        connect(a, &QAction::triggered, this, fn);
        for (QWidget *w : {static_cast<QWidget *>(this), m_diffPane.data(), m_filesPane.data(),
                           static_cast<QWidget *>(m_commitPane.data())})
            w->addAction(a);
    };
    auto keyNav = [this](const QKeySequence &seq, auto fn) {
        for (QWidget *w : {static_cast<QWidget *>(m_list), static_cast<QWidget *>(m_diff), static_cast<QWidget *>(m_files)}) {
            auto *s = new QShortcut(seq, w);
            s->setContext(Qt::WidgetWithChildrenShortcut);
            connect(s, &QShortcut::activated, this, fn);
        }
    };
    auto diffScroll = [this](int lines) {
        QScrollBar *sb = m_diff->verticalScrollBar();
        sb->setValue(sb->value() + lines);
    };
    auto diffPage = [this](int dir) {
        QScrollBar *sb = m_diff->verticalScrollBar();
        sb->setValue(sb->value() + dir * sb->pageStep());
    };
    auto listScroll = [this](int units) {
        QScrollBar *sb = m_list->verticalScrollBar();
        sb->setValue(sb->value() + units);
    };
    auto nextFile = [this](int dir) {
        auto step = [this, dir](const QModelIndex &i) {
            return !i.isValid() ? m_fileModel->index(0, 0) : dir > 0 ? m_files->indexBelow(i) : m_files->indexAbove(i);
        };
        if (onlySelectedActive()) {   // the other files aren't shown: select the next one
            QModelIndex target = step(visibleFileIndex(m_files->currentIndex()));
            while (target.isValid() && target.data(FileListModel::PathRole).toString().isEmpty()) target = step(target);
            if (!target.isValid()) return;
            m_files->selectionModel()->setCurrentIndex(target, QItemSelectionModel::ClearAndSelect);
            m_files->scrollTo(target);
            return;
        }
        const QString cur = m_diff->fileAtTop();
        QModelIndex target = cur.isEmpty() ? m_fileModel->commentsIndex() : m_fileModel->indexOfPath(cur);
        // At the top of a diff without "Comments", the next file is the first one.
        if (!target.isValid() && !(cur.isEmpty() && dir > 0)) return;
        target = step(visibleFileIndex(target));
        while (target.isValid() && target.data(FileListModel::IsFolderRole).toBool()) target = step(target);   // folder nodes
        if (!target.isValid()) return;
        const QString path = target.data(FileListModel::PathRole).toString();
        if (path.isEmpty()) m_diff->scrollToTop();
        else m_diff->scrollToFile(path);
    };

    key(Qt::Key_P, [this] { moveSelection(-1); });
    key(Qt::Key_K, [this] { moveSelection(-1); });
    key(Qt::Key_N, [this] { moveSelection(1); });
    key(Qt::Key_J, [this] { moveSelection(1); });
    key(Qt::Key_Z, [this] { goHistory(-1); });
    key(Qt::Key_H, [this] { goHistory(-1); });
    key(Qt::Key_X, [this] { goHistory(1); });
    key(Qt::Key_L, [this] { goHistory(1); });
    key(Qt::ALT | Qt::Key_Left, [this] { goHistory(-1); });
    key(Qt::ALT | Qt::Key_Right, [this] { goHistory(1); });
    key(Qt::Key_B, [nextFile] { nextFile(-1); });
    key(Qt::Key_F, [nextFile] { nextFile(1); });
    key(Qt::Key_D, [diffScroll] { diffScroll(18); });
    key(Qt::Key_U, [diffScroll] { diffScroll(-18); });
    key(Qt::Key_G, [this] {
        m_findWhat->setCurrentIndex(kFindGoto);
        m_findEdit->clear();
        m_findEdit->setFocus();
    });
    key(Qt::Key_Slash, [this] { m_findEdit->setFocus(); });
    key(Qt::Key_Question, [this] { findNext(-1); });
    // Keys that text fields use themselves only act in the list, diff and file panes.
    keyNav(Qt::Key_Left, [this] { goHistory(-1); });
    keyNav(Qt::Key_Right, [this] { goHistory(1); });
    keyNav(Qt::Key_Space, [diffPage] { diffPage(1); });
    keyNav(Qt::Key_Delete, [diffPage] { diffPage(-1); });
    keyNav(Qt::Key_Backspace, [diffPage] { diffPage(-1); });
    keyNav(Qt::Key_Return, [this] { findNext(1); });
    keyNav(Qt::Key_Enter, [this] { findNext(1); });
    keyNav(Qt::SHIFT | Qt::Key_Up, [this] { findNext(-1); });
    keyNav(Qt::SHIFT | Qt::Key_Down, [this] { findNext(1); });
    keyNav(Qt::Key_Home, [this] { selectRow(0); });
    keyNav(Qt::Key_End, [this] { selectRow(m_model->rowCount() - 1); });
    key(Qt::CTRL | Qt::Key_F, [this] { findNext(1); });
    key(Qt::CTRL | Qt::Key_G, [this] { findNext(1); });
    key(Qt::CTRL | Qt::Key_S, [this] { m_diff->searchNext(false); });
    key(Qt::CTRL | Qt::Key_R, [this] { m_diff->searchNext(true); });
    key(Qt::CTRL | Qt::Key_Home, [this] { m_list->scrollToTop(); });
    key(Qt::CTRL | Qt::Key_End, [this] { m_list->scrollToBottom(); });
    key(Qt::CTRL | Qt::Key_Up, [listScroll, this] { listScroll(-m_list->sizeHintForRow(0)); });
    key(Qt::CTRL | Qt::Key_Down, [listScroll, this] { listScroll(m_list->sizeHintForRow(0)); });
    key(Qt::CTRL | Qt::Key_PageUp, [listScroll, this] { listScroll(-m_list->verticalScrollBar()->pageStep()); });
    key(Qt::CTRL | Qt::Key_PageDown, [listScroll, this] { listScroll(m_list->verticalScrollBar()->pageStep()); });
    for (int i = 1; i <= 9; ++i) key(QKeySequence(Qt::CTRL | Qt::Key(Qt::Key_0 + i)), [this, i] { goToParent(i); });
}

// ---------------------------------------------------------------------------
// Loading

LogOptions RepoTab::currentOptions(QString *error, QString *viewRevisions) {
    LogOptions o = RevArgs::parse(m_views.value(m_currentView).args, &m_repo, error);
    if (!m_prefix.isEmpty() && m_currentView <= 1) {
        for (QString &p : o.paths) p = QDir::cleanPath(m_prefix + QLatin1Char('/') + p);
    }
    if (viewRevisions) {
        LogOptions revs;
        revs.revisions = o.revisions;
        revs.all = o.all;
        revs.branchGlobs = o.branchGlobs;
        revs.tagGlobs = o.tagGlobs;
        revs.remoteGlobs = o.remoteGlobs;
        revs.refGlobs = o.refGlobs;
        *viewRevisions = RevArgs::toArgs(revs).join(QLatin1Char(' '));
    }
    // The branch picker's choice replaces the view's revisions; its other limits (paths, authors,
    // dates...) stay.
    if (!m_branch.isEmpty()) {
        o.revisions.clear();
        o.all = false;
        o.branchGlobs.clear();
        o.tagGlobs.clear();
        o.remoteGlobs.clear();
        o.refGlobs.clear();
        if (m_branch == BranchPicker::allSpec()) o.all = true;
        else if (m_branch == BranchPicker::branchesSpec()) o.branchGlobs << QStringLiteral("*");
        else if (m_branch == BranchPicker::stashesSpec()) o.stashes = true;
        else o.revisions << m_branch;
    }
    for (const ExtraTip &t : std::as_const(m_extraTips)) o.extraTips << t.id;
    o.showLocalChanges = Settings::instance().showLocalChanges && choiceShowsLocalChanges();
    o.showUntracked = Settings::instance().showUntracked;
    return o;
}

void RepoTab::startLoad(bool keepSelection) {
    m_activated = true;
    m_refs = m_repo.loadRefs();
    dropMissingBranch();
    m_stashes = showingStashes() ? Stashes::list(m_repo) : QList<StashEntry>();
    QString err, viewRevs;
    m_opts = currentOptions(&err, &viewRevs);
    if (!err.isEmpty()) emit statusMessage(err, 10000);
    m_branchPicker->setRefs(m_refs);
    m_branchPicker->setViewRevisions(viewRevs);
    m_branchPicker->setChoice(m_branch);
    m_model->clear();
    m_model->setRefs(modelRefs(), Settings::instance().hideRemotes);
    if (m_reflogWindow) m_reflogWindow->refresh(m_refs);
    if (m_rangeDiffWindow) m_rangeDiffWindow->setRefs(m_refs);
    if (m_reviewWindow) m_reviewWindow->setRefs(m_refs);
    m_pendingSelect.reset();
    if (keepSelection && m_hasSelection) m_pendingSelect = m_selected;
    m_reloadKeep.reset();
    // Otherwise the tip of the branch or tag chosen, else HEAD; the newest stash.
    Oid tip = showingStashes() ? m_refs.stash : m_refs.head;
    for (const RefInfo &r : std::as_const(m_refs.refs))
        if (r.fullName == m_branch) tip = r.commit;
    if (keepSelection && m_hasSelection) m_reloadKeep = ReloadKeep{diffKey(), diffPlace(), saveFileSelection()};
    else if (!tip.isNull()) m_pendingSelect = tip;
    if (m_revealId) m_pendingSelect = m_revealId;
    m_selectFirstWhenDone = true;
    m_selected = Oid();
    m_hasSelection = false;
    {
        QScopedValueRollback rendering(m_renderingDiff, true);
        m_diff->clearAll();
    }
    m_fillingFiles = true;
    m_fileModel->setEntries({}, false);
    m_fillingFiles = false;
    m_progress->show();
    m_loadTimer.start();
    m_loading = true;
    m_loader->start(m_repoPath, m_opts);
    updateCommitPane();
    refreshLocalChanges();
}

void RepoTab::onCommitsLoaded(const CommitPtrList &batch) {
    m_model->appendCommits(batch);
    if (!m_findSpec.isEmpty() && m_findSpec.type == FindSpec::Containing) {
        QList<Oid> hits;
        for (const auto &c : batch)
            if (Search::matchesFields(*c, m_findSpec)) hits << c->id;
        m_model->addHighlighted(hits);
    }
    if (m_pendingSelect) {
        int r = m_model->rowOf(*m_pendingSelect);
        if (r >= 0) {
            m_pendingSelect.reset();
            m_revealId.reset();
            m_selectFirstWhenDone = false;
            selectRow(r);
            m_list->scrollTo(m_model->index(r, 0), QAbstractItemView::PositionAtCenter);
        }
    }
}

void RepoTab::onLoadFinished(const QString &error) {
    m_loading = false;
    m_progress->hide();
    m_model->finishLoading();
#ifdef __GLIBC__
    malloc_trim(0);   // give the loader thread's freed libgit2 memory back to the system
#endif
    if (qEnvironmentVariableIsSet("GITQ_TIMING"))
        qInfo("loaded %d commits in %lld ms", m_model->rowCount(), qint64(m_loadTimer.elapsed()));
    if (!error.isEmpty()) {
        if (m_model->rowCount() == 0) QMessageBox::warning(this, tr("Error reading commits"), error);
        else emit statusMessage(error, 10000);
    }
    if (m_revealId) {
        emit statusMessage(tr("Commit %1 is not in the current view").arg(m_revealId->shortHex(10)), 10000);
        m_revealId.reset();
        m_pendingLine.reset();
    }
    if (m_selectFirstWhenDone && selectedRow() < 0 && m_model->rowCount() > 0) selectRow(0);
    m_selectFirstWhenDone = false;
    m_pendingSelect.reset();
    if (!m_findSpec.isEmpty() && m_findSpec.type != FindSpec::Containing) runFind();
    settleLocalOp();   // the rows shown again without their diff (another row is selected, say)
}

void RepoTab::rereadRefs() {
    const Oid stash = m_refs.stash;
    const int stashCount = m_refs.stashCount;
    m_refs = m_repo.loadRefs();
    if (dropMissingBranch()) return startLoad(false);   // the branch shown was removed
    // The stashes shown changed (git stash, pop, drop): listed again.
    if (showingStashes() && (m_refs.stash != stash || m_refs.stashCount != stashCount)) return startLoad(true);
    m_branchPicker->setRefs(m_refs);
    m_model->setRefs(modelRefs(), Settings::instance().hideRemotes);
    m_list->viewport()->update();
    if (m_reflogWindow) m_reflogWindow->refresh(m_refs);
    if (m_rangeDiffWindow) m_rangeDiffWindow->setRefs(m_refs);
    if (m_reviewWindow) m_reviewWindow->setRefs(m_refs);
}

RefSet RepoTab::modelRefs() const {
    RefSet set = m_refs;
    if (showingStashes()) {
        // Each stash's row is labelled with its name; the branches aren't among the rows.
        for (const StashEntry &e : m_stashes) {
            RefInfo r;
            r.kind = RefInfo::Stash;
            r.name = r.fullName = e.selector();
            r.target = r.commit = e.id;
            set.refs.append(r);
            set.byCommit.insert(e.id, int(set.refs.size() - 1));
        }
        return set;
    }
    for (const ExtraTip &t : m_extraTips) {
        // A label of its own (no full name: not a ref).
        RefInfo r;
        r.kind = RefInfo::Other;
        r.name = t.label;
        r.target = r.commit = t.id;
        set.refs.append(r);
        set.byCommit.insert(t.id, int(set.refs.size() - 1));
    }
    return set;
}

bool RepoTab::dropMissingBranch() {
    if (showingStashes()) {
        if (m_refs.stashCount > 0) return false;
        // No stashes any more: the commits the list showed before them, if they are still there.
        m_branch = m_branchBeforeStashes;
        m_branchBeforeStashes.clear();
        if (m_branch.startsWith(QLatin1String("refs/")) &&
            std::none_of(m_refs.refs.cbegin(), m_refs.refs.cend(), [this](const RefInfo &r) { return r.fullName == m_branch; }))
            m_branch.clear();
        emit statusMessage(tr("There are no stashes any more: the list shows the commits again"), 10000);
        emit branchChanged();
        return true;
    }
    if (!m_branch.startsWith(QLatin1String("refs/"))) return false;
    for (const RefInfo &r : std::as_const(m_refs.refs))
        if (r.fullName == m_branch) return false;
    QString name = m_branch;
    for (const char *prefix : {"refs/heads/", "refs/remotes/", "refs/tags/"})
        if (name.startsWith(QLatin1String(prefix))) name = name.mid(int(qstrlen(prefix)));
    m_branch.clear();
    emit statusMessage(tr("%1 no longer exists: the list shows the view's commits again").arg(name), 10000);
    emit branchChanged();
    return true;
}

bool RepoTab::choiceShowsLocalChanges() const {
    if (showingStashes()) return false;   // stashes, not commits
    // The view's revisions, HEAD, all branches or all refs: wherever HEAD is among the commits
    // (LogLoader decides).
    if (!m_branch.startsWith(QLatin1String("refs/"))) return true;
    return !m_refs.headBranch.isEmpty() && m_branch == QLatin1String("refs/heads/") + m_refs.headBranch;
}

void RepoTab::chooseBranch(const QString &spec) {
    m_branchPicker->setChoice(spec);
    if (spec == m_branch) return;
    if (spec == BranchPicker::stashesSpec()) m_branchBeforeStashes = m_branch;
    m_branch = spec;
    m_extraTips.clear();
    emit branchChanged();
    // Not keeping the selection: it may not be among the new commits, and the tip shows at once.
    startLoad(false);
}

void RepoTab::setBranch(const QString &spec) {
    if (spec == m_branch) return;
    if (spec == BranchPicker::stashesSpec()) m_branchBeforeStashes = m_branch;
    m_branch = spec;
    m_extraTips.clear();
    m_branchPicker->setChoice(spec);
    emit branchChanged();
    if (m_activated) startLoad(false);
}

void RepoTab::refreshAfterChange() { startLoad(true); }

void RepoTab::startGitGui() {
    QProcess::startDetached(QStringLiteral("git"), {QStringLiteral("gui")},
                            m_repo.workdir().isEmpty() ? m_repoPath : m_repo.workdir());
}

// ---------------------------------------------------------------------------
// Selection & display

int RepoTab::selectedRow() const {
    QModelIndex i = m_list->currentIndex();
    return i.isValid() ? i.row() : -1;
}

void RepoTab::selectRow(int row) {
    if (row < 0 || row >= m_model->rowCount()) return;
    QModelIndex idx = m_model->index(row, 0);
    m_list->selectionModel()->setCurrentIndex(idx, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    m_list->scrollTo(idx);
}

bool RepoTab::selectCommit(const Oid &id, bool addToHistory) {
    int r = m_model->rowOf(id);
    if (r < 0) return false;
    bool prev = m_navigating;
    m_navigating = !addToHistory;
    selectRow(r);
    m_navigating = prev;
    return true;
}

void RepoTab::revealCommit(const Oid &id, const QString &file, int line) {
    m_pendingLine.reset();
    if (line > 0) m_pendingLine = PendingLine{id, file, line};
    if (m_activated && m_model->rowOf(id) >= 0) {
        m_pendingSelect.reset();
        m_revealId.reset();
        if (m_hasSelection && m_selected == id && !m_rangeDiff) {
            // Already shown: scroll now if its diff is complete.
            if (m_pendingLine && m_diffWatcher.isFinished() && m_diff->scrollToLine(file, line, true)) {
                m_pendingLine.reset();
                selectFileRow(file);
            }
            return;
        }
        selectCommit(id);
        m_list->scrollTo(m_model->index(m_model->rowOf(id), 0), QAbstractItemView::PositionAtCenter);
        return;
    }
    if (!m_activated || m_loader->isRunning()) {
        m_revealId = id;
        if (m_activated) m_pendingSelect = id;
        return;
    }
    m_pendingLine.reset();
    emit statusMessage(tr("Commit %1 is not in the current view").arg(id.shortHex(10)), 10000);
}

void RepoTab::moveSelection(int delta) {
    int r = selectedRow();
    selectRow(qBound(0, (r < 0 ? 0 : r + delta), m_model->rowCount() - 1));
}

void RepoTab::onCurrentRowChanged(int row) {
    const CommitInfo *c = m_model->commitAt(row);
    if (!c) return;
    if (m_hasSelection && c->id == m_selected && !m_rangeDiff) return;
    showCommit(c->id);
}

void RepoTab::onListSelectionChanged() {
    const QModelIndex cur = m_list->currentIndex();
    if (!cur.isValid()) return;
    int top = -1, bottom = -1;
    for (const QModelIndex &i : m_list->selectionModel()->selectedRows()) {
        top = top < 0 ? i.row() : qMin(top, i.row());
        bottom = qMax(bottom, i.row());
    }
    if (top < 0 || cur.row() < top || cur.row() > bottom) return;   // the other signal follows
    if (top == bottom) onCurrentRowChanged(top);
    else showCommitRange(top, bottom);
}

void RepoTab::showCommitRange(int top, int bottom) {
    const CommitInfo *newest = m_model->commitAt(top);
    const CommitInfo *oldest = m_model->commitAt(bottom);
    if (!newest || !oldest) return;
    if (const StashEntry *older = stashOf(oldest->id), *newer = stashOf(newest->id); older && newer) {
        // Two stashes: what changed from the older one's work tree to the newer one's.
        if (m_rangeDiff && m_rangeValid && m_diffFrom == older->id && m_diffTo == newer->id) return;
        showRangeDiff(older->id, newer->id,
                      tr("Diff from %1  %2\n       to %3  %4\nThe stashed work trees; untracked files are left out")
                          .arg(older->selector(), older->message, newer->selector(), newer->message));
        return;
    }
    // The real first parent, as the diff of a single commit uses (the list's may be rewritten);
    // the local changes rows have their parent in the list only. The empty tree for a root commit
    // (or the index row of an unborn branch, whose parent is null).
    const QList<Oid> parents = oldest->id.isPseudo() ? oldest->parents : m_repo.readCommit(oldest->id).parents;
    const Oid from = parents.isEmpty() || parents.first().isNull() ? Oid::emptyTreeId() : parents.first();
    const Oid to = newest->id;
    if (m_rangeDiff && m_rangeValid && m_diffFrom == from && m_diffTo == to) return;

    auto label = [&](const Oid &id) {
        return id.isPseudo() ? (id.isWorkdir() ? tr("local changes") : tr("index"))
                             : QStringLiteral("%1 (%2)").arg(id.shortHex(10), headlineOf(id));
    };
    QString header = tr("Combined diff of %1 commits\n  from %2\n    to %3")
                         .arg(bottom - top + 1)
                         .arg(label(oldest->id), label(to));
    // A range across branches also shows the changes between them.
    Oid tip = to;
    if (tip.isPseudo()) tip = m_refs.head;
    if (!oldest->id.isPseudo() && !tip.isNull() && !m_repo.isAncestor(oldest->id, tip))
        header += QLatin1Char('\n') + tr("Note: not a single line of history; the diff includes changes from other branches");
    showRangeDiff(from, to, header);
}

QString RepoTab::headlineOf(const Oid &id) {
    if (const CommitInfo *c = m_model->commitAt(m_model->rowOf(id))) return c->subject;
    return m_repo.readCommit(id).subject;
}

void RepoTab::showCommit(const Oid &id) {
    const CommitInfo *c = m_model->commitAt(m_model->rowOf(id));
    if (!c) return;
    if (m_hunkAnchor && m_hunkAnchor->commit != id) m_hunkAnchor.reset();
    m_selected = id;
    m_hasSelection = true;
    m_rangeDiff = false;

    // Copy the id to the X11 selection, like gitk's auto-selected SHA1 field.
    if (Settings::instance().autoSelect && !id.isPseudo() && QApplication::clipboard()->supportsSelection())
        QApplication::clipboard()->setText(id.hex().left(qBound(4, Settings::instance().autoSelLen, 40)),
                                           QClipboard::Selection);

    if (!m_navigating) {
        if (m_historyIndex < 0 || m_history.value(m_historyIndex) != id) {
            m_history = m_history.mid(0, m_historyIndex + 1);
            m_history.append(id);
            m_historyIndex = int(m_history.size()) - 1;
        }
    }
    m_backBtn->setEnabled(m_historyIndex > 0);
    m_fwdBtn->setEnabled(m_historyIndex + 1 < m_history.size());

    QList<DiffView::Link> parents = parentLinks(*c), children;
    for (const Oid &ch : m_model->childrenOf(id)) children.append({ch, headlineOf(ch)});
    m_diff->setShowMessage(!onlySelectedActive());
    {
        QScopedValueRollback rendering(m_renderingDiff, true);
        m_diff->showHeader(*c, m_model->refsFor(id), m_refs.headBranch, parents, children, Settings::instance().dateFormat);
    }
    m_diff->setFindSpec(m_findSpec);

    // Nearby refs in the background.
    if (m_nearbyCancel) m_nearbyCancel->store(true);
    if (Settings::instance().showNearTags && !id.isPseudo() && !stashOf(id)) {
        m_nearbyCancel = std::make_shared<std::atomic<bool>>(false);
        auto cancel = m_nearbyCancel;
        QString path = m_repoPath;
        RefSet refs = m_refs;
        m_nearbyWatcher.setFuture(QtConcurrent::run([path, id, refs, cancel] {
            try {
                Repository repo = Repository::open(path);
                return Nearby::compute(repo, id, refs, cancel.get());
            } catch (const GitError &) {
                return NearbyRefs();
            }
        }));
    }
    m_diffFrom = Oid();
    m_diffTo = id;
    startDiff();
}

void RepoTab::showRangeDiff(const Oid &from, const Oid &to, const QString &header) {
    m_rangeDiff = true;
    m_rangeValid = true;
    m_diffFrom = from;
    m_diffTo = to;
    auto label = [&](const Oid &id) {
        return id.isPseudo() ? (id.isWorkdir() ? tr("local changes") : tr("index"))
                             : QStringLiteral("%1 (%2)").arg(id.shortHex(10), headlineOf(id));
    };
    m_rangeHeader = !header.isEmpty() ? header : tr("Diff from %1\n       to %2").arg(label(from), label(to));
    {
        QScopedValueRollback rendering(m_renderingDiff, true);
        m_diff->showRangeHeader(m_rangeHeader);
    }
    startDiff();
}

DiffOptions RepoTab::diffOptions() const {
    DiffOptions o;
    o.context = m_contextSpin->value();
    o.compare.ignoreSpaceChange = m_ignoreSpace->isChecked();
    o.compare.ignoreAllSpace = m_ignoreAllSpace->isChecked();
    o.compare.ignoreSpaceAtEol = m_ignoreSpaceAtEol->isChecked();
    o.compare.ignoreBlankLines = m_ignoreBlankLines->isChecked();
    o.compare.algorithm = m_diffAlgorithm->currentIndex();
    o.compare.indentHeuristic = m_indentHeuristic->isChecked();
    if (Settings::instance().limitDiffs) o.paths = m_opts.paths;
    o.submodules = m_submoduleMode->currentIndex();
    o.expandSubmodules = QStringList(m_expandedSubmodules.cbegin(), m_expandedSubmodules.cend());
    o.expandSubmodules.sort();
    o.includeUntracked = Settings::instance().showUntracked;
    o.images = true;
    o.markdown = true;
    return o;
}

void RepoTab::startDiff() {
    if (m_rangeDiff ? !m_rangeValid : (!m_hasSelection || m_model->rowOf(m_selected) < 0)) return;
    if (diffKey() != m_filesKey) {
        // Another commit or range: every node of the file list as it is by default (folders
        // expanded, in Full tree collapsed; submodules' files not shown with "Commits in between").
        // The same one, refreshed or reloaded after staging, keeps them as they were.
        m_collapsedFolders.clear();
        m_collapsedSubmodules.clear();
        m_expandedSubmodules.clear();
        m_treeExpanded.clear();
    }
    const quint64 seq = ++m_diffSeq;
    const QString path = m_repoPath;
    const DiffOptions opts = diffOptions();
    const bool range = m_rangeDiff;
    const Oid from = m_diffFrom, to = m_rangeDiff ? m_diffTo : m_selected;
    const bool stash = !range && stashOf(to);
    const bool tree = m_fullTreeMode->isChecked();
    m_diffWatcher.setFuture(QtConcurrent::run([=] {
        DiffJob job;
        job.seq = seq;
        try {
            Repository repo = Repository::open(path);
            job.diff = range   ? DiffEngine::diffBetween(repo, from, to, opts)
                       : stash ? DiffEngine::diffStash(repo, to, opts)
                               : DiffEngine::diffCommit(repo, to, opts);
            if (tree) job.tree = DiffEngine::treeFiles(repo, to, opts.submodules != DiffOptions::SubmoduleSummary);
        } catch (const GitError &e) {
            job.diff.error = e.message();
        }
        return job;
    }));
}

void RepoTab::onDiffReady() {
    DiffJob job = m_diffWatcher.result();
    if (job.seq != m_diffSeq) return;
    m_diffDoneSeq = job.seq;
    const auto settle = qScopeGuard([this] { settleLocalOp(); });   // shown, or unchanged
    if (job.seq == m_quietDiffSeq && !m_fullTreeMode->isChecked()) {
        // A refresh of the local changes shown: nothing to do if they are the same.
        auto same = [](const DiffResult &a, const DiffResult &b) {
            if (a.files.size() != b.files.size() || a.error != b.error || a.sections != b.sections) return false;
            for (int i = 0; i < a.files.size(); ++i)
                if (a.files[i].id() != b.files[i].id() || a.files[i].status != b.files[i].status ||
                    a.files[i].lines != b.files[i].lines)
                    return false;
            return true;
        };
        if (same(job.diff, m_lastDiff)) return;
    }
    m_lastDiff = job.diff;
    // Re-render the header + diff (the header may already be present for this commit).
    if (!m_rangeDiff && !m_model->commitAt(m_model->rowOf(m_selected))) return;
    // Rendered again where it was: the file list keeps its selection. A file the diff is scrolled to
    // on purpose is selected below, as is the top of another commit's diff.
    const bool newDiff = m_filesKey != diffKey();
    m_filesKey = diffKey();
    std::optional<ReloadKeep> reload;   // the same diff after the commit list was reloaded
    if (m_reloadKeep && m_reloadKeep->key == diffKey()) reload = m_reloadKeep;
    m_reloadKeep.reset();
    QString shown;   // a file scrolled to
    {
        QScopedValueRollback rendering(m_renderingDiff, true);
        const DiffPlace place = diffPlace();
        showDiffHeader();
        m_diff->setMode(m_modeOld->isChecked() ? DiffView::ShowOld : m_modeNew->isChecked() ? DiffView::ShowNew : DiffView::ShowDiff);
        m_diff->setWordMode(DiffView::WordMode(m_wordDiff->currentIndex()));
        m_diff->setMarkMoved(Settings::instance().markMoved);
        // Hunk buttons only on the changes, not on the old or new version.
        m_diff->setActions(localActionSet(), m_modeDiff->isChecked());
        bool switched = false;
        m_diff->appendDiff(onlySelectedDiff(job.diff, &switched));
        m_diff->setFindSpec(m_findSpec);
        // A refresh of the local changes shown, or the same diff after a reload: stay where we were
        // (the header alone was too short).
        if (reload) restoreDiffPlace(reload->place);
        else if (job.seq == m_quietDiffSeq) restoreDiffPlace(place);
        if (switched) {   // the files shown went away: show the next one from its start
            m_hunkAnchor.reset();
            m_diff->scrollToFile(m_onlyFiles.first());
        }
        if (m_hunkAnchor && !m_rangeDiff && m_hunkAnchor->commit == m_selected) shown = applyHunkAnchor();
        if (m_pendingLine && !m_rangeDiff && m_pendingLine->commit == m_selected) {
            if (m_diff->scrollToLine(m_pendingLine->path, m_pendingLine->line, true)) shown = m_pendingLine->path;
            m_pendingLine.reset();
        }
        if (m_fullTreeMode->isChecked()) {
            QScopedValueRollback filling(m_fillingFiles, true);
            const FileSelection sel = saveFileSelection();
            QList<FileListModel::Entry> entries;
            for (const QString &p : job.tree) {
                FileListModel::Entry e;
                e.path = p;
                entries.append(e);
            }
            m_fileModel->setMode(FileListModel::Tree);
            m_fileModel->setEntries(entries, false);
            m_filledFullTree = true;
            restoreFileExpansion();
            restoreFileSelection(reload ? reload->files : sel);
        } else {
            fillFileList();
            if (reload) restoreFileSelection(reload->files);
            if (onlySelectedActive() && !m_onlyFiles.isEmpty()) {
                // The files shown changed (they went away, or another diff): select them. Otherwise
                // the selection stays as it was, a folder, say.
                QStringList want = m_onlyFiles, now = selectedFiles(QString());
                want.sort();
                now.sort();
                if (want != now) selectFilesInList(m_onlyFiles);
            }
        }
    }
    // Another diff is shown from its top; the files selected gone (staged, say): the one on top.
    if (!shown.isEmpty()) selectFileRow(shown);
    else if (newDiff || !m_files->selectionModel()->hasSelection()) selectFileRow(m_diff->fileAtTop());
    updateLocalUi();
}

void RepoTab::showDiffHeader() {
    const int keep = m_diff->verticalScrollBar()->value();
    if (m_rangeDiff) {
        m_diff->showRangeHeader(m_rangeHeader);
    } else if (const CommitInfo *c = m_model->commitAt(m_model->rowOf(m_selected))) {
        QList<DiffView::Link> parents = parentLinks(*c), children;
        for (const Oid &ch : m_model->childrenOf(m_selected)) children.append({ch, headlineOf(ch)});
        m_diff->setShowMessage(!onlySelectedActive());
        m_diff->showHeader(*c, m_model->refsFor(m_selected), m_refs.headBranch, parents, children,
                           Settings::instance().dateFormat);
        if (m_nearbyWatcher.isFinished() && m_nearbyWatcher.future().isValid()) {
            NearbyRefs n = m_nearbyWatcher.result();
            if (n.id == m_selected) m_diff->showNearby(n, Settings::instance().maxRefs);
        }
    }
    m_diff->verticalScrollBar()->setValue(keep);
}

void RepoTab::redisplayDiff() {
    if (m_rangeDiff ? !m_rangeValid : !m_hasSelection) return;
    const QString top = m_diff->fileAtTop();
    QScopedValueRollback rendering(m_renderingDiff, true);   // where it was: the file list stays as it is
    showDiffHeader();
    if (m_diffWatcher.isFinished()) m_diff->appendDiff(onlySelectedDiff(m_lastDiff));   // else: onDiffReady() does it
    if (!top.isEmpty()) m_diff->scrollToFile(top);
}

bool RepoTab::onlySelectedActive() const { return m_onlySelected->isChecked() && changesMode(); }

QString RepoTab::diffKey() const {
    return m_rangeDiff ? m_diffFrom.hex() + QLatin1Char('.') + m_diffTo.hex() : m_selected.hex();
}

DiffResult RepoTab::onlySelectedDiff(const DiffResult &diff, bool *switched) {
    if (!onlySelectedActive() || m_onlyFiles.isEmpty()) return diff;
    QStringList paths;
    for (const FileDiff &f : diff.files) paths << f.id();
    QStringList show;
    for (const QString &p : paths)
        if (m_onlyFiles.contains(p)) show << p;
    if (show.isEmpty() && m_onlyKey == diffKey()) {
        // The files shown went away: the next file of the diff they were in that is still there,
        // else the one before.
        int last = -1, first = int(m_onlyOrder.size());
        for (const QString &p : m_onlyFiles) {
            const int i = int(m_onlyOrder.indexOf(p));
            if (i < 0) continue;
            last = qMax(last, i);
            first = qMin(first, i);
        }
        for (int i = last + 1; show.isEmpty() && last >= 0 && i < m_onlyOrder.size(); ++i)
            if (paths.contains(m_onlyOrder[i])) show << m_onlyOrder[i];
        for (int i = first - 1; show.isEmpty() && i >= 0; --i)
            if (paths.contains(m_onlyOrder[i])) show << m_onlyOrder[i];
        if (switched) *switched = !show.isEmpty();
    }
    m_onlyFiles = show;
    m_onlyOrder = paths;
    m_onlyKey = diffKey();
    if (show.isEmpty()) return diff;   // none of them in this diff: all files
    DiffResult out = diff;
    out.files.clear();
    for (const FileDiff &f : diff.files)
        if (show.contains(f.id())) out.files.append(f);
    return out;
}

void RepoTab::onFileSelectionChanged() {
    if (m_fillingFiles || !onlySelectedActive()) return;
    m_onlyFiles = selectedFiles(QString());
    m_onlyKey = diffKey();
    QScopedValueRollback scrolling(m_scrollingFromList, true);
    m_diff->replaceDiff(onlySelectedDiff(m_lastDiff));
    if (!m_onlyFiles.isEmpty()) m_diff->scrollToFile(m_onlyFiles.first());
}

void RepoTab::selectFilesInList(const QStringList &paths) {
    QItemSelection sel;
    QModelIndex cur;
    for (const QString &p : paths) {
        const QModelIndex i = m_fileModel->indexOfPath(p);
        if (!i.isValid()) continue;
        sel.select(i, i);
        if (!cur.isValid()) cur = i;
    }
    if (!cur.isValid()) return;
    QSignalBlocker b(m_files->selectionModel());
    m_files->selectionModel()->setCurrentIndex(visibleFileIndex(cur), QItemSelectionModel::NoUpdate);
    m_files->selectionModel()->select(sel, QItemSelectionModel::ClearAndSelect);
    m_files->viewport()->update();
}

QString RepoTab::applyHunkAnchor() {
    const HunkAnchor a = *m_hunkAnchor;
    m_hunkAnchor.reset();
    const QStringList shown = m_diff->files();
    auto show = [&](const QString &path, int hunk) {
        if (hunk >= 0 && m_diff->scrollToHunk(path, hunk, a.lineOffset)) return true;
        if (!shown.contains(path)) return false;
        m_diff->scrollToFile(path);   // a file without hunks (untracked, binary)
        return true;
    };
    // The hunk that came after: the next one of the file, else the first of a file after it.
    if (a.hunk < m_diff->hunkCount(a.path) && show(a.path, a.hunk)) return a.path;
    for (const QString &p : a.filesAfter)
        if (show(p, m_diff->hunkCount(p) > 0 ? 0 : -1)) return p;
    // None after it: the one before.
    if (a.hunk > 0 && show(a.path, qMin(a.hunk, m_diff->hunkCount(a.path)) - 1)) return a.path;
    for (auto it = a.filesBefore.crbegin(); it != a.filesBefore.crend(); ++it)
        if (show(*it, m_diff->hunkCount(*it) - 1)) return *it;
    return {};
}

bool RepoTab::changesMode() const { return !m_fullTreeMode->isChecked(); }

FileListModel::Mode RepoTab::fileListMode() const {
    return m_treeMode->isChecked() || m_fullTreeMode->isChecked() ? FileListModel::Tree : m_groupedMode->isChecked() ? FileListModel::Grouped : FileListModel::Flat;
}

void RepoTab::onFileListModeChanged() {
    const bool wasFull = m_showingFullTree;
    m_showingFullTree = m_fullTreeMode->isChecked();
    if (changesMode()) Settings::instance().fileListMode = m_treeMode->isChecked() ? 2 : m_groupedMode->isChecked() ? 1 : 0;
    fillFileList();
    // "Selected files only" applies to the changes only.
    if (wasFull != m_showingFullTree && m_onlySelected->isChecked()) redisplayDiff();
}

void RepoTab::fillFileList() {
    if (m_fullTreeMode->isChecked()) {
        if (m_hasSelection) startDiff();
        return;
    }
    QScopedValueRollback filling(m_fillingFiles, true);
    QList<FileListModel::Entry> entries;
    for (const FileDiff &f : m_lastDiff.files) {
        FileListModel::Entry e;
        e.path = f.id();
        if (!m_lastDiff.sections.isEmpty()) {
            e.section = f.section;
            e.sectionTitle = m_lastDiff.sections.value(f.section).title;
        }
        e.status = f.status;
        e.binary = f.binary;
        e.inSubmodule = f.inSubmodule;
        if (f.submodule < 0) f.countChanges(&e.added, &e.removed);
        else if (f.submodule < m_lastDiff.submodules.size()) {
            e.submodule = true;
            const SubmoduleChange &s = m_lastDiff.submodules[f.submodule];
            e.expandable = s.expandable || s.expanded;
        }
        entries.append(e);
    }
    // Keep the selection (the list is refilled when the local changes are refreshed, the mode
    // changes...).
    const FileSelection sel = saveFileSelection();
    m_fileModel->setMode(fileListMode());
    // "Comments" leads to a commit's message: not on the local changes rows or a range of commits.
    m_fileModel->setEntries(entries, !m_rangeDiff && !m_selected.isPseudo());
    m_filledFullTree = false;
    restoreFileExpansion();
    restoreFileSelection(sel);
    QSet<QString> hl;
    if (m_findSpec.type == FindSpec::TouchingPaths && !m_findSpec.text.isEmpty()) {
        PathFilter pf(m_repo.raw(), m_findSpec.text.split(QLatin1Char(' '), Qt::SkipEmptyParts));
        for (const auto &e : entries)
            if (pf.matchesPath(FileDiff::pathOfId(e.path))) hl.insert(e.path);
    }
    m_fileModel->setHighlightedPaths(hl);
}

static const SubmoduleChange *submoduleAt(const DiffResult &d, const QString &path) {
    for (const SubmoduleChange &s : d.submodules)
        if (s.path == path) return &s;
    return nullptr;
}

void RepoTab::restoreFileExpansion() {
    QScopedValueRollback filling(m_fillingFiles, true);
    const bool tree = m_fullTreeMode->isChecked();
    for (const QModelIndex &i : m_fileModel->allIndexes()) {
        bool expand = false;
        if (i.data(FileListModel::IsFolderRole).toBool()) {
            const QString f = i.data(FileListModel::FolderPathRole).toString();
            expand = tree ? m_treeExpanded.contains(f) : !m_collapsedFolders.contains(f);
        } else if (i.data(FileListModel::IsSubmoduleRole).toBool()) {
            const QString p = i.data(FileListModel::PathRole).toString();
            const SubmoduleChange *s = submoduleAt(m_lastDiff, p);
            expand = s && s->expanded && !m_collapsedSubmodules.contains(p);
        } else {
            continue;
        }
        m_files->setExpanded(i, expand);
    }
    bool nodes = false;
    for (int r = 0; r < m_fileModel->rowCount() && !nodes; ++r) nodes = m_fileModel->hasChildren(m_fileModel->index(r, 0));
    m_files->setRootIsDecorated(nodes);
}

void RepoTab::onFileNodeExpanded(const QModelIndex &idx, bool expanded) {
    if (m_fillingFiles) return;
    if (!expanded) {
        // The current row inside goes to the node. What is selected inside stays selected (the
        // node shows it) and is there again when the node is expanded.
        for (QModelIndex a = m_files->currentIndex().parent(); a.isValid(); a = a.parent())
            if (a == idx) {
                QScopedValueRollback quiet(m_fillingFiles, true);
                m_files->selectionModel()->setCurrentIndex(idx, QItemSelectionModel::NoUpdate);
                break;
            }
    }
    if (idx.data(FileListModel::IsFolderRole).toBool()) {
        const QString f = idx.data(FileListModel::FolderPathRole).toString();
        if (m_fullTreeMode->isChecked()) {
            if (expanded) m_treeExpanded.insert(f);
            else m_treeExpanded.remove(f);
        } else {
            if (expanded) m_collapsedFolders.remove(f);
            else m_collapsedFolders.insert(f);
        }
        return;
    }
    if (!idx.data(FileListModel::IsSubmoduleRole).toBool()) return;
    // A submodule: in "Commits in between", its file changes are added to / taken out of the diff;
    // otherwise they are there anyway and only the node folds.
    const QString path = idx.data(FileListModel::PathRole).toString();
    if (expanded) m_collapsedSubmodules.remove(path);
    const SubmoduleChange *s = submoduleAt(m_lastDiff, path);
    if (m_submoduleMode->currentIndex() == DiffOptions::SubmoduleLog && s && (s->expandable || s->expanded)) {
        if (expanded == s->expanded) return;
        if (expanded) m_expandedSubmodules.insert(path);
        else m_expandedSubmodules.remove(path);
        startDiff();
    } else if (!expanded) {
        m_collapsedSubmodules.insert(path);
    }
}

QModelIndex RepoTab::visibleFileIndex(QModelIndex idx) const {
    for (QModelIndex p = idx.parent(); p.isValid(); p = p.parent())
        if (!m_files->isExpanded(p)) idx = p;
    return idx;
}

RepoTab::DiffPlace RepoTab::diffPlace() const {
    DiffPlace p;
    p.value = m_diff->verticalScrollBar()->value();
    p.file = m_diff->fileAtTop();
    if (!p.file.isEmpty()) p.offset = p.value - m_diff->fileTopLine(p.file);
    return p;
}

void RepoTab::restoreDiffPlace(const DiffPlace &p) {
    const int line = p.file.isEmpty() ? -1 : m_diff->fileTopLine(p.file);
    m_diff->verticalScrollBar()->setValue(line >= 0 ? line + p.offset : p.value);
}

QString RepoTab::fileNodeKey(const QModelIndex &idx) {
    if (!idx.isValid()) return {};
    if (idx.data(FileListModel::IsCommentsRole).toBool()) return QStringLiteral("c");
    if (idx.data(FileListModel::IsFolderRole).toBool()) return QLatin1String("d:") + idx.data(FileListModel::FolderPathRole).toString();
    return QLatin1String("f:") + idx.data(FileListModel::PathRole).toString();
}

QModelIndex RepoTab::fileNodeIndex(const QString &key) const {
    if (key == QLatin1String("c")) return m_fileModel->commentsIndex();
    if (key.startsWith(QLatin1String("d:"))) return m_fileModel->indexOfFolder(key.mid(2));
    if (key.startsWith(QLatin1String("f:"))) return m_fileModel->indexOfPath(key.mid(2));
    return {};
}

RepoTab::FileSelection RepoTab::saveFileSelection() const {
    FileSelection s;
    s.mode = m_fileModel->mode();
    s.fullTree = m_filledFullTree;
    s.current = fileNodeKey(m_files->currentIndex());
    for (const QModelIndex &i : m_files->selectionModel()->selectedRows()) {
        const QString key = fileNodeKey(i);
        s.keys << key;
        if (i.data(FileListModel::IsFolderRole).toBool()) {
            const QStringList files = m_fileModel->filesUnder(i);
            s.folderFiles.insert(key, files);
            for (const QString &f : files) s.files.insert(f);
        } else if (key.startsWith(QLatin1String("f:"))) {
            s.files.insert(key.mid(2));
        }
    }
    return s;
}

void RepoTab::restoreFileSelection(const FileSelection &s) {
    QItemSelection sel;
    QModelIndex first;
    auto add = [&](const QModelIndex &i) {
        if (!i.isValid()) return;
        sel.select(i, i);
        if (!first.isValid()) first = i;
    };
    if (s.mode == m_fileModel->mode() && s.fullTree == m_filledFullTree) {
        // The same nodes; a folder that is gone gives way to its files.
        for (const QString &key : s.keys) {
            const QModelIndex i = fileNodeIndex(key);
            if (i.isValid()) add(i);
            else
                for (const QString &f : s.folderFiles.value(key)) add(m_fileModel->indexOfPath(f));
        }
    } else {
        // Another layout: the same files, a folder for those that are all of a folder's files.
        if (s.keys.contains(QStringLiteral("c"))) add(m_fileModel->commentsIndex());
        std::function<void(const QModelIndex &)> walk = [&](const QModelIndex &parent) {
            for (int r = 0; r < m_fileModel->rowCount(parent); ++r) {
                const QModelIndex i = m_fileModel->index(r, 0, parent);
                if (i.data(FileListModel::IsFolderRole).toBool()) {
                    const QStringList files = m_fileModel->filesUnder(i);
                    if (!files.isEmpty() && std::all_of(files.cbegin(), files.cend(), [&](const QString &f) { return s.files.contains(f); }))
                        add(i);
                    else
                        walk(i);
                    continue;
                }
                const QString p = i.data(FileListModel::PathRole).toString();
                if (!p.isEmpty() && s.files.contains(p)) add(i);
                walk(i);   // a submodule's files
            }
        };
        if (!s.files.isEmpty()) walk(QModelIndex());
    }
    QModelIndex cur = fileNodeIndex(s.current);
    if (!cur.isValid()) cur = first;
    // What was selected is gone (a submodule's files once it is collapsed): the current row.
    if (sel.isEmpty() && !s.keys.isEmpty() && cur.isValid()) sel.select(cur, cur);
    // Not signalled: nothing changed for the user. The current row is visible (scrolling to a
    // hidden one would expand its folders).
    QSignalBlocker b(m_files->selectionModel());
    if (cur.isValid()) m_files->selectionModel()->setCurrentIndex(visibleFileIndex(cur), QItemSelectionModel::NoUpdate);
    m_files->selectionModel()->select(sel, QItemSelectionModel::ClearAndSelect);
    m_files->viewport()->update();
}

QStringList RepoTab::inDiffOrder(const QStringList &paths) const {
    QStringList out;
    for (const FileDiff &f : m_lastDiff.files)
        if (paths.contains(f.id())) out << f.id();
    for (const QString &p : paths)
        if (!out.contains(p)) out << p;
    return out;
}

void RepoTab::selectFileRow(const QString &path) {
    if (!changesMode() || onlySelectedActive()) return;
    const QModelIndex file = path.isEmpty() ? m_fileModel->commentsIndex() : m_fileModel->indexOfPath(path);
    QItemSelectionModel *sm = m_files->selectionModel();
    if (!file.isValid()) {
        if (path.isEmpty()) {   // the top of a diff without "Comments": no file
            QScopedValueRollback quiet(m_fillingFiles, true);
            sm->clear();
        }
        return;
    }
    // Already held by the selection: the file itself (even hidden in a collapsed folder) or a
    // folder / submodule holding it, e.g. the folder just clicked.
    for (QModelIndex a = file; a.isValid(); a = a.parent())
        if (sm->isSelected(a)) return;
    // The file itself is selected; if it is in a collapsed folder, the folder is the current row
    // and shows it.
    const QModelIndex row = visibleFileIndex(file);
    QScopedValueRollback quiet(m_fillingFiles, true);
    sm->setCurrentIndex(row, QItemSelectionModel::NoUpdate);
    sm->select(file, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    m_files->scrollTo(row);
}

void RepoTab::followDiffTop(const QString &path) {
    if (m_scrollingFromList || m_fillingFiles || m_renderingDiff) return;
    selectFileRow(path);
}

void RepoTab::onFileClicked(const QModelIndex &idx) {
    QString path = idx.data(FileListModel::PathRole).toString();
    if (idx.data(FileListModel::IsFolderRole).toBool()) {   // its first file in the diff
        if (m_fullTreeMode->isChecked()) return;
        path = inDiffOrder(m_fileModel->filesUnder(idx)).value(0);
        if (path.isEmpty()) return;
    }
    if (m_fullTreeMode->isChecked()) {
        if (path.isEmpty()) return;
        QByteArray data = DiffEngine::fileContents(m_repo, m_selected, path);
        QHash<QString, QByteArray> pictures;
        if (DiffEngine::isMarkdownPath(path) && data.size() <= DiffEngine::kMaxMarkdownBytes) {
            // The pictures it shows, read from the same version.
            QStringList lines = QString::fromUtf8(data).split(QLatin1Char('\n'));
            if (!lines.isEmpty() && lines.last().isEmpty()) lines.removeLast();
            qint64 budget = DiffEngine::kMaxImageTotal;
            pictures = DiffEngine::markdownPictures(m_repo, m_selected, path, lines, lines, &budget);
        }
        m_diff->showFileContents(path, QString::fromUtf8(data), pictures);
        return;
    }
    QScopedValueRollback scrolling(m_scrollingFromList, true);
    if (path.isEmpty()) m_diff->scrollToTop();
    else m_diff->scrollToFile(path);
}

void RepoTab::goHistory(int delta) {
    int i = m_historyIndex + delta;
    if (i < 0 || i >= m_history.size()) return;
    m_historyIndex = i;
    if (!selectCommit(m_history[i], false)) emit statusMessage(tr("Commit is no longer in the view"), 5000);
    m_backBtn->setEnabled(m_historyIndex > 0);
    m_fwdBtn->setEnabled(m_historyIndex + 1 < m_history.size());
}

void RepoTab::goToParent(int n) {
    const CommitInfo *c = m_model->commitAt(selectedRow());
    if (!c || n > c->parents.size()) return;
    selectCommit(c->parents[n - 1]);
}

void RepoTab::gotoCommitFromField() {
    QString text = m_findEdit->text().trimmed();
    if (text.isEmpty()) return;
    static const QRegularExpression hex(QStringLiteral("^[0-9a-fA-F]{4,40}$"));
    Oid id;
    if (hex.match(text).hasMatch()) {
        QList<int> rows = m_model->rowsWithPrefix(text);
        if (rows.size() == 1) {
            selectRow(rows.first());
            return;
        }
        if (rows.size() > 1) {
            QMessageBox::warning(this, tr("Error"), tr("Short SHA1 id %1 is ambiguous").arg(text));
            return;
        }
    }
    QString err;
    id = m_repo.resolveCommit(text, &err);
    if (id.isNull()) {
        QMessageBox::warning(this, tr("Error"), tr("Revision %1 is not known").arg(text));
        return;
    }
    if (!selectCommit(id))
        QMessageBox::warning(this, tr("Error"), tr("Revision %1 is not in the current view").arg(text));
}

// ---------------------------------------------------------------------------
// Find

FindSpec RepoTab::currentFindSpec() const {
    FindSpec s;
    const int what = m_findWhat->currentIndex();
    if (what == kFindGoto) return s;   // going to a commit, not finding: nothing highlighted
    s.type = what < 5 ? FindSpec::Containing : FindSpec::Type(what - 4);
    s.field = what < 5 ? FindSpec::Field(what) : FindSpec::AllFields;
    const bool matchCase = m_findCase->isChecked();
    s.mode = m_findRegex->isChecked() ? (matchCase ? FindSpec::Regexp : FindSpec::RegexpIgnoreCase)
                                      : (matchCase ? FindSpec::Exact : FindSpec::IgnoreCase);
    s.text = m_findEdit->text();
    return s;
}

void RepoTab::findChanged() {
    FindSpec s = currentFindSpec();
    if (s.type == FindSpec::Containing) runFind();
    else m_findTimer->start();
}

void RepoTab::runFind() {
    m_findSpec = currentFindSpec();
    m_searcher->cancel();
    m_model->setHighlighted({});
    m_diff->setFindSpec(m_findSpec);
    if (m_findSpec.isEmpty()) return;
    if (m_findSpec.type == FindSpec::Containing) {
        QSet<Oid> hits;
        for (int r = 0; r < m_model->rowCount(); ++r) {
            const CommitInfo *c = m_model->commitAt(r);
            if (Search::matchesFields(*c, m_findSpec)) hits.insert(c->id);
        }
        m_model->setHighlighted(hits);
    } else {
        m_contentSearchDone = false;
        m_searcher->start(m_repoPath, m_model->allIds(), m_findSpec);
    }
    if (!changesMode()) return;
    fillFileList();
}

void RepoTab::findNext(int dir) {
    if (m_findEdit->text().isEmpty()) {
        m_findEdit->setFocus();
        return;
    }
    if (m_findWhat->currentIndex() == kFindGoto) {
        gotoCommitFromField();
        return;
    }
    if (!(currentFindSpec() == m_findSpec)) runFind();
    const int n = m_model->rowCount();
    int r = selectedRow();
    if (r < 0) r = dir > 0 ? -1 : n;
    for (int i = r + dir; i >= 0 && i < n; i += dir) {
        const CommitInfo *c = m_model->commitAt(i);
        if (m_model->isHighlighted(c->id)) {
            selectRow(i);
            return;
        }
    }
    emit statusMessage(m_contentSearchDone ? tr("Not found") : tr("Not found yet (still searching)"), 4000);
}

// ---------------------------------------------------------------------------
// Views

void RepoTab::showView(int index) {
    if (index < 0 || index >= m_views.size()) return;
    m_currentView = index;
    m_extraTips.clear();
    emit viewsChanged();
    startLoad(true);
}

void RepoTab::newView() {
    ViewDef v;
    v.name = tr("View %1").arg(m_views.size());
    ViewDialog dlg(v, true, this);
    int rc = dlg.exec();
    if (rc == QDialog::Rejected) return;
    m_views.append(dlg.view());
    m_currentView = int(m_views.size()) - 1;
    m_extraTips.clear();
    Settings::instance().views.clear();
    for (const ViewDef &d : m_views.mid(1))
        if (d.remember) Settings::instance().views << d;
    Settings::instance().save();
    emit viewsChanged();
    startLoad(true);
}

void RepoTab::editView() {
    if (m_currentView < 0 || m_currentView >= m_views.size()) return;
    ViewDialog dlg(m_views[m_currentView], false, this);
    int rc = dlg.exec();
    if (rc == QDialog::Rejected) return;
    ViewDef v = dlg.view();
    if (m_currentView == 0) v.name = m_views[0].name;
    bool changed = !(v.args == m_views[m_currentView].args);
    m_views[m_currentView] = v;
    Settings::instance().views.clear();
    for (const ViewDef &d : m_views.mid(1))
        if (d.remember && d.name != tr("Command line")) Settings::instance().views << d;
    Settings::instance().save();
    emit viewsChanged();
    if (changed) startLoad(true);
}

void RepoTab::deleteView() {
    if (m_currentView <= 0) return;
    m_views.removeAt(m_currentView);
    m_currentView = 0;
    m_extraTips.clear();
    Settings::instance().views.clear();
    for (const ViewDef &d : m_views.mid(1))
        if (d.remember) Settings::instance().views << d;
    Settings::instance().save();
    emit viewsChanged();
    startLoad(true);
}

// ---------------------------------------------------------------------------
// Context menus

void RepoTab::rowMenu(int row, const QPoint &pos) {
    const CommitInfo *c = m_model->commitAt(row);
    if (!c) return;
    if (const StashEntry *s = stashOf(c->id)) return stashMenu(*s, pos);
    const Oid id = c->id;
    const bool hasSel = m_hasSelection;
    const Oid sel = m_selected;
    const Oid mark = m_model->marked();
    QMenu menu(this);
    auto diffSel = [this, id, sel, hasSel](bool reverse) {
        if (!hasSel || sel == id) return;
        reverse ? showRangeDiff(sel, id) : showRangeDiff(id, sel);
    };
    auto diffMark = [this, id, mark](bool reverse) {
        if (mark.isNull()) return;
        reverse ? showRangeDiff(mark, id) : showRangeDiff(id, mark);
    };
    QAction *a;
    a = menu.addAction(tr("Diff this -> selected"), this, [diffSel] { diffSel(false); });
    a->setEnabled(hasSel && sel != id);
    a = menu.addAction(tr("Diff selected -> this"), this, [diffSel] { diffSel(true); });
    a->setEnabled(hasSel && sel != id);
    menu.addAction(tr("Make patch"), this, [this, id] { makePatch(id); });
    if (!id.isPseudo()) {
        menu.addAction(tr("Create tag"), this, [this, id] { createTag(id); });
        menu.addAction(tr("Copy commit reference"), this, [this, id] { copyReference(id); });
        menu.addAction(tr("Write commit to file"), this, [this, id] { writeCommit(id); });
        menu.addAction(tr("Create new branch"), this, [this, id] { createBranch(id); });
        menu.addAction(tr("Cherry-pick this commit"), this, [this, id] { cherryPick(id); });
        menu.addAction(tr("Reset HEAD branch to here"), this, [this, id] { resetHere(id); });
        menu.addAction(tr("Mark this commit"), this, [this, id] { m_model->setMarked(id); });
        a = menu.addAction(tr("Return to mark"), this, [this, mark] { selectCommit(mark); });
        a->setEnabled(!mark.isNull());
        a = menu.addAction(tr("Find descendant of this and mark"), this, [this, id] { findCommonDescendant(id); });
        a->setEnabled(!mark.isNull());
        a = menu.addAction(tr("Compare with marked commit"), this, [this, id] { compareWithMarked(id); });
        a->setEnabled(!mark.isNull());
    }
    a = menu.addAction(tr("Diff this -> marked commit"), this, [diffMark] { diffMark(false); });
    a->setEnabled(!mark.isNull() && mark != id);
    a = menu.addAction(tr("Diff marked commit -> this"), this, [diffMark] { diffMark(true); });
    a->setEnabled(!mark.isNull() && mark != id);
    if (!id.isPseudo()) {
        menu.addAction(tr("Revert this commit"), this, [this, id] { revertCommit(id); });
        menu.addSeparator();
        menu.addAction(tr("Check out this commit (detached)"), this, [this, id] {
            reportOp(Ops::checkoutCommit(m_repo, id), tr("Checkout"));
        });
        menu.addAction(tr("Copy commit ID"), this, [id] { QApplication::clipboard()->setText(id.hex()); });
    }
    menu.exec(pos);
}

void RepoTab::refMenu(int, const RefInfo &ref, const QPoint &pos) {
    if (ref.kind == RefInfo::Stash) {
        if (const StashEntry *s = stashOf(ref.commit)) stashMenu(*s, pos);
        return;
    }
    QMenu menu(this);
    if (ref.fullName.isEmpty()) {
        // The label of a commit added to the list from the reflog.
        menu.addAction(tr("Create new branch"), this, [this, ref] { createBranch(ref.commit); });
        menu.addAction(tr("Remove from the list"), this, [this, ref] {
            m_extraTips.removeIf([&](const ExtraTip &t) { return t.id == ref.commit; });
            startLoad(true);
        });
        menu.addAction(tr("Copy commit ID"), this, [ref] { QApplication::clipboard()->setText(ref.commit.hex()); });
        menu.exec(pos);
        return;
    }
    menu.addAction(ref.kind == RefInfo::Tag ? tr("Show this tag's commits") : tr("Show this branch's commits"), this,
                   [this, ref] { chooseBranch(ref.fullName); });
    if (ref.kind != RefInfo::Tag) {
        QAction *a = menu.addAction(tr("Show this branch's reflog"), this, [this, ref] { showReflog(ref.fullName); });
        a->setEnabled(git_reference_has_log(m_repo.raw(), ref.fullName.toUtf8().constData()) == 1);
        git_error_clear();
        // Compare versions (git range-diff): with the previous position, or with the upstream.
        bool previous = false;
        for (const ReflogEntry &e : Reflogs::read(m_repo, ref.fullName, nullptr, 100).entries)
            previous |= e.exists && e.newId != ref.commit;
        a = menu.addAction(tr("Compare with previous version"), this, [this, ref] { compareVersions(ref.fullName); });
        a->setEnabled(previous);
        if (ref.kind == RefInfo::LocalBranch && !ref.upstream.isEmpty()) {
            for (const RefInfo &u : std::as_const(m_refs.refs))
                if (u.kind == RefInfo::RemoteBranch && u.name == ref.upstream && u.commit != ref.commit)
                    menu.addAction(tr("Compare with %1").arg(u.name), this,
                                   [this, ref, u] { compareVersions(ref.fullName, u.commit, u.name); });
        }
        menu.addAction(tr("Review this branch"), this, [this, ref] { reviewBranch(ref.fullName); });
    }
    menu.addSeparator();
    menu.addAction(tr("Check out this branch"), this, [this, ref] { checkoutBranch(ref); });
    menu.addAction(tr("Rename this branch"), this, [this, ref] { renameBranch(ref); });
    menu.addAction(tr("Remove this branch"), this, [this, ref] { removeBranch(ref); });
    menu.addAction(tr("Copy branch name"), this, [ref] { QApplication::clipboard()->setText(ref.name); });
    menu.exec(pos);
}

void RepoTab::fileMenu(const QPoint &pos) {
    QModelIndex idx = m_files->indexAt(pos);
    QString path = idx.data(FileListModel::PathRole).toString();
    if (path.isEmpty() && idx.data(FileListModel::IsFolderRole).toBool()) path = idx.data(FileListModel::FolderPathRole).toString();
    if (path.isEmpty()) return;
    QMenu menu(this);
    // Local changes: stage / unstage / discard the selected files.
    const DiffView::ActionSet set = localActionSet();
    if (set != DiffView::NoActions) {
        // A folder row: the selection if the row is part of it, otherwise the folder's files.
        const bool folderRow = idx.data(FileListModel::IsFolderRole).toBool();
        const QStringList files = !folderRow ? selectedFiles(path)
                                  : m_files->selectionModel()->isSelected(idx) ? selectedFiles(QString())
                                                                               : folderFiles(path);
        if (files.isEmpty()) return;
        int actions = 0;
        int untracked = 0;
        for (const QString &f : files) {
            actions |= m_diff->fileActions(f);
            if (m_diff->fileActions(f) & DiffView::DeleteAction) ++untracked;
        }
        const int n = int(files.size());
        auto add = [&](int action, const QString &text) {
            QAction *a = menu.addAction(text, this, [this, files, action] { fileAction(files, action); });
            a->setEnabled((actions & action) && !localOpBusy());
        };
        if (set == DiffView::WorkdirActions) {
            add(DiffView::StageAction, n == 1 ? tr("Stage") : tr("Stage %n files", nullptr, n));
            if (untracked < n) add(DiffView::DiscardAction, n == 1 ? tr("Discard changes") : tr("Discard changes to %1").arg(fileCount(n - untracked)));
            if (untracked > 0) add(DiffView::DeleteAction, untracked == 1 ? tr("Delete untracked file") : tr("Delete %n untracked files", nullptr, untracked));
        } else {
            add(DiffView::UnstageAction, n == 1 ? tr("Unstage") : tr("Unstage %n files", nullptr, n));
        }
        if (canUndoDiscard()) menu.addAction(tr("Undo last discard"), this, &RepoTab::undoDiscard);
        menu.addSeparator();
        if (idx.data(FileListModel::IsFolderRole).toBool()) {
            menu.exec(m_files->viewport()->mapToGlobal(pos));
            return;
        }
    } else if (idx.data(FileListModel::IsFolderRole).toBool()) {
        return;
    }
    // `path` is the file's id (a file in two sections of a stash's diff has one of its own).
    const QString file = FileDiff::pathOfId(path);
    auto highlight = [this, file](bool only) {
        QString text = only ? file : (m_findWhat->currentIndex() == kFindPaths && !m_findEdit->text().isEmpty()
                                          ? m_findEdit->text() + QLatin1Char(' ') + file
                                          : file);
        m_findWhat->setCurrentIndex(kFindPaths);
        m_findEdit->setText(text);
        runFind();
    };
    menu.addAction(tr("Highlight this too"), this, [highlight] { highlight(false); });
    menu.addAction(tr("Highlight this only"), this, [highlight] { highlight(true); });
    menu.addAction(tr("External diff"), this, [this, path] { externalDiff(path); });
    std::optional<Oid> parent = sideCommit(true, path);
    QAction *a = menu.addAction(tr("Blame parent commit"), this, [this, path] { blame(path, true, 0); });
    a->setEnabled(parent && !m_selected.isPseudo());
    a = menu.addAction(tr("Blame this commit"), this, [this, path] { blame(path, false, 0); });
    a->setEnabled(sideCommit(false, path).has_value());
    if (canOpenSubmodule(file))
        menu.addAction(tr("Open submodule in new tab"), this, [this, file] { openSubmodule(file, Oid()); });
    menu.addAction(tr("Copy path"), this, [file] { QApplication::clipboard()->setText(file); });
    menu.exec(m_files->viewport()->mapToGlobal(pos));
}

void RepoTab::diffMenu(const DiffLineInfo &info, const QPoint &pos) {
    QMenu menu(this);
    bool line = !info.path.isEmpty() && !info.kind.isNull() && !m_rangeDiff &&
                sideCommit(info.kind == QLatin1Char('-'), info.path).has_value();
    QAction *a = menu.addAction(tr("Show origin of this line"), this, [this, info] { showLineOrigin(info); });
    a->setEnabled(line);
    a = menu.addAction(tr("Run blame on this line"), this, [this, info] {
        const bool old = info.kind == QLatin1Char('-');
        blame(info.path, old, old ? info.oldLine : info.newLine);
    });
    a->setEnabled(line);
    if (const QString file = FileDiff::pathOfId(info.path); !file.isEmpty() && canOpenSubmodule(file))
        menu.addAction(tr("Open submodule in new tab"), this, [this, file] { openSubmodule(file, Oid()); });
    // Local changes: the hunk under the mouse and its file.
    if (localActionSet() != DiffView::NoActions && !info.path.isEmpty()) {
        const int hunks = info.hunk >= 0 ? m_diff->hunkActions(info.path) : 0;
        const int files = m_diff->fileActions(info.path);
        if (hunks || files) menu.addSeparator();
        for (int action : {int(DiffView::StageAction), int(DiffView::UnstageAction), int(DiffView::DiscardAction)})
            if (hunks & action)
                menu.addAction(DiffView::actionLabel(action, true), this,
                               [this, info, action] { hunkAction(info.path, info.hunk, action); })
                    ->setEnabled(!localOpBusy());
        for (int action : {int(DiffView::StageAction), int(DiffView::UnstageAction), int(DiffView::DiscardAction),
                           int(DiffView::DeleteAction)})
            if (files & action) {
                const QString text = action == DiffView::StageAction     ? tr("Stage file")
                                     : action == DiffView::UnstageAction ? tr("Unstage file")
                                     : action == DiffView::DiscardAction ? tr("Discard file changes")
                                                                         : tr("Delete untracked file");
                menu.addAction(text, this, [this, info, action] { fileAction({info.path}, action); })
                    ->setEnabled(!localOpBusy());
            }
    }
    if (canUndoDiscard() && localActionSet() == DiffView::WorkdirActions)
        menu.addAction(tr("Undo last discard"), this, &RepoTab::undoDiscard);
    // The file's unchanged lines left out of its diff.
    if (!info.path.isEmpty() && (m_diff->canExpand(info.path) || m_diff->hasExpanded(info.path))) {
        menu.addSeparator();
        menu.addAction(tr("Show whole file"), this, [this, path = info.path] { m_diff->expandWholeFile(path); })
            ->setEnabled(m_diff->canExpand(info.path));
        menu.addAction(tr("Collapse unchanged lines"), this, [this, path = info.path] { m_diff->collapseExpanded(path); })
            ->setEnabled(m_diff->hasExpanded(info.path));
    }
    // Folding files.
    if (m_diff->anyFolded(false) || m_diff->anyFolded(true)) {
        menu.addSeparator();
        if (!info.path.isEmpty() && m_diff->canFold(info.path)) {
            const bool folded = m_diff->isFolded(info.path);
            menu.addAction(folded ? tr("Show file") : tr("Fold file"), this,
                           [this, path = info.path, folded] { m_diff->setFolded(path, !folded); });
        }
        menu.addAction(tr("Fold all files"), this, [this] { m_diff->setAllFolded(true); })->setEnabled(m_diff->anyFolded(false));
        menu.addAction(tr("Show all files"), this, [this] { m_diff->setAllFolded(false); })->setEnabled(m_diff->anyFolded(true));
    }
    menu.addSeparator();
    menu.addAction(tr("Copy"), m_diff, &QPlainTextEdit::copy);
    menu.addAction(tr("Select all"), m_diff, &QPlainTextEdit::selectAll);
    menu.exec(pos);
}

// ---------------------------------------------------------------------------
// Commit preparation

DiffView::ActionSet RepoTab::localActionSet() const {
    if (m_rangeDiff || !m_hasSelection || m_repo.isBare()) return DiffView::NoActions;
    if (m_selected.isWorkdir()) return DiffView::WorkdirActions;
    if (m_selected.isIndex()) return DiffView::IndexActions;
    return DiffView::NoActions;
}

void RepoTab::updateLocalUi() {
    const DiffView::ActionSet set = m_fullTreeMode->isChecked() ? DiffView::NoActions : localActionSet();
    const bool any = !allLocalFiles().isEmpty();
    const bool busy = localOpBusy();   // the buttons come back once its outcome is shown
    m_stageAllBtn->setVisible(set == DiffView::WorkdirActions && any && !busy);
    m_unstageAllBtn->setVisible(set == DiffView::IndexActions && any && !busy);
    m_fileDelegate->setRowAction(set == DiffView::WorkdirActions ? FileListDelegate::StageRow
                                 : set == DiffView::IndexActions ? FileListDelegate::UnstageRow
                                                                 : FileListDelegate::NoRowAction);
    m_fileDelegate->setBusy(busy);
    m_files->viewport()->update();
}

void RepoTab::updateCommitPane() {
    if (!m_commitPane) return;
    bool published = false;
    for (const RefInfo &r : m_refs.refs)
        if (r.kind == RefInfo::LocalBranch && r.name == m_refs.headBranch && !r.upstream.isEmpty())
            published = r.ahead == 0;   // HEAD is on (or behind) its upstream
    m_commitPane->setHead(m_refs.headBranch, m_refs.head.isNull(), published);
}

void RepoTab::refreshLocalChanges() {
    if (!m_activated || m_repo.isBare()) return;
    if (m_opPhase == LocalOpPhase::Running) return;   // read once git is done (onLocalOpDone())
    if (m_localWatcher.isRunning()) {
        m_localPending = true;
        return;
    }
    const QString path = m_repoPath;
    const bool untracked = Settings::instance().showUntracked;
    m_localWatcher.setFuture(QtConcurrent::run([path, untracked] {
        LocalState st;
        try {
            Repository repo = Repository::open(path);
            repo.localChanges(&st.index, &st.workdir, untracked);
            st.head = repo.head(&st.headBranch);
            st.staged = Ops::stagedSummary(repo);
            st.stash = repo.stash(&st.stashCount);
        } catch (const GitError &) {
        }
        return st;
    }));
}

void RepoTab::onLocalStateReady() {
    const LocalState st = m_localWatcher.result();
    if (m_localPending) {
        m_localPending = false;
        refreshLocalChanges();
        return;   // a newer state is on its way
    }
    m_opStatePending = false;
    // Whatever the state leads to (nothing, the diff refreshed, a reload), the outcome of a staging
    // operation is shown once that is done.
    const auto settle = qScopeGuard([this] { settleLocalOp(); });
    if (m_commitPane) m_commitPane->setStaged(st.staged);
    if (m_loader->isRunning()) return;   // the load in progress shows the current state
    // Committed, checked out or reset outside gitq (another branch checked out at the same commit
    // changes which branch the local changes rows go with).
    if (st.head != m_refs.head || st.headBranch != m_refs.headBranch) {
        startLoad(true);
        return;
    }
    // Stashed, popped or dropped outside gitq: the stashes listed again, or the branch picker's count.
    if (st.stash != m_refs.stash || st.stashCount != m_refs.stashCount) {
        if (showingStashes()) {
            startLoad(true);
            return;
        }
        m_refs.stash = st.stash;
        m_refs.stashCount = st.stashCount;
        m_branchPicker->setRefs(m_refs);
    }
    if (!Settings::instance().showLocalChanges || !m_opts.showLocalChanges) return;
    const bool hasWorkdir = m_model->rowOf(Oid::workdirId()) >= 0, hasIndex = m_model->rowOf(Oid::indexId()) >= 0;
    // Without the rows, HEAD must be in the view for them to appear (as LogLoader decides).
    if (!hasWorkdir && !hasIndex && (st.head.isNull() || m_model->rowOf(st.head) < 0)) return;
    if (hasWorkdir == st.workdir && hasIndex == st.index) {
        // Same rows: refresh the local changes diff shown.
        if (m_hasSelection && m_selected.isPseudo() && !m_rangeDiff) {
            startDiff();
            m_quietDiffSeq = m_diffSeq;
        }
        return;
    }
    // A row comes or goes: reload. When the row shown goes away, show the other one.
    std::optional<Oid> next;
    if (m_hasSelection && !m_rangeDiff && m_selected.isWorkdir() && !st.workdir)
        next = st.index ? Oid::indexId() : st.head;
    else if (m_hasSelection && !m_rangeDiff && m_selected.isIndex() && !st.index)
        next = st.workdir ? Oid::workdirId() : st.head;
    startLoad(true);
    if (next) m_pendingSelect = next;
}

QStringList RepoTab::selectedFiles(const QString &clicked) const {
    QStringList out;
    bool clickedSelected = clicked.isEmpty();
    const QModelIndexList rows = m_files->selectionModel()->selectedRows();
    for (const QModelIndex &i : rows) {
        if (i.data(FileListModel::IsFolderRole).toBool()) {
            for (const QString &p : m_fileModel->filesUnder(i))
                if (!out.contains(p)) out << p;
            continue;
        }
        const QString p = i.data(FileListModel::PathRole).toString();
        if (p.isEmpty()) continue;
        if (p == clicked) clickedSelected = true;
        if (!out.contains(p)) out << p;
    }
    if (!clickedSelected) return {clicked};
    return inDiffOrder(out);
}

QStringList RepoTab::folderFiles(const QString &folder) const {
    return m_fileModel->filesUnder(m_fileModel->indexOfFolder(folder));
}

QStringList RepoTab::withOldPaths(const QStringList &paths) const {
    QStringList out = paths;
    for (const FileDiff &f : m_lastDiff.files)
        if (paths.contains(f.path()) && !f.oldPath.isEmpty() && f.oldPath != f.path() && !out.contains(f.oldPath))
            out << f.oldPath;
    return out;
}

QStringList RepoTab::allLocalFiles() const {
    QStringList out;
    if (localActionSet() == DiffView::NoActions) return out;
    for (const FileDiff &f : m_lastDiff.files)
        if (f.inSubmodule.isEmpty()) out << f.path();
    return out;
}

void RepoTab::fileAction(const QStringList &pathsIn, int action) {
    if (localOpBusy()) return;   // one at a time: the buttons show the files as they were
    // Only files that offer the action (e.g. not files inside submodules).
    QStringList paths;
    for (const QString &p : pathsIn)
        if (m_diff->fileActions(p) & action) paths << p;
    if (paths.isEmpty()) return;
    auto listing = [](const QStringList &files) {
        QStringList shown = files.mid(0, 10);
        if (files.size() > 10) shown << tr("… and %n more", nullptr, int(files.size() - 10));
        return shown.join(QLatin1Char('\n'));
    };
    const QString count = fileCount(int(paths.size()));
    switch (action) {
    case DiffView::StageAction: {
        const QStringList all = withOldPaths(paths);
        startLocalOp(tr("Stage"), tr("Staging…"), tr("Staged %1").arg(count),
                     [all](const Repository &repo, QList<DiscardBackup> *) { return Ops::stageFiles(repo, all); },
                     paths);
        return;
    }
    case DiffView::UnstageAction: {
        const QStringList all = withOldPaths(paths);
        startLocalOp(tr("Unstage"), tr("Unstaging…"), tr("Unstaged %1").arg(count),
                     [all](const Repository &repo, QList<DiscardBackup> *) { return Ops::unstageFiles(repo, all); },
                     paths);
        return;
    }
    case DiffView::DiscardAction: {
        const auto answer = QMessageBox::question(
            this, tr("Discard changes"),
            tr("Discard the changes to these files? They go back to their staged version.\n\n%1\n\n"
               "A copy is kept: Edit ▸ Undo last discard brings the changes back.")
                .arg(listing(paths)),
            QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Cancel);
        if (answer != QMessageBox::Discard || localOpBusy()) return;
        startLocalOp(tr("Discard"), tr("Discarding…"), tr("Discarded the changes to %1").arg(count),
                     [paths](const Repository &repo, QList<DiscardBackup> *backups) {
                         return Ops::discardFiles(repo, paths, backups);
                     },
                     paths);
        return;
    }
    case DiffView::DeleteAction: {
        const auto answer = QMessageBox::question(
            this, tr("Delete untracked files"),
            tr("Delete these untracked files?\n\n%1\n\nA copy is kept: Edit ▸ Undo last discard brings them back.")
                .arg(listing(paths)),
            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
        if (answer != QMessageBox::Yes || localOpBusy()) return;
        startLocalOp(tr("Delete"), tr("Deleting…"), tr("Deleted %1").arg(count),
                     [paths](const Repository &repo, QList<DiscardBackup> *backups) {
                         return Ops::deleteUntracked(repo, paths, backups);
                     },
                     paths);
        return;
    }
    default:
        return;
    }
}

void RepoTab::hunkAction(const QString &path, int hunk, int action) {
    if (localOpBusy()) return;   // one at a time: the hunks shown may have changed
    if (!(m_diff->hunkActions(path) & action)) return;
    for (const FileDiff &f : m_diff->result().files) {
        if (f.path() != path || !f.inSubmodule.isEmpty()) continue;
        const QList<FileDiff::Hunk> hunks = f.hunks();
        if (hunk < 0 || hunk >= hunks.size()) return;
        HunkRef ref;
        ref.path = path;
        ref.context = diffOptions().context;
        ref.compare = diffOptions().compare;
        ref.header = f.lines[hunks[hunk].start];
        ref.body = f.lines.mid(hunks[hunk].start + 1, hunks[hunk].end - hunks[hunk].start - 1);
        const Ops::HunkAction op = action == DiffView::StageAction     ? Ops::StageHunk
                                   : action == DiffView::UnstageAction ? Ops::UnstageHunk
                                                                       : Ops::DiscardHunk;
        // Show the hunk that follows where this one is once the diff is refreshed.
        const QStringList files = m_diff->files();
        const int at = int(files.indexOf(path));
        if (const std::optional<int> offset = m_diff->hunkLineOffset(path, hunk); offset && at >= 0)
            m_hunkAnchor = HunkAnchor{m_selected, path, hunk, *offset, files.mid(0, at), files.mid(at + 1)};
        const QString busy = op == Ops::StageHunk     ? tr("Staging…")
                             : op == Ops::UnstageHunk ? tr("Unstaging…")
                                                      : tr("Discarding…");
        const QString done = op == Ops::StageHunk     ? tr("Staged a hunk of %1").arg(path)
                             : op == Ops::UnstageHunk ? tr("Unstaged a hunk of %1").arg(path)
                                                      : tr("Discarded a hunk of %1").arg(path);
        startLocalOp(DiffView::actionLabel(action, true), busy, done,
                     [ref, op](const Repository &repo, QList<DiscardBackup> *backups) {
                         return Ops::applyHunk(repo, ref, op, backups);
                     },
                     {}, path, hunk);
        return;
    }
}

void RepoTab::startLocalOp(const QString &what, const QString &busyText, const QString &okMessage, LocalWork work,
                           const QStringList &files, const QString &hunkFile, int hunk) {
    m_opPhase = LocalOpPhase::Running;
    m_opWhat = what;
    m_opOkMessage = okMessage;
    m_diff->setActionsBusy(files, hunkFile, hunk);
    m_diffBusy->start(busyText);
    m_filesBusy->start(busyText);
    if (m_commitPane) m_commitPane->setStagingBusy(true);
    updateLocalUi();
    emit statusMessage(busyText, 0);
    const QString path = m_repoPath;
    m_opWatcher.setFuture(QtConcurrent::run([path, work] {
        LocalOpJob job;
        try {
            const Repository repo = Repository::open(path);
            job.result = work(repo, &job.backups);
        } catch (const GitError &e) {
            job.result = OpResult::fail(e.message());
        }
        return job;
    }));
}

void RepoTab::onLocalOpDone() {
    const LocalOpJob job = m_opWatcher.result();
    // The diffs started from now on show the outcome; the local state is read again first.
    m_opPhase = LocalOpPhase::Refreshing;
    m_opDiffSeq = m_diffSeq;
    m_opStatePending = m_activated && !m_repo.isBare();
    if (!job.result.ok) m_hunkAnchor.reset();
    afterLocalOp(job.result.ok ? OpResult{true, false, m_opOkMessage, {}} : job.result, m_opWhat, job.backups);
}

void RepoTab::settleLocalOp() {
    if (m_opPhase != LocalOpPhase::Refreshing) return;
    if (m_opStatePending) return;   // the local state is being read
    if (m_diffSeq > m_opDiffSeq) {
        // A diff made since the operation: done once it is shown.
        if (m_diffDoneSeq == m_diffSeq) endLocalOp();
        return;
    }
    if (m_loading) return;   // the reload selects the row shown again, which shows its diff
    endLocalOp();
}

void RepoTab::endLocalOp() {
    m_opPhase = LocalOpPhase::None;
    m_diff->clearActionsBusy();
    m_diffBusy->stop();
    m_filesBusy->stop();
    if (m_commitPane) m_commitPane->setStagingBusy(false);
    updateLocalUi();
}

void RepoTab::afterLocalOp(const OpResult &r, const QString &what, const QList<DiscardBackup> &backups) {
    if (!backups.isEmpty()) {
        m_discards.append(backups);
        while (m_discards.size() > 50) m_discards.removeFirst();
    }
    // Refreshed first: the view shows what happened while a failure is reported. (The git directory
    // watcher refreshes again shortly after git's last change, which also picks up work tree edits
    // made meanwhile.)
    refreshLocalChanges();
    emit statusMessage(r.ok ? r.message : QString(), r.ok ? 5000 : 0);
    if (!r.ok) QMessageBox::warning(this, tr("%1 failed").arg(what), r.message);
    settleLocalOp();   // nothing to read (bare repository, say)
}

void RepoTab::undoDiscard() {
    if (m_discards.isEmpty() || localOpBusy()) return;
    const QList<DiscardBackup> last = m_discards.last();
    QStringList files;
    for (const DiscardBackup &b : last) files << b.path;
    const auto answer = QMessageBox::question(
        this, tr("Undo discard"),
        tr("Bring back the discarded content of these files? It replaces what they hold now.\n\n%1")
            .arg(files.mid(0, 10).join(QLatin1Char('\n'))),
        QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Yes);
    if (answer != QMessageBox::Yes || localOpBusy() || m_discards.isEmpty()) return;
    m_discards.removeLast();
    startLocalOp(tr("Undo discard"), tr("Restoring…"), tr("Restored %1").arg(fileCount(int(last.size()))),
                 [last](const Repository &repo, QList<DiscardBackup> *) {
                     OpResult r;
                     for (const DiscardBackup &b : last) {
                         OpResult one = Ops::restoreDiscarded(repo, b);
                         if (!one.ok) r = one;
                     }
                     return r;
                 },
                 files);
}

void RepoTab::onCommitted(const OpResult &r) {
    if (!r.ok) {
        emit statusMessage(QString(), 0);
        QMessageBox box(QMessageBox::Warning, tr("Commit failed"),
                        tr("git commit did not succeed. Its output (hooks included) follows."), QMessageBox::Ok, this);
        box.setDetailedText(r.message);
        box.setInformativeText(r.message.section(QLatin1Char('\n'), 0, 2));
        box.exec();
        refreshLocalChanges();
        return;
    }
    emit statusMessage(r.message, 5000);
    startLoad(false);
    if (!r.newCommit.isNull()) m_pendingSelect = r.newCommit;
}

// ---------------------------------------------------------------------------
// Commands

void RepoTab::reportOp(const OpResult &r, const QString &what) {
    if (!r.ok) QMessageBox::warning(this, tr("%1 failed").arg(what), r.message);
    else if (!r.message.isEmpty()) emit statusMessage(r.message, 5000);
    refreshAfterChange();
    if (r.ok && !r.newCommit.isNull()) m_pendingSelect = r.newCommit;
}

void RepoTab::makePatch(const Oid &id) {
    Oid from = m_selected;
    if (!m_hasSelection || from == id) {
        const CommitInfo *c = m_model->commitAt(m_model->rowOf(id));
        from = c && !c->parents.isEmpty() ? c->parents.first() : Oid();
    }
    PatchDialog dlg(tr("Gitq: make patch"), from.hex(), id.hex(), QDir::current().filePath(QStringLiteral("patch")), true, this);
    if (dlg.exec() != QDialog::Accepted) return;
    Oid f = m_repo.resolveCommit(dlg.from()), t = m_repo.resolveCommit(dlg.to());
    if (dlg.from() == Oid::workdirId().hex()) f = Oid::workdirId();
    if (dlg.to() == Oid::workdirId().hex()) t = Oid::workdirId();
    if (dlg.from() == Oid::indexId().hex()) f = Oid::indexId();
    if (dlg.to() == Oid::indexId().hex()) t = Oid::indexId();
    QString err;
    QString text = Ops::makePatch(m_repo, f, t, &err);
    if (!err.isEmpty()) {
        QMessageBox::warning(this, tr("Error creating patch"), err);
        return;
    }
    QFile file(dlg.file());
    if (!file.open(QIODevice::WriteOnly) || file.write(text.toUtf8()) < 0)
        QMessageBox::warning(this, tr("Error creating patch"), file.errorString());
}

void RepoTab::writeCommit(const Oid &id) {
    PatchDialog dlg(tr("Gitq: write commit to file"), {}, id.hex(), QDir::current().filePath(QStringLiteral("commit-") + id.shortHex()),
                    false, this);
    if (dlg.exec() != QDialog::Accepted) return;
    QString err;
    QString text = Ops::commitAsEmail(m_repo, id, &err);
    if (!err.isEmpty()) {
        QMessageBox::warning(this, tr("Error writing commit"), err);
        return;
    }
    QFile file(dlg.file());
    if (!file.open(QIODevice::WriteOnly) || file.write(text.toUtf8()) < 0)
        QMessageBox::warning(this, tr("Error writing commit"), file.errorString());
}

void RepoTab::createTag(const Oid &id) {
    NameDialog dlg(tr("Gitq: create tag"), id.hex(), tr("Tag name:"), true, this);
    if (dlg.exec() != QDialog::Accepted || dlg.name().isEmpty()) return;
    for (const RefInfo &r : m_refs.refs)
        if (r.kind == RefInfo::Tag && r.name == dlg.name()) {
            QMessageBox::warning(this, tr("Error"), tr("Tag \"%1\" already exists").arg(dlg.name()));
            return;
        }
    OpResult r = Ops::createTag(m_repo, dlg.name(), id, dlg.message());
    if (!r.ok) QMessageBox::warning(this, tr("Error creating tag"), r.message);
    rereadRefs();
}

void RepoTab::createBranch(const Oid &id) {
    NameDialog dlg(tr("Gitq: create new branch"), id.hex(), tr("Name:"), false, this);
    if (dlg.exec() != QDialog::Accepted || dlg.name().isEmpty()) return;
    bool exists = false;
    for (const RefInfo &r : m_refs.refs) exists |= r.kind == RefInfo::LocalBranch && r.name == dlg.name();
    if (exists && QMessageBox::question(this, tr("Confirm overwrite"),
                                        tr("Branch '%1' already exists. Overwrite?").arg(dlg.name())) != QMessageBox::Yes)
        return;
    OpResult r = Ops::createBranch(m_repo, dlg.name(), id, exists);
    if (!r.ok) QMessageBox::warning(this, tr("Error creating branch"), r.message);
    rereadRefs();
}

void RepoTab::cherryPick(const Oid &id) {
    if (!m_refs.head.isNull() && m_repo.isAncestor(id, m_refs.head) &&
        QMessageBox::question(this, tr("Confirm cherry-pick"),
                              tr("Commit %1 is already included in branch %2 -- really re-apply it?")
                                  .arg(id.shortHex(8), m_refs.headBranch)) != QMessageBox::Yes)
        return;
    int mainline = 0;
    const CommitInfo *c = m_model->commitAt(m_model->rowOf(id));
    if (c && c->parents.size() > 1) {
        bool ok = false;
        mainline = QInputDialog::getInt(this, tr("Cherry-pick merge"),
                                        tr("The commit is a merge. Parent number to use as mainline:"), 1, 1,
                                        int(c->parents.size()), 1, &ok);
        if (!ok) return;
    }
    emit statusMessage(tr("Cherry-picking..."), 0);
    OpResult r = Ops::cherryPick(m_repo, id, mainline);
    if (r.conflicts)
        QMessageBox::warning(this, tr("Cherry-pick conflicts"),
                             tr("Cherry-pick of %1 resulted in conflicts. Resolve them in the work tree and commit "
                                "with git (note: commit hooks are not run by gitq).")
                                 .arg(id.shortHex(8)));
    reportOp(r.conflicts ? OpResult{true, false, {}, {}} : r, tr("Cherry-pick"));
}

void RepoTab::revertCommit(const Oid &id) {
    if (QMessageBox::question(this, tr("Confirm revert"), tr("Revert commit %1 (%2)?").arg(id.shortHex(8), headlineOf(id))) !=
        QMessageBox::Yes)
        return;
    int mainline = 0;
    const CommitInfo *c = m_model->commitAt(m_model->rowOf(id));
    if (c && c->parents.size() > 1) {
        bool ok = false;
        mainline = QInputDialog::getInt(this, tr("Revert merge"), tr("Parent number to use as mainline:"), 1, 1,
                                        int(c->parents.size()), 1, &ok);
        if (!ok) return;
    }
    OpResult r = Ops::revert(m_repo, id, mainline);
    if (r.conflicts)
        QMessageBox::warning(this, tr("Revert conflicts"),
                             tr("Revert resulted in conflicts. Resolve them in the work tree and commit with git."));
    reportOp(r.conflicts ? OpResult{true, false, {}, {}} : r, tr("Revert"));
}

void RepoTab::resetHere(const Oid &id) {
    ResetDialog dlg(m_refs.headBranch.isEmpty() ? QStringLiteral("HEAD") : m_refs.headBranch, id.shortHex(10), this);
    if (dlg.exec() != QDialog::Accepted) return;
    reportOp(Ops::reset(m_repo, id, dlg.type()), tr("Reset"));
}

void RepoTab::findCommonDescendant(const Oid &id) {
    Oid mark = m_model->marked();
    if (mark.isNull()) return;
    int start = qMin(m_model->rowOf(id), m_model->rowOf(mark));
    for (int r = start; r >= 0; --r) {
        const CommitInfo *c = m_model->commitAt(r);
        if (c->id.isPseudo()) continue;
        if (m_repo.isAncestor(id, c->id) && m_repo.isAncestor(mark, c->id)) {
            selectRow(r);
            m_model->setMarked(c->id);
            return;
        }
    }
    QMessageBox::information(this, tr("Find descendant"), tr("No common descendant found in the view"));
}

void RepoTab::compareWithMarked(const Oid &id) {
    Oid mark = m_model->marked();
    if (mark.isNull()) return;
    // Commits reachable from one side only, compared by patch id.
    auto sideOnly = [&](const Oid &a, const Oid &b) {
        QList<Oid> out;
        git_revwalk *w = nullptr;
        if (git_revwalk_new(&w, m_repo.raw()) < 0) return out;
        RevwalkPtr walk(w);
        git_revwalk_sorting(w, GIT_SORT_TOPOLOGICAL);
        git_revwalk_push(w, a.ptr());
        git_revwalk_hide(w, b.ptr());
        git_oid o;
        int n = 0;
        while (git_revwalk_next(&o, w) == 0 && n++ < 5000) out << Oid(o);
        git_error_clear();
        return out;
    };
    auto patchId = [&](const Oid &c) -> QString {
        CommitPtr cm = m_repo.lookupCommit(c);
        if (!cm || git_commit_parentcount(cm.get()) != 1) return QString();
        git_tree *t = nullptr, *pt = nullptr;
        git_commit *p = nullptr;
        git_commit_tree(&t, cm.get());
        git_commit_parent(&p, cm.get(), 0);
        if (p) git_commit_tree(&pt, p);
        git_diff *d = nullptr;
        QString res;
        if (git_diff_tree_to_tree(&d, m_repo.raw(), pt, t, nullptr) == 0) {
            git_oid pid;
            if (git_diff_patchid(&pid, d, nullptr) == 0) res = Oid(pid).hex();
            git_diff_free(d);
        }
        git_tree_free(t);
        git_tree_free(pt);
        git_commit_free(p);
        git_error_clear();
        return res;
    };
    QList<Oid> mine = sideOnly(id, mark), theirs = sideOnly(mark, id);
    QHash<QString, Oid> theirIds;
    for (const Oid &o : theirs) {
        QString p = patchId(o);
        if (!p.isEmpty()) theirIds.insert(p, o);
    }
    QStringList lines;
    lines << tr("Comparing %1 (this) with %2 (marked)").arg(id.shortHex(8), mark.shortHex(8)) << QString();
    lines << tr("Commits on this side only (%1):").arg(mine.size());
    for (const Oid &o : mine) {
        QString p = patchId(o);
        auto it = theirIds.constFind(p);
        lines << QStringLiteral("  %1 %2%3").arg(o.shortHex(8), headlineOf(o),
                                                p.isEmpty() || it == theirIds.cend()
                                                    ? QString()
                                                    : tr("   [same patch as %1]").arg(it->shortHex(8)));
    }
    lines << QString() << tr("Commits on the marked side only (%1):").arg(theirs.size());
    for (const Oid &o : theirs) lines << QStringLiteral("  %1 %2").arg(o.shortHex(8), headlineOf(o));
    m_rangeDiff = true;
    m_rangeValid = false;   // text-only report: nothing to re-diff when options change
    m_diff->showRangeHeader(lines.join(QLatin1Char('\n')));
}

void RepoTab::copyReference(const Oid &id) {
    const CommitInfo *c = m_model->commitAt(m_model->rowOf(id));
    if (!c) return;
    QString ref = QStringLiteral("%1 (%2, %3)").arg(id.shortHex(7), c->subject,
                                                     QDateTime::fromSecsSinceEpoch(c->author.time).toString(QStringLiteral("yyyy-MM-dd")));
    QApplication::clipboard()->setText(ref);
    if (QApplication::clipboard()->supportsSelection()) QApplication::clipboard()->setText(ref, QClipboard::Selection);
}

void RepoTab::checkoutBranch(const RefInfo &ref) {
    reportOp(Ops::checkoutBranch(m_repo, ref.name), tr("Checkout"));
}

void RepoTab::renameBranch(const RefInfo &ref) {
    bool ok = false;
    QString name = QInputDialog::getText(this, tr("Rename branch"), tr("New name for branch %1:").arg(ref.name),
                                         QLineEdit::Normal, ref.name, &ok);
    if (!ok || name.isEmpty() || name == ref.name) return;
    OpResult r = Ops::renameBranch(m_repo, ref.name, name, false);
    if (!r.ok) QMessageBox::warning(this, tr("Error renaming branch"), r.message);
    if (r.ok && m_branch == ref.fullName) {   // the branch shown: follow it
        m_branch = QStringLiteral("refs/heads/") + name;
        m_branchPicker->setChoice(m_branch);
        emit branchChanged();
    }
    rereadRefs();
}

void RepoTab::removeBranch(const RefInfo &ref) {
    if (ref.name == m_refs.headBranch) {
        QMessageBox::warning(this, tr("Error"), tr("Cannot delete the currently checked-out branch"));
        return;
    }
    bool merged = false;
    for (const RefInfo &other : m_refs.refs)
        if (other.fullName != ref.fullName && other.kind != RefInfo::Tag && m_repo.isAncestor(ref.commit, other.commit))
            merged = true;
    QString q = merged ? tr("Really remove branch %1?").arg(ref.name)
                       : tr("The commits on branch %1 aren't on any other branch.\nReally delete branch %1?").arg(ref.name);
    if (QMessageBox::question(this, tr("Confirm"), q) != QMessageBox::Yes) return;
    OpResult r = Ops::deleteBranch(m_repo, ref.name);
    if (!r.ok) QMessageBox::warning(this, tr("Error removing branch"), r.message);
    rereadRefs();
}

void RepoTab::externalDiff(const QString &id) {
    const QString path = FileDiff::pathOfId(id);
    Oid newId = m_rangeDiff ? m_diffTo : m_selected;
    Oid oldId = m_rangeDiff ? m_diffFrom : Oid();
    if (!m_rangeDiff && stashOf(m_selected)) {
        newId = sideCommit(false, id).value_or(Oid::emptyTreeId());
        oldId = sideCommit(true, id).value_or(Oid());
    } else if (!m_rangeDiff) {
        if (newId.isWorkdir()) oldId = Oid::indexId();
        else if (newId.isIndex()) oldId = m_refs.head;
        else {
            const CommitInfo *c = m_model->commitAt(m_model->rowOf(newId));
            if (c && !c->parents.isEmpty()) oldId = c->parents.first();
        }
    }
    auto dir = std::make_shared<QTemporaryDir>();
    if (!dir->isValid()) return;
    m_tempDirs << dir;
    auto write = [&](const Oid &id, const QString &tag) -> QString {
        if (id.isWorkdir()) return QDir(m_repo.workdir()).filePath(path);
        QString name = dir->filePath(tag + QStringLiteral("-") + QFileInfo(path).fileName());
        QFile f(name);
        if (f.open(QIODevice::WriteOnly)) f.write(oldId.isNull() && tag == QLatin1String("old") ? QByteArray()
                                                                                             : DiffEngine::fileContents(m_repo, id, path));
        return name;
    };
    QString a = write(oldId, QStringLiteral("old")), b = write(newId, QStringLiteral("new"));
    QStringList cmd = QProcess::splitCommand(Settings::instance().extDiffTool);
    if (cmd.isEmpty()) return;
    QString prog = cmd.takeFirst();
    if (!QProcess::startDetached(prog, cmd << a << b))
        QMessageBox::warning(this, tr("External diff"), tr("Could not start %1").arg(prog));
}

std::optional<Oid> RepoTab::sideCommit(bool oldSide, const QString &id) const {
    if (const StashEntry *s = m_rangeDiff ? nullptr : stashOf(m_selected)) {
        const FileDiff *f = shownFile(id);
        if (!f) return std::nullopt;
        if (f->section == DiffEngine::kStagedSection) return oldSide ? s->base : s->indexCommit;
        if (f->status == QLatin1Char('?')) {   // untracked: only in the untracked files' commit
            if (oldSide || s->untracked.isNull()) return std::nullopt;
            return s->untracked;
        }
        return oldSide ? s->indexCommit : s->id;
    }
    if (!oldSide) return m_selected;
    const CommitInfo *c = m_model->commitAt(m_model->rowOf(m_selected));
    if (!c || c->parents.isEmpty()) return std::nullopt;
    return c->parents.first();
}

void RepoTab::blame(const QString &id, bool oldSide, int line) {
    const QString path = FileDiff::pathOfId(id);
    std::optional<Oid> at = sideCommit(oldSide, id);
    if (!at) return;
    QString repoPath = m_repoPath, file = path;
    Oid commit = *at;
    SubmoduleLocation loc;
    const bool inSubmodule = DiffEngine::locateInSubmodule(m_repo, commit, path, &loc) && !loc.path.isEmpty();
    if (inSubmodule) {
        repoPath = loc.repoPath;
        file = loc.path;
        commit = loc.commit;   // work tree: blame its HEAD (null), like the superproject's
    }
    auto *w = new BlameWindow(repoPath, file, commit, line, this);
    connect(w, &BlameWindow::commitActivated, this, [this, inSubmodule, repoPath](const Oid &id) {
        if (inSubmodule) {
            emit openRepositoryRequested(repoPath, id, {}, 0);
            return;
        }
        if (!selectCommit(id)) emit statusMessage(tr("Commit %1 is not in the current view").arg(id.shortHex(10)), 5000);
        emit raiseRequested();
    });
    w->show();
}

bool RepoTab::canOpenSubmodule(const QString &path) const {
    if (const SubmoduleChange *s = m_lastDiff.submoduleFor(path); s && !s->repoPath.isEmpty()) return true;
    SubmoduleLocation loc;
    return m_hasSelection && DiffEngine::locateInSubmodule(m_repo, m_selected, path, &loc);
}

void RepoTab::openSubmodule(const QString &path, const Oid &commit) {
    QString repoPath;
    Oid at = commit;
    if (const SubmoduleChange *s = m_lastDiff.submoduleFor(path); s && !s->repoPath.isEmpty()) {
        repoPath = s->repoPath;
        if (at.isNull()) at = s->newId.isNull() ? s->oldId : s->newId;
        if (s->newIsWorkdir && commit.isNull()) at = Oid();   // the submodule's own local changes
    } else if (SubmoduleLocation loc; m_hasSelection && DiffEngine::locateInSubmodule(m_repo, m_selected, path, &loc)) {
        repoPath = loc.repoPath;
        if (at.isNull()) at = loc.commit;
    }
    if (repoPath.isEmpty()) {
        emit statusMessage(tr("The submodule's repository is not available (not checked out)"), 5000);
        return;
    }
    emit openRepositoryRequested(repoPath, at, {}, 0);
}

void RepoTab::showLineOrigin(const DiffLineInfo &info) {
    const bool old = info.kind == QLatin1Char('-');
    std::optional<Oid> side = sideCommit(old, info.path);
    if (!side) return;
    Oid at = *side;
    QString path = FileDiff::pathOfId(info.path);
    const int line = old ? info.oldLine : info.newLine;
    if (line <= 0) return;
    SubmoduleLocation loc;
    const bool inSubmodule = DiffEngine::locateInSubmodule(m_repo, at, path, &loc) && !loc.path.isEmpty();
    BlameResult b;
    if (inSubmodule) {
        try {
            b = Blame::blameFile(Repository::open(loc.repoPath), loc.path, loc.commit);
        } catch (const GitError &e) {
            b.error = e.message();
        }
    } else {
        b = Blame::blameFile(m_repo, path, at);
    }
    if (line > b.lines.size()) {
        QMessageBox::warning(this, tr("Error"), b.error.isEmpty() ? tr("Couldn't find the origin of this line") : b.error);
        return;
    }
    const BlameLine &bl = b.lines[line - 1];
    if (inSubmodule) {
        emit openRepositoryRequested(loc.repoPath, bl.commit, bl.origPath, bl.origLine);
        return;
    }
    if (m_model->rowOf(bl.commit) >= 0) {
        revealCommit(bl.commit, bl.origPath, bl.origLine);
    } else {
        QMessageBox::information(this, tr("Line origin"),
                                 tr("Line originates in commit %1 (%2), which is not in the current view.")
                                     .arg(bl.commit.shortHex(10), bl.summary));
    }
}

void RepoTab::showReflog(const QString &ref) {
    if (!m_reflogWindow) {
        m_reflogWindow = new ReflogWindow(m_repoPath, m_refs, this);
        connect(m_reflogWindow, &ReflogWindow::showCommitRequested, this, [this](const Oid &id, const QString &label) {
            showFromReflog(id, label);
            emit raiseRequested();
        });
        connect(m_reflogWindow, &ReflogWindow::diffRequested, this,
                [this](const Oid &from, const Oid &to, const QString &header) {
                    showRangeDiff(from, to, header);
                    emit raiseRequested();
                });
        connect(m_reflogWindow, &ReflogWindow::createBranchRequested, this, &RepoTab::createBranch);
        connect(m_reflogWindow, &ReflogWindow::resetRequested, this, &RepoTab::resetHere);
        connect(m_reflogWindow, &ReflogWindow::checkoutRequested, this,
                [this](const Oid &id) { reportOp(Ops::checkoutCommit(m_repo, id), tr("Checkout")); });
        connect(m_reflogWindow, &ReflogWindow::compareRequested, this, &RepoTab::compareVersions);
    }
    m_reflogWindow->showRef(ref);
    m_reflogWindow->show();
    m_reflogWindow->raise();
    m_reflogWindow->activateWindow();
}

ReflogWindow *RepoTab::reflogWindow() const { return m_reflogWindow; }

void RepoTab::compareVersions(const QString &ref, const Oid &oldTip, const QString &oldLabel) {
    if (!m_rangeDiffWindow) {
        m_rangeDiffWindow = new RangeDiffWindow(m_repoPath, m_refs, this);
        connect(m_rangeDiffWindow, &RangeDiffWindow::commitActivated, this, [this](const Oid &id, const QString &label) {
            showFromReflog(id, label);
            emit raiseRequested();
        });
    }
    m_rangeDiffWindow->setRefs(m_refs);
    m_rangeDiffWindow->compare(ref, oldTip, oldLabel);
    m_rangeDiffWindow->show();
    m_rangeDiffWindow->raise();
    m_rangeDiffWindow->activateWindow();
}

RangeDiffWindow *RepoTab::rangeDiffWindow() const { return m_rangeDiffWindow; }

void RepoTab::reviewBranch(const QString &refIn) {
    // By default the branch the list shows, else the one checked out.
    QString ref = refIn;
    if (ref.isEmpty()) {
        if (m_branch.startsWith(QLatin1String("refs/heads/")) || m_branch.startsWith(QLatin1String("refs/remotes/")))
            ref = m_branch;
        else if (!m_refs.headBranch.isEmpty())
            ref = QStringLiteral("refs/heads/") + m_refs.headBranch;
        else
            ref = QStringLiteral("HEAD");
    }
    if (!m_reviewWindow) m_reviewWindow = new ReviewWindow(m_repoPath, m_refs, this);
    m_reviewWindow->setRefs(m_refs);
    m_reviewWindow->review(ref);
    m_reviewWindow->show();
    m_reviewWindow->raise();
    m_reviewWindow->activateWindow();
}

ReviewWindow *RepoTab::reviewWindow() const { return m_reviewWindow; }

void RepoTab::showFromReflog(const Oid &id, const QString &label) {
    if (m_model->rowOf(id) >= 0) {
        revealCommit(id);
        return;
    }
    // Not in the view (a lost commit, or one of another branch): the list shows it too.
    bool known = false;
    for (const ExtraTip &t : std::as_const(m_extraTips)) known |= t.id == id;
    if (!known) m_extraTips.append({id, label});
    m_revealId = id;
    startLoad(false);
}

bool RepoTab::showingStashes() const { return m_branch == BranchPicker::stashesSpec(); }

const StashEntry *RepoTab::stashOf(const Oid &id) const {
    if (!showingStashes()) return nullptr;
    for (const StashEntry &e : m_stashes)
        if (e.id == id) return &e;
    return nullptr;
}

QList<DiffView::Link> RepoTab::parentLinks(const CommitInfo &c) {
    QList<DiffView::Link> out;
    if (const StashEntry *s = stashOf(c.id)) {
        if (!s->base.isNull()) out.append({s->base, headlineOf(s->base)});
        return out;
    }
    for (const Oid &p : c.parents) out.append({p, headlineOf(p)});
    return out;
}

void RepoTab::followCommitLink(const Oid &id) {
    if (selectCommit(id)) return;
    if (showingStashes()) {
        // A stash's base: among the commits.
        leaveStashes();
        revealCommit(id);
        return;
    }
    emit statusMessage(tr("Commit %1 is not in the current view").arg(id.shortHex(10)), 5000);
}

void RepoTab::leaveStashes() {
    if (!showingStashes()) return;
    QString spec = m_branchBeforeStashes;
    if (spec.startsWith(QLatin1String("refs/")) &&
        std::none_of(m_refs.refs.cbegin(), m_refs.refs.cend(), [&](const RefInfo &r) { return r.fullName == spec; }))
        spec.clear();
    m_branchBeforeStashes.clear();
    chooseBranch(spec);
}

void RepoTab::stashMenu(const StashEntry &s, const QPoint &pos) {
    QMenu menu(this);
    const QString name = s.selector();
    const Oid id = s.id, base = s.base;
    menu.addAction(tr("Copy stash name"), this, [name] { QApplication::clipboard()->setText(name); });
    menu.addAction(tr("Copy commit ID"), this, [id] { QApplication::clipboard()->setText(id.hex()); });
    menu.addSeparator();
    QAction *a = menu.addAction(tr("Show base commit"), this, [this, base] {
        leaveStashes();
        revealCommit(base);
    });
    a->setToolTip(tr("Show the commit the stash was made on among the commits"));
    a->setEnabled(!base.isNull());
    menu.exec(pos);
}

const FileDiff *RepoTab::shownFile(const QString &id) const {
    for (const FileDiff &f : m_lastDiff.files)
        if (f.id() == id) return &f;
    return nullptr;
}

void RepoTab::showRefsDialog() {
    auto *dlg = new RefsDialog(m_refs.refs, this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    connect(dlg, &RefsDialog::refChosen, this, [this](const Oid &id) {
        if (!selectCommit(id)) emit statusMessage(tr("That commit is not in the current view"), 5000);
    });
    dlg->show();
}

void RepoTab::applySettings() {
    const Settings &st = Settings::instance();
    m_list->setFont(st.mainFont);
    m_diff->applyFonts();
    if (m_commitPane) m_commitPane->applyFonts();
    m_model->setDateFormat(st.dateFormat);
    m_model->setRelativeDates(st.relativeDates);
    m_model->setRefs(modelRefs(), st.hideRemotes);
    QPalette pal = m_list->palette();
    pal.setColor(QPalette::Base, st.bgColor);
    pal.setColor(QPalette::Text, st.fgColor);
    m_list->setPalette(pal);
    // Multi-line rows show author and date under the headline: drop those columns and the header
    // (QHeaderView keeps the hidden sections' sizes for switching back). Applied every time, as a
    // header state restored from the settings may come from the other mode.
    const bool multi = st.commitListMultiline;
    m_list->header()->setSectionHidden(CommitModel::AuthorColumn, multi);
    m_list->header()->setSectionHidden(CommitModel::DateColumn, multi);
    m_list->header()->setVisible(!multi);
    if (m_delegate->multiline() != multi) {
        m_delegate->setMultiline(multi);
        m_list->doItemsLayout();   // row height changed
        if (m_list->currentIndex().isValid()) m_list->scrollTo(m_list->currentIndex(), QAbstractItemView::PositionAtCenter);
    }
    m_list->viewport()->update();
}

void RepoTab::settingsChanged(bool reload) {
    applySettings();
    if (reload) {
        if (m_activated) startLoad(true);
    } else if (m_hasSelection) {
        showCommit(m_selected);
    }
}

} // namespace gitq
