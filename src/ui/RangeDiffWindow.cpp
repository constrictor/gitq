#include "ui/RangeDiffWindow.h"

#include "Settings.h"
#include "git/Reflog.h"
#include "model/CommitModel.h"
#include "ui/DiffView.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDateTime>
#include <QGridLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMenu>
#include <QScopedValueRollback>
#include <QSet>
#include <QSplitter>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QtConcurrent>

namespace gitq {

namespace {
enum Column { OldColumn, MarkColumn, NewColumn, SubjectColumn, ColumnCount };
constexpr int PairRole = Qt::UserRole;   // index into RangeDiff::pairs
constexpr int kMaxCommits = 200;         // per version
constexpr int kMaxVersions = 60;         // earlier versions offered

QChar markOf(RangeDiffPair::Kind k) {
    switch (k) {
    case RangeDiffPair::Same: return QLatin1Char('=');
    case RangeDiffPair::Changed: return QLatin1Char('!');
    case RangeDiffPair::Removed: return QLatin1Char('<');
    case RangeDiffPair::Added: return QLatin1Char('>');
    }
    return QLatin1Char('?');
}
} // namespace

RangeDiffWindow::RangeDiffWindow(const QString &repoPath, const RefSet &refs, QWidget *parent)
    : QWidget(parent, Qt::Window), m_repoPath(repoPath), m_refs(refs) {
    setObjectName(QStringLiteral("rangeDiffWindow"));
    setAttribute(Qt::WA_DeleteOnClose);
    resize(1100, 850);

    auto *controls = new QGridLayout;
    controls->addWidget(new QLabel(tr("Old version")), 0, 0);
    m_oldCombo = new QComboBox;
    m_oldCombo->setObjectName(QStringLiteral("rangeDiffOld"));
    m_oldCombo->setMinimumContentsLength(30);
    m_oldCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_oldCombo->setToolTip(tr("An earlier position of the branch (from its reflog), or its upstream"));
    controls->addWidget(m_oldCombo, 0, 1);
    m_newLabel = new QLabel;
    m_newLabel->setObjectName(QStringLiteral("rangeDiffNew"));
    m_newLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    controls->addWidget(m_newLabel, 0, 2, 1, 2);
    controls->addWidget(new QLabel(tr("Leave out")), 1, 0);
    m_baseCombo = new QComboBox;
    m_baseCombo->setObjectName(QStringLiteral("rangeDiffBase"));
    m_baseCombo->setMinimumContentsLength(20);
    m_baseCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_baseCombo->setToolTip(tr("The history the versions are based on, which is not compared: what the chosen "
                               "branch contains. Automatic leaves out the branches that contain neither version."));
    controls->addWidget(m_baseCombo, 1, 1);
    m_sideBySide = new QCheckBox(tr("Side by side"));
    m_sideBySide->setObjectName(QStringLiteral("rangeDiffSideBySide"));
    m_sideBySide->setToolTip(tr("The old patch on the left, the new one on the right"));
    controls->addWidget(m_sideBySide, 1, 3, Qt::AlignRight);
    controls->setColumnStretch(1, 1);
    controls->setColumnStretch(2, 1);

    m_pairs = new QTreeWidget;
    m_pairs->setObjectName(QStringLiteral("rangeDiffPairs"));
    m_pairs->setColumnCount(ColumnCount);
    m_pairs->setHeaderLabels({tr("Old"), QString(), tr("New"), tr("Subject")});
    m_pairs->setRootIsDecorated(false);
    m_pairs->setUniformRowHeights(true);
    m_pairs->setAllColumnsShowFocus(true);
    m_pairs->setSelectionMode(QAbstractItemView::SingleSelection);
    m_pairs->setContextMenuPolicy(Qt::CustomContextMenu);
    m_pairs->setFont(Settings::instance().mainFont);
    m_pairs->header()->setStretchLastSection(true);

    m_diff = new DiffView;
    m_diff->setObjectName(QStringLiteral("rangeDiffView"));
    m_diff->setLineNumbers(false);

    auto *split = new QSplitter(Qt::Vertical);
    split->addWidget(m_pairs);
    split->addWidget(m_diff);
    split->setStretchFactor(0, 1);
    split->setStretchFactor(1, 3);
    split->setChildrenCollapsible(false);

    auto *l = new QVBoxLayout(this);
    l->addLayout(controls);
    l->addWidget(split, 1);

    connect(m_oldCombo, &QComboBox::currentIndexChanged, this, [this](int i) {
        if (m_filling || i < 0 || i >= m_versions.size()) return;
        m_oldTip = m_versions[i].id;
        m_oldLabel = m_versions[i].label;
        recompute();
    });
    connect(m_baseCombo, &QComboBox::currentIndexChanged, this, [this](int i) {
        if (m_filling || i < 0) return;
        m_base = m_baseCombo->itemData(i).toString();
        recompute();
    });
    connect(m_sideBySide, &QCheckBox::toggled, this, &RangeDiffWindow::showDiff);
    connect(m_pairs, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem *it) {
        if (m_filling || m_syncing || !it) return;
        const int k = it->data(OldColumn, PairRole).toInt();
        if (k < 0 || k >= m_result.pairs.size() || m_result.pairs[k].key.isEmpty()) return;
        m_syncing = true;
        m_diff->scrollToFile(m_result.pairs[k].key);
        m_syncing = false;
    });
    connect(m_diff, &DiffView::fileAtTopChanged, this, [this](const QString &key) {
        if (m_filling || m_syncing || key.isEmpty()) return;
        for (int r = 0; r < m_pairs->topLevelItemCount(); ++r) {
            QTreeWidgetItem *it = m_pairs->topLevelItem(r);
            const int k = it->data(OldColumn, PairRole).toInt();
            if (k >= 0 && k < m_result.pairs.size() && m_result.pairs[k].key == key) {
                m_syncing = true;
                m_pairs->setCurrentItem(it);
                m_pairs->scrollToItem(it);
                m_syncing = false;
                return;
            }
        }
    });
    connect(m_pairs, &QTreeWidget::itemActivated, this, [this](QTreeWidgetItem *it) {
        const int k = it ? it->data(OldColumn, PairRole).toInt() : -1;
        if (k >= 0 && k < m_result.pairs.size()) activatePair(m_result.pairs[k].newIndex < 0);
    });
    connect(m_pairs, &QWidget::customContextMenuRequested, this, &RangeDiffWindow::pairMenu);
    connect(&m_watcher, &QFutureWatcher<Job>::finished, this, &RangeDiffWindow::onComputed);
}

