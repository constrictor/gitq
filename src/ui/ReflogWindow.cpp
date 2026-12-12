#include "ui/ReflogWindow.h"

#include "Settings.h"
#include "model/CommitModel.h"
#include "ui/Glyphs.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDateTime>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMenu>
#include <QPushButton>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QtConcurrent>

namespace gitq {

namespace {
enum Column { EntryColumn, CommitColumn, ActionColumn, SubjectColumn, DateColumn, ColumnCount };
constexpr int EntryRole = Qt::UserRole;   // index into Reflog::entries
} // namespace

ReflogWindow::ReflogWindow(const QString &repoPath, const RefSet &refs, QWidget *parent)
    : QWidget(parent, Qt::Window), m_repoPath(repoPath), m_refs(refs) {
    setObjectName(QStringLiteral("reflogWindow"));
    setAttribute(Qt::WA_DeleteOnClose);
    setWindowTitle(tr("Reflog"));
    resize(1000, 560);

    auto *top = new QHBoxLayout;
    top->addWidget(new QLabel(tr("Reflog of")));
    m_refCombo = new QComboBox;
    m_refCombo->setObjectName(QStringLiteral("reflogRef"));
    m_refCombo->setMinimumContentsLength(18);
    m_refCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    top->addWidget(m_refCombo);
    top->addStretch(1);
    m_onlyLost = new QCheckBox(tr("Only lost commits"));
    m_onlyLost->setObjectName(QStringLiteral("reflogOnlyLost"));
    m_onlyLost->setToolTip(tr("Show only the entries whose commit no branch, tag or remote branch contains any more"));
    top->addWidget(m_onlyLost);

    m_table = new QTreeWidget;
    m_table->setObjectName(QStringLiteral("reflogTable"));
    m_table->setColumnCount(ColumnCount);
    m_table->setHeaderLabels({tr("Entry"), tr("Commit"), tr("Action"), tr("Subject"), tr("Date")});
    m_table->setRootIsDecorated(false);
    m_table->setUniformRowHeights(true);
    m_table->setAllColumnsShowFocus(true);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->setContextMenuPolicy(Qt::CustomContextMenu);
    m_table->setFont(Settings::instance().mainFont);
    m_table->header()->setStretchLastSection(false);
    m_table->header()->setSectionResizeMode(SubjectColumn, QHeaderView::Stretch);

    m_summary = new QLabel;
    m_summary->setObjectName(QStringLiteral("reflogSummary"));
    m_summary->setTextInteractionFlags(Qt::TextSelectableByMouse);

    auto *buttons = new QHBoxLayout;
    m_showBtn = new QPushButton(tr("Show in list"));
    m_showBtn->setObjectName(QStringLiteral("reflogShow"));
    m_showBtn->setToolTip(tr("Select the commit in the commit list; a lost commit is added to the list"));
    m_diffBtn = new QPushButton(tr("Diff with current"));
    m_diffBtn->setObjectName(QStringLiteral("reflogDiff"));
    m_diffBtn->setToolTip(tr("Show the diff from this commit to the one the ref points to now"));
    m_compareBtn = new QPushButton(tr("Compare versions"));
    m_compareBtn->setObjectName(QStringLiteral("reflogCompare"));
    m_compareBtn->setToolTip(tr("Compare the commits up to this one with the ref's current commits, pair by pair "
                                "(like git range-diff): what a rebase, an amend or a reset changed"));
    m_branchBtn = new QPushButton(tr("Create branch..."));
    m_branchBtn->setObjectName(QStringLiteral("reflogBranch"));
    m_branchBtn->setToolTip(tr("Keep the commit with a new branch"));
    auto *close = new QPushButton(tr("Close"));
    buttons->addWidget(m_showBtn);
    buttons->addWidget(m_diffBtn);
    buttons->addWidget(m_compareBtn);
    buttons->addWidget(m_branchBtn);
    buttons->addStretch(1);
    buttons->addWidget(close);

    auto *l = new QVBoxLayout(this);
    l->addLayout(top);
    l->addWidget(m_table, 1);
    l->addWidget(m_summary);
    l->addLayout(buttons);

    connect(m_refCombo, &QComboBox::currentIndexChanged, this, [this](int i) {
        if (m_settingCombo || i < 0) return;
        showRef(m_refCombo->itemData(i).toString());
    });
    connect(m_onlyLost, &QCheckBox::toggled, this, [this] {
        if (const ReflogEntry *e = currentEntry()) m_keep = Keep{e->newId, e->message};
        populate();
    });
    connect(m_table, &QTreeWidget::currentItemChanged, this, &ReflogWindow::updateButtons);
    connect(m_table, &QTreeWidget::itemActivated, this, &ReflogWindow::showInList);
    connect(m_table, &QWidget::customContextMenuRequested, this, &ReflogWindow::entryMenu);
    connect(m_showBtn, &QPushButton::clicked, this, &ReflogWindow::showInList);
    connect(m_diffBtn, &QPushButton::clicked, this, &ReflogWindow::diffWithCurrent);
    connect(m_compareBtn, &QPushButton::clicked, this, &ReflogWindow::compareWithCurrent);
    connect(m_branchBtn, &QPushButton::clicked, this, [this] {
        if (const ReflogEntry *e = currentEntry()) emit createBranchRequested(e->newId);
    });
    connect(close, &QPushButton::clicked, this, &QWidget::close);
    connect(&m_watcher, &QFutureWatcher<Job>::finished, this, &ReflogWindow::onLoaded);
    updateButtons();
}

void ReflogWindow::showRef(const QString &ref) {
    if (ref != m_ref) m_keep.reset();
    m_ref = ref;
    setWindowTitle(tr("Reflog of %1").arg(Reflogs::shortName(ref)));
    reload();
}

void ReflogWindow::refresh(const RefSet &refs) {
    m_refs = refs;
    if (const ReflogEntry *e = currentEntry()) m_keep = Keep{e->newId, e->message};
    reload();
}

void ReflogWindow::reload() {
    const quint64 seq = ++m_seq;
    const QString path = m_repoPath, ref = m_ref;
    const RefSet refs = m_refs;
    m_summary->setText(tr("Reading the reflog of %1...").arg(Reflogs::shortName(ref)));
    m_watcher.setFuture(QtConcurrent::run([=] {
        Job job;
        job.seq = seq;
        try {
            Repository repo = Repository::open(path);
            job.refs = Reflogs::refsWithLog(repo);
            job.log = Reflogs::read(repo, ref, &refs);
        } catch (const GitError &e) {
            job.log.ref = ref;
            job.log.error = e.message();
        }
        return job;
    }));
}

void ReflogWindow::onLoaded() {
    Job job = m_watcher.result();
    if (job.seq != m_seq) return;   // another one was started
    m_log = job.log;
    {
        m_settingCombo = true;
        m_refCombo->clear();
        QStringList refs = job.refs;
        if (!refs.contains(m_ref)) refs.prepend(m_ref);
        for (const QString &r : std::as_const(refs)) m_refCombo->addItem(Reflogs::shortName(r), r);
        m_refCombo->setCurrentIndex(int(refs.indexOf(m_ref)));
        m_settingCombo = false;
    }
    populate();
}

QString ReflogWindow::label(const ReflogEntry &e) const { return e.selector(Reflogs::shortName(m_ref)); }

void ReflogWindow::populate() {
    const Settings &st = Settings::instance();
    const QColor warn = Settings::mix(removedColor(), palette().color(QPalette::WindowText), 0.3);
    const QColor dim = Settings::mix(palette().color(QPalette::Text), palette().color(QPalette::Base), 0.45);
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    m_table->clear();
    QTreeWidgetItem *select = nullptr;
    for (int i = 0; i < m_log.entries.size(); ++i) {
        const ReflogEntry &e = m_log.entries[i];
        if (m_onlyLost->isChecked() && !e.lost) continue;
        QString commit = e.newId.isNull() ? QStringLiteral("-") : e.newId.shortHex(10);
        if (e.lost) commit += QStringLiteral("  ") + tr("(lost)");
        else if (!e.exists && !e.newId.isNull()) commit += QStringLiteral("  ") + tr("(gone)");
        const QString exact = QDateTime::fromSecsSinceEpoch(e.committer.time).toString(st.dateFormat);
        QString when = st.relativeDates ? CommitModel::relativeTime(e.committer.time, now) : QString();
        if (when.isEmpty()) when = exact;
        auto *it = new QTreeWidgetItem({label(e), commit, e.message, e.subject, when});
        it->setData(EntryColumn, EntryRole, i);
        it->setToolTip(DateColumn, QStringLiteral("%1\n%2").arg(exact, e.committer.nameEmail()));
        it->setToolTip(ActionColumn, e.message);
        if (e.lost) {
            it->setForeground(CommitColumn, warn);
            it->setToolTip(CommitColumn, tr("%1\nNo branch, tag or remote branch contains this commit any more").arg(e.newId.hex()));
        } else if (!e.exists) {
            for (int c = 0; c < ColumnCount; ++c) it->setForeground(c, dim);
            it->setToolTip(CommitColumn, tr("%1\nThe commit is no longer in the repository").arg(e.newId.hex()));
        } else {
            it->setToolTip(CommitColumn, e.newId.hex());
        }
        m_table->addTopLevelItem(it);
        if (!select && m_keep && m_keep->id == e.newId && m_keep->message == e.message) select = it;
    }
    m_keep.reset();
    for (int c = 0; c < ColumnCount; ++c)
        if (c != SubjectColumn) m_table->resizeColumnToContents(c);
    if (!select) select = m_table->topLevelItem(0);
    if (select) {
        m_table->setCurrentItem(select);
        m_table->scrollToItem(select);
    }

    QString text;
    if (!m_log.error.isEmpty()) {
        text = m_log.error;
    } else if (m_log.entries.isEmpty()) {
        text = tr("%1 has no reflog entries.").arg(Reflogs::shortName(m_ref));
    } else {
        text = m_log.entries.size() == 1 ? tr("1 entry") : tr("%1 entries").arg(m_log.entries.size());
        if (m_log.lostCount > 0)
            text += QStringLiteral(", ") +
                    (m_log.lostCount == 1 ? tr("1 with a lost commit") : tr("%1 with lost commits").arg(m_log.lostCount)) +
                    QStringLiteral(": ") + tr("create a branch to keep one");
        else
            text += QStringLiteral(": ") + tr("every commit listed is on a branch, tag or remote branch");
    }
    m_summary->setText(text);
    m_summary->setToolTip(tr("A lost commit is on no branch, tag or remote branch any more. git keeps it while the "
                             "reflog lists it (unreachable entries expire after 30 days by default), then deletes it."));
    updateButtons();
}

const ReflogEntry *ReflogWindow::currentEntry() const {
    const QTreeWidgetItem *it = m_table->currentItem();
    if (!it) return nullptr;
    const int i = it->data(EntryColumn, EntryRole).toInt();
    return i >= 0 && i < m_log.entries.size() ? &m_log.entries[i] : nullptr;
}

Oid ReflogWindow::currentTip() const {
    if (m_ref == QLatin1String("HEAD")) return m_refs.head;
    for (const RefInfo &r : m_refs.refs)
        if (r.fullName == m_ref) return r.commit;
    return {};
}

void ReflogWindow::updateButtons() {
    const ReflogEntry *e = currentEntry();
    const bool ok = e && e->exists;
    m_showBtn->setEnabled(ok);
    m_branchBtn->setEnabled(ok);
    const Oid tip = currentTip();
    m_diffBtn->setEnabled(ok && !tip.isNull() && tip != e->newId);
    m_compareBtn->setEnabled(m_diffBtn->isEnabled());
}

void ReflogWindow::compareWithCurrent() {
    const ReflogEntry *e = currentEntry();
    const Oid tip = currentTip();
    if (!e || !e->exists || tip.isNull() || tip == e->newId) return;
    emit compareRequested(m_ref, e->newId, label(*e));
}

void ReflogWindow::showInList() {
    const ReflogEntry *e = currentEntry();
    if (e && e->exists) emit showCommitRequested(e->newId, label(*e));
}

void ReflogWindow::diffWithCurrent() {
    const ReflogEntry *e = currentEntry();
    const Oid tip = currentTip();
    if (!e || !e->exists || tip.isNull() || tip == e->newId) return;
    QString tipSubject;
    for (const ReflogEntry &x : std::as_const(m_log.entries))
        if (x.newId == tip) {
            tipSubject = x.subject;
            break;
        }
    const QString name = Reflogs::shortName(m_ref);
    const QString header = tr("Diff from %1  %2 (%3)\n       to %4  %5 (%6)")
                               .arg(label(*e), e->newId.shortHex(10), e->subject, name, tip.shortHex(10), tipSubject);
    emit diffRequested(e->newId, tip, header);
}

void ReflogWindow::entryMenu(const QPoint &pos) {
    QTreeWidgetItem *it = m_table->itemAt(pos);
    if (!it) return;
    m_table->setCurrentItem(it);
    const ReflogEntry *e = currentEntry();
    if (!e) return;
    const Oid id = e->newId;
    const bool ok = e->exists;
    QMenu menu(this);
    QAction *a = menu.addAction(m_showBtn->text(), this, &ReflogWindow::showInList);
    a->setEnabled(ok);
    a = menu.addAction(m_diffBtn->text(), this, &ReflogWindow::diffWithCurrent);
    a->setEnabled(m_diffBtn->isEnabled());
    a = menu.addAction(m_compareBtn->text(), this, &ReflogWindow::compareWithCurrent);
    a->setEnabled(m_compareBtn->isEnabled());
    menu.addSeparator();
    a = menu.addAction(tr("Create branch here..."), this, [this, id] { emit createBranchRequested(id); });
    a->setEnabled(ok);
    a = menu.addAction(m_refs.headBranch.isEmpty() ? tr("Reset HEAD to here...")
                                                   : tr("Reset %1 to here...").arg(m_refs.headBranch),
                       this, [this, id] { emit resetRequested(id); });
    a->setEnabled(ok);
    a = menu.addAction(tr("Check out this commit (detached)"), this, [this, id] { emit checkoutRequested(id); });
    a->setEnabled(ok);
    menu.addSeparator();
    menu.addAction(tr("Copy commit ID"), this, [id] { QApplication::clipboard()->setText(id.hex()); });
    menu.exec(m_table->viewport()->mapToGlobal(pos));
}

} // namespace gitq
