#include "ui/ReviewWindow.h"

#include "Settings.h"
#include "git/RangeDiff.h"
#include "model/FileListModel.h"
#include "ui/DiffView.h"
#include "ui/FileListDelegate.h"

#include <QCheckBox>
#include <QComboBox>
#include <QEvent>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QSplitter>
#include <QTreeView>
#include <QVBoxLayout>
#include <QtConcurrent>

namespace gitq {

namespace {
constexpr int kMaxCommits = 500;   // listed in the header
constexpr int kShownCommits = 15;
} // namespace

ReviewWindow::ReviewWindow(const QString &repoPath, const RefSet &refs, QWidget *parent)
    : QWidget(parent, Qt::Window), m_repoPath(repoPath), m_refs(refs) {
    setObjectName(QStringLiteral("reviewWindow"));
    setAttribute(Qt::WA_DeleteOnClose);
    resize(1200, 850);
    try {
        m_repo = Repository::open(repoPath);
    } catch (const GitError &e) {
        m_error = e.message();
    }

    auto *bar = new QHBoxLayout;
    bar->addWidget(new QLabel(tr("Review")));
    m_topicLabel = new QLabel;
    m_topicLabel->setObjectName(QStringLiteral("reviewTopic"));
    QFont bold = m_topicLabel->font();
    bold.setBold(true);
    m_topicLabel->setFont(bold);
    m_topicLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    bar->addWidget(m_topicLabel);
    bar->addWidget(new QLabel(tr("against")));
    m_baseCombo = new QComboBox;
    m_baseCombo->setObjectName(QStringLiteral("reviewBase"));
    m_baseCombo->setMinimumContentsLength(20);
    m_baseCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_baseCombo->setToolTip(tr("The branch the reviewed one is based on: the review shows the changes since the two "
                               "parted (from their merge base)"));
    bar->addWidget(m_baseCombo);
    bar->addStretch(1);
    m_hideViewed = new QCheckBox(tr("Hide viewed files"));
    m_hideViewed->setObjectName(QStringLiteral("reviewHideViewed"));
    m_hideViewed->setToolTip(tr("Leave the files you have viewed out of the diff (choosing one in the list shows it)"));
    bar->addWidget(m_hideViewed);
    m_sideBySide = new QCheckBox(tr("Side by side"));
    m_sideBySide->setObjectName(QStringLiteral("reviewSideBySide"));
    m_sideBySide->setChecked(Settings::instance().sideBySide);
    bar->addWidget(m_sideBySide);
    m_nextButton = new QPushButton(tr("Next unviewed"));
    m_nextButton->setObjectName(QStringLiteral("reviewNext"));
    m_nextButton->setToolTip(tr("Go to the next file you haven't viewed (N)"));
    m_nextButton->setShortcut(QKeySequence(Qt::Key_N));
    bar->addWidget(m_nextButton);

    // The file list, the progress above it.
    auto *filesPane = new QWidget;
    auto *fl = new QVBoxLayout(filesPane);
    fl->setContentsMargins(0, 0, 0, 0);
    fl->setSpacing(4);
    m_progressLabel = new QLabel;
    m_progressLabel->setWordWrap(true);
    m_progressLabel->setObjectName(QStringLiteral("reviewProgress"));
    fl->addWidget(m_progressLabel);
    m_progress = new QProgressBar;
    m_progress->setObjectName(QStringLiteral("reviewProgressBar"));
    m_progress->setTextVisible(false);
    m_progress->setFixedHeight(6);
    fl->addWidget(m_progress);
    m_fileView = new QTreeView;
    m_fileView->setObjectName(QStringLiteral("reviewFiles"));
    m_fileModel = new FileListModel(this);
    m_fileModel->setReviewing(true);
    m_fileView->setModel(m_fileModel);
    m_fileDelegate = new FileListDelegate(m_fileView);
    m_fileView->setItemDelegate(m_fileDelegate);
    m_fileView->setHeaderHidden(true);
    m_fileView->setRootIsDecorated(false);
    m_fileView->setUniformRowHeights(true);
    m_fileView->setMouseTracking(true);
    m_fileView->setFont(Settings::instance().mainFont);
    m_fileView->installEventFilter(this);
    fl->addWidget(m_fileView, 1);

    m_diff = new DiffView;
    m_diff->setObjectName(QStringLiteral("reviewDiff"));
    m_diff->setVersionsReader([this](const DiffResult &d, const FileDiff &f, QStringList *oldLines, QStringList *newLines) {
        return m_repo.isValid() && DiffEngine::fileVersions(m_repo, d, f, oldLines, newLines);
    });

    auto *split = new QSplitter(Qt::Horizontal);
    split->addWidget(filesPane);
    split->addWidget(m_diff);
    split->setStretchFactor(0, 1);
    split->setStretchFactor(1, 3);
    split->setSizes({300, 900});
    split->setChildrenCollapsible(false);

    auto *l = new QVBoxLayout(this);
    l->addLayout(bar);
    l->addWidget(split, 1);

    connect(m_baseCombo, &QComboBox::currentIndexChanged, this, [this](int i) {
        if (m_filling || i < 0) return;
        m_state.base = m_baseCombo->itemData(i).toString();
        save();
        recompute();
    });
    connect(m_hideViewed, &QCheckBox::toggled, this, [this] {
        m_shownExtra.clear();
        showDiff();
    });
    connect(m_sideBySide, &QCheckBox::toggled, this, &ReviewWindow::showDiff);
    connect(m_nextButton, &QPushButton::clicked, this, &ReviewWindow::nextUnviewed);
    connect(m_fileDelegate, &FileListDelegate::viewedClicked, this, [this](const QModelIndex &idx) {
        const QString path = idx.data(FileListModel::PathRole).toString();
        if (!path.isEmpty()) setViewed(path, viewState(path) != DiffView::Viewed);
    });
    connect(m_diff, &DiffView::viewedToggled, this, &ReviewWindow::setViewed);
    connect(m_fileView->selectionModel(), &QItemSelectionModel::currentChanged, this, [this](const QModelIndex &idx) {
        if (m_filling || m_syncing) return;
        const QString path = idx.data(FileListModel::PathRole).toString();
        if (path.isEmpty()) return;
        if (!m_diff->files().contains(path)) {
            // Hidden as viewed: shown for as long as it is the one chosen.
            m_shownExtra = path;
            showDiff();
        }
        QScopedValueRollback syncing(m_syncing, true);
        m_diff->scrollToFile(path);
    });
    connect(m_diff, &DiffView::fileAtTopChanged, this, [this](const QString &path) {
        if (m_filling || m_syncing || path.isEmpty()) return;
        QScopedValueRollback syncing(m_syncing, true);
        selectInList(path);
    });
    connect(&m_watcher, &QFutureWatcher<Job>::finished, this, &ReviewWindow::onComputed);
}

ReviewWindow::~ReviewWindow() = default;

QString ReviewWindow::shortName(const QString &ref) {
    if (ref.startsWith(QLatin1String("refs/heads/"))) return ref.mid(11);
    if (ref.startsWith(QLatin1String("refs/remotes/"))) return ref.mid(13);
    return ref;
}

Oid ReviewWindow::tipOf(const RefSet &refs, const QString &ref) const {
    if (ref == QLatin1String("HEAD")) return refs.head;
    for (const RefInfo &r : refs.refs)
        if (r.fullName == ref) return r.commit;
    return {};
}

void ReviewWindow::review(const QString &topicIn, const QString &base) {
    QString topic = topicIn;
    if (topic == QLatin1String("HEAD") && !m_refs.headBranch.isEmpty()) topic = QStringLiteral("refs/heads/") + m_refs.headBranch;
    if (topic != m_topic) {
        m_topic = topic;
        m_state = m_repo.isValid() ? Reviews::load(m_repo, topic) : ReviewState();
        m_shownExtra.clear();
        m_files.clear();
        m_fileModel->setEntries({}, false);
    }
    const bool known = !m_state.base.isEmpty() && !tipOf(m_refs, m_state.base).isNull();
    if (!base.isEmpty() && base != m_state.base) {
        m_state.base = base;
        save();
    } else if (!known && m_repo.isValid()) {
        m_state.base = Reviews::defaultBase(m_repo, m_refs, m_topic);   // not saved until marks are
    }
    setWindowTitle(tr("Review %1").arg(shortName(m_topic)));
    m_topicLabel->setText(shortName(m_topic));
    fillBaseCombo();
    recompute();
}

void ReviewWindow::setRefs(const RefSet &refs) {
    const bool moved = tipOf(refs, m_topic) != tipOf(m_refs, m_topic) || tipOf(refs, m_state.base) != tipOf(m_refs, m_state.base);
    m_refs = refs;
    fillBaseCombo();
    if (moved && !m_topic.isEmpty()) recompute();
}

void ReviewWindow::fillBaseCombo() {
    QScopedValueRollback filling(m_filling, true);
    m_baseCombo->clear();
    for (const bool remote : {false, true})
        for (const RefInfo &r : std::as_const(m_refs.refs))
            if (r.kind == (remote ? RefInfo::RemoteBranch : RefInfo::LocalBranch) && r.fullName != m_topic &&
                !r.fullName.endsWith(QLatin1String("/HEAD")))
                m_baseCombo->addItem(r.name, r.fullName);
    int i = m_baseCombo->findData(m_state.base);
    if (i < 0) {
        m_baseCombo->insertItem(0, m_state.base.isEmpty() ? tr("(choose a branch)") : shortName(m_state.base), m_state.base);
        i = 0;
    }
    m_baseCombo->setCurrentIndex(i);
}

void ReviewWindow::recompute() {
    const quint64 seq = ++m_seq;
    const QString path = m_repoPath, topic = m_topic, base = m_state.base;
    const Oid topicTip = tipOf(m_refs, topic), baseTip = tipOf(m_refs, base);
    DiffOptions shown;
    shown.context = Settings::instance().diffContext;
    shown.images = true;
    shown.markdown = true;
    m_diff->showRangeHeader(tr("Reading the changes of %1...").arg(shortName(topic)));
    m_watcher.setFuture(QtConcurrent::run([=] {
        Job job;
        job.seq = seq;
        job.topicTip = topicTip;
        job.baseTip = baseTip;
        if (topicTip.isNull()) {
            job.error = tr("%1 no longer exists.").arg(shortName(topic));
            return job;
        }
        if (base.isEmpty()) {
            job.error = tr("Choose the branch %1 is based on.").arg(shortName(topic));
            return job;
        }
        if (baseTip.isNull()) {
            job.error = tr("%1 no longer exists: choose the branch %2 is based on.").arg(shortName(base), shortName(topic));
            return job;
        }
        try {
            Repository repo = Repository::open(path);
            job.mergeBase = repo.mergeBase(baseTip, topicTip);
            if (job.mergeBase.isNull()) {
                job.error = tr("%1 and %2 have no history in common.").arg(shortName(topic), shortName(base));
                return job;
            }
            const QList<RangeDiffCommit> series = RangeDiffs::series(repo, topicTip, {baseTip}, kMaxCommits, &job.truncated);
            for (auto it = series.crbegin(); it != series.crend(); ++it) job.commits.append({it->id, it->subject});
            job.diff = DiffEngine::diffBetween(repo, job.mergeBase, topicTip, shown);
            // The fingerprints with options of their own, so that they don't depend on how the diff is shown.
            DiffOptions plain = shown;
            plain.images = false;
            plain.markdown = false;
            const DiffOptions fo = Reviews::fingerprintOptions();
            const DiffResult canon = plain == fo ? job.diff : DiffEngine::diffBetween(repo, job.mergeBase, topicTip, fo);
            for (const FileDiff &f : canon.files) job.fingerprints.insert(f.path(), Reviews::fingerprint(f));
        } catch (const GitError &e) {
            job.error = e.message();
        }
        return job;
    }));
}

void ReviewWindow::onComputed() {
    Job job = m_watcher.result();
    if (job.seq != m_seq) return;   // another one was started
    m_error = job.error;
    m_topicTip = job.topicTip;
    m_baseTip = job.baseTip;
    m_mergeBase = job.mergeBase;
    m_commits = job.commits;
    m_truncated = job.truncated;
    m_diffResult = job.diff;
    m_fingerprints = job.fingerprints;
    m_files.clear();
    QList<FileListModel::Entry> entries;
    for (const FileDiff &f : std::as_const(m_diffResult.files)) {
        m_files << f.path();
        FileListModel::Entry e;
        e.path = f.path();
        e.status = f.status;
        e.binary = f.binary;
        f.countChanges(&e.added, &e.removed);
        entries << e;
    }
    {
        QScopedValueRollback filling(m_filling, true);
        const QString current = m_fileView->currentIndex().data(FileListModel::PathRole).toString();
        m_fileModel->setEntries(entries, false);
        if (const QModelIndex idx = m_fileModel->indexOfPath(current); idx.isValid()) m_fileView->setCurrentIndex(idx);
    }
    if (!m_files.contains(m_shownExtra)) m_shownExtra.clear();
    updateViewed();
    showDiff();
}

int ReviewWindow::viewState(const QString &path) const {
    const auto it = m_state.viewed.constFind(path);
    if (it == m_state.viewed.cend()) return DiffView::NotViewed;
    return it.value() == m_fingerprints.value(path) ? DiffView::Viewed : DiffView::ChangedSinceViewed;
}

QHash<QString, int> ReviewWindow::viewStates() const {
    QHash<QString, int> out;
    for (const QString &f : m_files) out.insert(f, viewState(f));
    return out;
}

int ReviewWindow::viewedCount() const {
    int n = 0;
    for (const QString &f : m_files) n += viewState(f) == DiffView::Viewed;
    return n;
}

void ReviewWindow::updateViewed() {
    const QHash<QString, int> states = viewStates();
    m_fileModel->setViewed(states);
    m_diff->setViewedFiles(states);
    const int n = int(m_files.size()), viewed = viewedCount();
    int changed = 0;
    for (int s : states) changed += s == DiffView::ChangedSinceViewed;
    QString text;
    if (n == 0) text = m_error.isEmpty() ? tr("No files changed") : QString();
    else if (n == 1) text = viewed ? tr("The file viewed") : tr("0 of 1 file viewed");
    else if (viewed == n) text = tr("All %1 files viewed").arg(n);
    else text = tr("%1 of %2 files viewed").arg(viewed).arg(n);
    if (changed) text += tr(", %1 changed since viewed").arg(changed);
    if (!m_saveError.isEmpty()) text += QStringLiteral("\n") + m_saveError;
    m_progressLabel->setText(text);
    m_progress->setRange(0, qMax(1, n));
    m_progress->setValue(n ? viewed : 0);
    m_nextButton->setEnabled(viewed < n);
}

QString ReviewWindow::headerText() const {
    if (!m_error.isEmpty()) return m_error;
    QStringList text;
    text << tr("Review of %1 against %2").arg(shortName(m_topic), shortName(m_state.base));
    const int n = int(m_commits.size());
    QString counts = m_truncated ? tr("more than %1 commits").arg(n) : n == 1 ? tr("1 commit") : tr("%1 commits").arg(n);
    counts += QStringLiteral(" · ") + (m_files.size() == 1 ? tr("1 file changed") : tr("%1 files changed").arg(m_files.size()));
    text << tr("Changes since the merge base %1: %2").arg(m_mergeBase.shortHex(10), counts);
    for (int i = 0; i < qMin(n, kShownCommits); ++i)
        text << QStringLiteral("  %1  %2").arg(m_commits[i].first.shortHex(10), m_commits[i].second);
    if (n > kShownCommits) text << tr("  and %1 more").arg(n - kShownCommits);
    if (m_files.isEmpty()) text << tr("%1 makes no changes to %2.").arg(shortName(m_topic), shortName(m_state.base));
    return text.join(QLatin1Char('\n'));
}

void ReviewWindow::showDiff() {
    // Back to the same file, or the next one still shown.
    const QString top = m_diff->fileAtTop();
    DiffResult shown = m_diffResult;
    if (m_hideViewed->isChecked())
        shown.files.removeIf([this](const FileDiff &f) { return viewState(f.path()) == DiffView::Viewed && f.path() != m_shownExtra; });
    QScopedValueRollback syncing(m_syncing, true);
    m_diff->setSideBySide(m_sideBySide->isChecked());
    m_diff->setMarkMoved(Settings::instance().markMoved);
    m_diff->setViewedFiles(viewStates());
    m_diff->showRangeHeader(headerText());
    if (m_error.isEmpty()) m_diff->appendDiff(shown);
    if (top.isEmpty()) return;
    const QStringList present = m_diff->files();
    for (qsizetype i = m_files.indexOf(top); i >= 0 && i < m_files.size(); ++i)
        if (present.contains(m_files[i])) {
            m_diff->scrollToFile(m_files[i]);
            return;
        }
}

void ReviewWindow::selectInList(const QString &path) {
    const QModelIndex idx = m_fileModel->indexOfPath(path);
    if (!idx.isValid()) return;
    m_fileView->setCurrentIndex(idx);
    m_fileView->scrollTo(idx);
}

void ReviewWindow::save() {
    if (!m_repo.isValid() || m_topic.isEmpty()) return;
    m_saveError.clear();
    if (!Reviews::save(m_repo, m_topic, m_state, &m_saveError)) updateViewed();
}

void ReviewWindow::setViewed(const QString &path, bool viewed) {
    if (!m_fingerprints.contains(path)) return;
    if (viewed) m_state.viewed.insert(path, m_fingerprints.value(path));
    else m_state.viewed.remove(path);
    save();
    updateViewed();
    if (m_hideViewed->isChecked()) {
        if (!viewed) m_shownExtra.clear();
        showDiff();
    }
}

void ReviewWindow::nextUnviewed() {
    if (m_files.isEmpty()) return;
    QString current = m_fileView->currentIndex().data(FileListModel::PathRole).toString();
    if (current.isEmpty()) current = m_diff->fileAtTop();
    const qsizetype from = m_files.indexOf(current);
    for (qsizetype k = 1; k <= m_files.size(); ++k) {
        const QString &f = m_files[(from + k + m_files.size()) % m_files.size()];
        if (viewState(f) == DiffView::Viewed) continue;
        selectInList(f);   // the diff follows
        m_diff->scrollToFile(f);
        return;
    }
}

bool ReviewWindow::eventFilter(QObject *o, QEvent *e) {
    // Space in the file list checks or unchecks the current file.
    if (o == m_fileView && e->type() == QEvent::KeyPress && static_cast<QKeyEvent *>(e)->key() == Qt::Key_Space) {
        const QString path = m_fileView->currentIndex().data(FileListModel::PathRole).toString();
        if (!path.isEmpty()) setViewed(path, viewState(path) != DiffView::Viewed);
        return true;
    }
    return QWidget::eventFilter(o, e);
}

} // namespace gitq