RangeDiffWindow::~RangeDiffWindow() {
    if (m_cancel) m_cancel->store(true);
}

QString RangeDiffWindow::refShort() const { return Reflogs::shortName(m_ref); }

Oid RangeDiffWindow::tipOf(const RefSet &refs) const {
    if (m_ref == QLatin1String("HEAD")) return refs.head;
    for (const RefInfo &r : refs.refs)
        if (r.fullName == m_ref) return r.commit;
    return {};
}

void RangeDiffWindow::compare(const QString &ref, const Oid &oldTip, const QString &oldLabel) {
    if (ref != m_ref) m_base.clear();
    m_ref = ref;
    m_oldTip = oldTip;
    m_oldLabel = oldLabel;
    setWindowTitle(tr("Compare versions of %1").arg(refShort()));
    recompute();
}

void RangeDiffWindow::setRefs(const RefSet &refs) {
    const bool moved = tipOf(refs) != tipOf(m_refs);
    m_refs = refs;
    if (moved && !m_ref.isEmpty()) recompute();
}

void RangeDiffWindow::recompute() {
    if (m_cancel) m_cancel->store(true);
    m_cancel = std::make_shared<std::atomic<bool>>(false);
    const quint64 seq = ++m_seq;
    const QString path = m_repoPath, ref = m_ref, base = m_base, wantLabel = m_oldLabel;
    const RefSet refs = m_refs;
    const Oid wantOld = m_oldTip, newTip = tipOf(refs);
    const auto cancel = m_cancel;
    m_diff->setLineNumbers(false);
    m_diff->showRangeHeader(tr("Comparing the versions of %1...").arg(refShort()));
    m_watcher.setFuture(QtConcurrent::run([=] {
        Job job;
        job.seq = seq;
        job.newTip = newTip;
        const QString name = Reflogs::shortName(ref);
        if (newTip.isNull()) {
            job.error = tr("%1 no longer exists.").arg(name);
            return job;
        }
        try {
            Repository repo = Repository::open(path);
            // The earlier versions: the upstream, then the reflog's positions, newest first.
            QSet<Oid> seen{newTip};
            for (const RefInfo &r : refs.refs) {
                if (r.fullName != ref || r.upstream.isEmpty()) continue;
                for (const RefInfo &u : refs.refs)
                    if (u.kind == RefInfo::RemoteBranch && u.name == r.upstream && !seen.contains(u.commit)) {
                        seen.insert(u.commit);
                        job.versions.append({u.commit, u.name, tr("upstream")});
                    }
            }
            const int upstreams = int(job.versions.size());
            const Reflog log = Reflogs::read(repo, ref, nullptr, 500);
            const qint64 now = QDateTime::currentSecsSinceEpoch();
            for (const ReflogEntry &e : log.entries) {
                if (!e.exists || seen.contains(e.newId)) continue;
                seen.insert(e.newId);
                QString when = CommitModel::relativeTime(e.committer.time, now);
                job.versions.append({e.newId, e.selector(name), when.isEmpty() ? e.message : e.message + QStringLiteral(", ") + when});
                if (job.versions.size() >= kMaxVersions) break;
            }
            // The version compared: the one asked for, else the newest earlier position, else the upstream.
            if (!wantOld.isNull()) {
                job.oldTip = wantOld;
                job.oldLabel = wantLabel;
                bool listed = false;   // then named as listed now: the reflog's entries move on
                for (const Version &v : std::as_const(job.versions))
                    if (v.id == wantOld) {
                        listed = true;
                        job.oldLabel = v.label;
                        break;
                    }
                if (job.oldLabel.isEmpty()) job.oldLabel = wantOld.shortHex(10);
                if (!listed) job.versions.prepend({wantOld, job.oldLabel, QString()});
            } else if (job.versions.size() > upstreams) {
                job.oldTip = job.versions[upstreams].id;
                job.oldLabel = job.versions[upstreams].label;
            } else if (upstreams > 0) {
                job.oldTip = job.versions[0].id;
                job.oldLabel = job.versions[0].label;
            } else {
                job.error = tr("%1 has no earlier version: its reflog has no other commit and it has no upstream.").arg(name);
                return job;
            }
            if (job.oldTip == newTip) {
                job.error = tr("%1 is the version %2 is at now.").arg(job.oldLabel, name);
                return job;
            }
            if (base.isEmpty()) {
                job.base = RangeDiffs::autoBase(repo, refs, job.oldTip, newTip);
            } else {
                for (const RefInfo &r : refs.refs)
                    if (r.fullName == base) {
                        job.base.hide << r.commit;
                        job.base.names << r.name;
                    }
            }
            job.diff = RangeDiffs::compare(repo, job.oldTip, newTip, job.base.hide, 3, false, 60, kMaxCommits, cancel.get());
        } catch (const GitError &e) {
            job.error = e.message();
        }
        return job;
    }));
}

void RangeDiffWindow::onComputed() {
    Job job = m_watcher.result();
    if (job.seq != m_seq) return;   // another one was started
    m_newTip = job.newTip;
    m_versions = job.versions;
    m_result = job.diff;
    m_resultBase = job.base;
    if (!job.oldTip.isNull()) {
        m_oldTip = job.oldTip;
        m_oldLabel = job.oldLabel;
    }
    if (!job.error.isEmpty()) m_result.error = job.error;
    {
        QScopedValueRollback filling(m_filling, true);
        m_oldCombo->clear();
        for (const Version &v : std::as_const(m_versions)) {
            QString text = QStringLiteral("%1  %2").arg(v.label, v.id.shortHex(10));
            if (!v.detail.isEmpty()) text += QStringLiteral("  ") + v.detail;
            m_oldCombo->addItem(text);
            if (v.id == m_oldTip) m_oldCombo->setCurrentIndex(m_oldCombo->count() - 1);
        }
        m_baseCombo->clear();
        m_baseCombo->addItem(tr("Automatic"), QString());
        for (const RefInfo &r : std::as_const(m_refs.refs))
            if ((r.kind == RefInfo::LocalBranch || r.kind == RefInfo::RemoteBranch) && r.fullName != m_ref)
                m_baseCombo->addItem(r.name, r.fullName);
        const int b = m_baseCombo->findData(m_base);
        m_baseCombo->setCurrentIndex(qMax(0, b));
    }
    m_newLabel->setText(m_newTip.isNull() ? QString()
                                          : tr("New version: %1  %2").arg(refShort(), m_newTip.shortHex(10)));
    fillPairs();
    showDiff();
}

QString RangeDiffWindow::commitLabel(bool oldSide, int index) const {
    const QList<RangeDiffCommit> &list = oldSide ? m_result.oldCommits : m_result.newCommits;
    const QString tip = oldSide ? m_oldLabel : refShort();
    const int depth = list.value(index).depth;
    if (depth == 0) return tip;
    if (depth > 0) return QStringLiteral("%1~%2").arg(tip).arg(depth);
    return tr("%1, commit %2 of %3").arg(tip).arg(index + 1).arg(list.size());
}

void RangeDiffWindow::fillPairs() {
    const Settings &st = Settings::instance();
    const QColor dim = Settings::mix(palette().color(QPalette::Text), palette().color(QPalette::Base), 0.45);
    QScopedValueRollback filling(m_filling, true);
    m_pairs->clear();
    const QString none = QStringLiteral("-");
    for (int k = 0; k < m_result.pairs.size(); ++k) {
        const RangeDiffPair &p = m_result.pairs[k];
        const RangeDiffCommit *o = p.oldIndex >= 0 ? &m_result.oldCommits[p.oldIndex] : nullptr;
        const RangeDiffCommit *n = p.newIndex >= 0 ? &m_result.newCommits[p.newIndex] : nullptr;
        auto *it = new QTreeWidgetItem({o ? QStringLiteral("%1: %2").arg(p.oldIndex + 1).arg(o->id.shortHex(10)) : none,
                                        QString(markOf(p.kind)),
                                        n ? QStringLiteral("%1: %2").arg(p.newIndex + 1).arg(n->id.shortHex(10)) : none,
                                        n ? n->subject : o->subject});
        it->setData(OldColumn, PairRole, k);
        it->setTextAlignment(MarkColumn, Qt::AlignCenter);
        QFont bold = m_pairs->font();
        bold.setBold(true);
        it->setFont(MarkColumn, bold);
        switch (p.kind) {
        case RangeDiffPair::Same:
            for (int c = 0; c < ColumnCount; ++c) it->setForeground(c, dim);
            it->setToolTip(MarkColumn, tr("Unchanged"));
            break;
        case RangeDiffPair::Changed:
            it->setForeground(MarkColumn, st.diffHunkColor);
            it->setToolTip(MarkColumn, tr("Changed"));
            break;
        case RangeDiffPair::Removed:
            it->setForeground(MarkColumn, st.diffOldColor);
            it->setToolTip(MarkColumn, tr("Only in the old version"));
            break;
        case RangeDiffPair::Added:
            it->setForeground(MarkColumn, st.diffNewColor);
            it->setToolTip(MarkColumn, tr("Only in the new version"));
            break;
        }
        if (o) it->setToolTip(OldColumn, QStringLiteral("%1\n%2\n%3").arg(o->id.hex(), o->subject, commitLabel(true, p.oldIndex)));
        if (n) it->setToolTip(NewColumn, QStringLiteral("%1\n%2\n%3").arg(n->id.hex(), n->subject, commitLabel(false, p.newIndex)));
        if (o && n && o->subject != n->subject)
            it->setToolTip(SubjectColumn, tr("Old: %1\nNew: %2").arg(o->subject, n->subject));
        m_pairs->addTopLevelItem(it);
    }
    for (int c = 0; c < SubjectColumn; ++c) m_pairs->resizeColumnToContents(c);
}

void RangeDiffWindow::showDiff() {
    QStringList text;
    if (!m_result.error.isEmpty()) {
        text << m_result.error;
    } else {
        int same = 0, changed = 0, removed = 0, added = 0;
        for (const RangeDiffPair &p : std::as_const(m_result.pairs)) {
            if (p.kind == RangeDiffPair::Same) ++same;
            else if (p.kind == RangeDiffPair::Changed) ++changed;
            else if (p.kind == RangeDiffPair::Removed) ++removed;
            else ++added;
        }
        auto commits = [this](qsizetype n) { return n == 1 ? tr("1 commit") : tr("%1 commits").arg(n); };
        text << tr("%1  %2  →  %3  %4").arg(m_oldLabel, m_oldTip.shortHex(10), refShort(), m_newTip.shortHex(10));
        QStringList counts;
        if (same) counts << tr("%1 unchanged").arg(same);
        if (changed) counts << tr("%1 changed").arg(changed);
        if (removed) counts << tr("%1 removed").arg(removed);
        if (added) counts << tr("%1 added").arg(added);
        text << tr("%1 → %2%3")
                    .arg(commits(m_result.oldCommits.size()), commits(m_result.newCommits.size()),
                         counts.isEmpty() ? QString() : QStringLiteral(": ") + counts.join(QStringLiteral(", ")));
        QStringList names = m_resultBase.names;
        if (names.size() > 4) names = names.mid(0, 4) << tr("%1 more").arg(m_resultBase.names.size() - 4);
        if (names.isEmpty()) text << tr("Leaving out nothing: all the commits of both versions are compared.");
        else if (names.size() == 1) text << tr("Leaving out what %1 contains.").arg(names.first());
        else text << tr("Leaving out what %1 and %2 contain.").arg(names.mid(0, names.size() - 1).join(QStringLiteral(", ")), names.last());
        if (m_result.truncated) text << tr("Only the newest %1 commits of each version are compared.").arg(kMaxCommits);
        if (changed + removed + added == 0)
            text << tr("The two versions make the same changes.");
        else if (m_sideBySide->isChecked())
            text << tr("The old version's patches on the left, the new one's on the right; each line's mark is the "
                       "commit's own change.");
        else
            text << tr("Each line has two marks: the first compares the versions (− old, + new), the second is the "
                       "commit's own change.");
    }
    const QString top = m_diff->fileAtTop();   // kept when only the layout changes
    QScopedValueRollback syncing(m_syncing, true);
    m_diff->setLineNumbers(false);
    m_diff->setMarkMoved(false);   // a section is a pair of commits, not a file
    m_diff->setSideBySide(m_sideBySide->isChecked());
    m_diff->showRangeHeader(text.join(QLatin1Char('\n')));
    m_diff->appendDiff(m_result.diff);
    if (!top.isEmpty() && m_diff->files().contains(top)) m_diff->scrollToFile(top);
}

void RangeDiffWindow::activatePair(bool oldSide) {
    const QTreeWidgetItem *it = m_pairs->currentItem();
    const int k = it ? it->data(OldColumn, PairRole).toInt() : -1;
    if (k < 0 || k >= m_result.pairs.size()) return;
    const RangeDiffPair &p = m_result.pairs[k];
    const int index = oldSide ? p.oldIndex : p.newIndex;
    if (index < 0) return;
    const RangeDiffCommit &c = (oldSide ? m_result.oldCommits : m_result.newCommits)[index];
    emit commitActivated(c.id, commitLabel(oldSide, index));
}

void RangeDiffWindow::pairMenu(const QPoint &pos) {
    QTreeWidgetItem *it = m_pairs->itemAt(pos);
    if (!it) return;
    m_pairs->setCurrentItem(it);
    const int k = it->data(OldColumn, PairRole).toInt();
    if (k < 0 || k >= m_result.pairs.size()) return;
    const RangeDiffPair p = m_result.pairs[k];
    QMenu menu(this);
    QAction *a = menu.addAction(tr("Show the old commit in the list"), this, [this] { activatePair(true); });
    a->setEnabled(p.oldIndex >= 0);
    a = menu.addAction(tr("Show the new commit in the list"), this, [this] { activatePair(false); });
    a->setEnabled(p.newIndex >= 0);
    menu.addSeparator();
    if (p.oldIndex >= 0) {
        const Oid id = m_result.oldCommits[p.oldIndex].id;
        menu.addAction(tr("Copy old commit ID"), this, [id] { QApplication::clipboard()->setText(id.hex()); });
    }
    if (p.newIndex >= 0) {
        const Oid id = m_result.newCommits[p.newIndex].id;
        menu.addAction(tr("Copy new commit ID"), this, [id] { QApplication::clipboard()->setText(id.hex()); });
    }
    menu.exec(m_pairs->viewport()->mapToGlobal(pos));
}

} // namespace gitq
