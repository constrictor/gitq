// The stash: listing stashes, a stash's diff in two sections, and the stash list as log rows.
#include "TestRepo.h"
#include "git/DiffEngine.h"
#include "git/LogLoader.h"
#include "git/Stashes.h"

using namespace gitq;

namespace {

QByteArray lines(const char *word, int n) {
    QByteArray out;
    for (int i = 0; i < n; ++i) out += QByteArray(word) + ' ' + QByteArray::number(i) + '\n';
    return out;
}

// Hunk lines (from the first "@@") of every file in git's output.
QStringList hunks(const QString &gitOutput) {
    QStringList out;
    bool in = false;
    for (const QString &l : gitOutput.split('\n', Qt::SkipEmptyParts)) {
        if (l.startsWith("diff ")) in = false;
        if (l.startsWith("@@")) in = true;
        if (in) out << l;
    }
    return out;
}

// Hunk lines of the files of `d` in `section` for which `pick` holds.
template <typename Pick> QStringList hunks(const DiffResult &d, int section, Pick pick) {
    QStringList out;
    for (const FileDiff &f : d.files) {
        if (f.section != section || !pick(f)) continue;
        bool in = false;
        for (const QString &l : f.lines) {
            if (l.startsWith("@@")) in = true;
            if (in) out << l;
        }
    }
    return out;
}

QStringList entries(const DiffResult &d) {
    QStringList out;
    for (const FileDiff &f : d.files) out << QStringLiteral("%1 %2 %3").arg(f.section).arg(f.status).arg(f.path());
    return out;
}

// stash@{1} (`git stash -u -m first`): staged.txt staged; unstaged.txt changed, not staged;
// both.txt staged and then changed again; new.txt untracked. stash@{0} (plain `git stash`):
// keep.txt changed, not staged.
struct StashFixture {
    test::TestRepo r;
    QString init;
    StashFixture() {
        init = r.commit("init", {{"both.txt", lines("both", 20)},
                                 {"keep.txt", lines("keep", 5)},
                                 {"staged.txt", lines("staged", 20)},
                                 {"unstaged.txt", lines("unstaged", 20)}});
        QByteArray staged = lines("staged", 20);
        staged.replace("staged 3\n", "staged three\n");
        r.write("staged.txt", staged);
        QByteArray both = lines("both", 20);
        both.replace("both 2\n", "both two\n");
        r.write("both.txt", both);
        r.git({"add", "staged.txt", "both.txt"});
        both.replace("both 15\n", "both fifteen\n");
        r.write("both.txt", both);
        QByteArray unstaged = lines("unstaged", 20);
        unstaged.replace("unstaged 10\n", "");
        r.write("unstaged.txt", unstaged);
        r.write("new.txt", "brand new\nfile\n");
        ++r.m_tick;
        r.git({"stash", "push", "-q", "-u", "-m", "first"});

        r.write("keep.txt", lines("kept", 5));
        ++r.m_tick;
        r.git({"stash", "-q"});
    }
};

} // namespace

class TestStashes : public QObject {
    Q_OBJECT
    LibGit2Init init;
private slots:
    void listMatchesGit() {
        StashFixture fx;
        Repository repo = fx.r.open();
        const QList<StashEntry> list = Stashes::list(repo);
        const QStringList want =
            fx.r.git({"stash", "list", "--format=%gd %H %P|%gs"}).split('\n', Qt::SkipEmptyParts);
        QCOMPARE(list.size(), want.size());
        QCOMPARE(list.size(), 2);
        for (int i = 0; i < list.size(); ++i) {
            const StashEntry &e = list[i];
            const QStringList fields = want[i].section('|', 0, 0).split(' ', Qt::SkipEmptyParts);
            QCOMPARE(e.index, i);
            QCOMPARE(e.selector(), fields[0]);
            QCOMPARE(e.id.hex(), fields[1]);
            QCOMPARE(e.base.hex(), fields[2]);
            QCOMPARE(e.indexCommit.hex(), fields[3]);
            QCOMPARE(e.untracked.isNull(), fields.size() < 5);
            if (fields.size() >= 5) QCOMPARE(e.untracked.hex(), fields[4]);
            QCOMPARE(e.message, want[i].section('|', 1));
            QCOMPARE(e.branch, QString("master"));
            QCOMPARE(e.committer.name, QString("Tester"));
        }
        QCOMPARE(list[0].message, QString("WIP on master: %1 init").arg(fx.init.left(7)));
        QCOMPARE(list[1].message, QString("On master: first"));
        QCOMPARE(list[0].base.hex(), fx.init);
        QCOMPARE(list[1].base.hex(), fx.init);
        QVERIFY(list[0].untracked.isNull());
        QVERIFY(!list[1].untracked.isNull());
    }

    void noStashes() {
        test::TestRepo r;
        r.commit("init", {{"a.txt", "a\n"}});
        Repository repo = r.open();
        QVERIFY(Stashes::list(repo).isEmpty());
        int count = -1;
        QVERIFY(repo.stash(&count).isNull());
        QCOMPARE(count, 0);
        const RefSet refs = repo.loadRefs();
        QVERIFY(refs.stash.isNull());
        QCOMPARE(refs.stashCount, 0);
    }

    void refSetKnowsTheStash() {
        StashFixture fx;
        Repository repo = fx.r.open();
        const RefSet refs = repo.loadRefs();
        QCOMPARE(refs.stash.hex(), fx.r.rev("stash@{0}"));
        QCOMPARE(refs.stashCount, 2);
        for (const RefInfo &ref : refs.refs) QVERIFY2(!ref.fullName.startsWith("refs/stash"), qPrintable(ref.fullName));

        // Dropping one: the stash moves to the older one.
        fx.r.git({"stash", "drop", "-q"});
        int count = 0;
        QCOMPARE(repo.stash(&count).hex(), fx.r.rev("stash@{0}"));
        QCOMPARE(count, 1);
        fx.r.git({"stash", "clear"});
        QVERIFY(repo.stash(&count).isNull());
        QCOMPARE(count, 0);
    }

    void branchOfMessage() {
        QCOMPARE(Stashes::branchOf("WIP on master: 1a2b3c4 Fix parser"), QString("master"));
        QCOMPARE(Stashes::branchOf("On feature/x: my message"), QString("feature/x"));
        QCOMPARE(Stashes::branchOf("On main: a: b"), QString("main"));
        QCOMPARE(Stashes::branchOf("WIP on (no branch): 1a2b3c4 Detached"), QString());
        QCOMPARE(Stashes::branchOf("autostash"), QString());
        QCOMPARE(Stashes::branchOf(""), QString());
    }

    void diffHasTwoSections() {
        StashFixture fx;
        Repository repo = fx.r.open();
        const QString stash = fx.r.rev("stash@{1}");
        const DiffResult d = DiffEngine::diffStash(repo, Oid::fromHex(stash), DiffOptions());
        QVERIFY2(d.error.isEmpty(), qPrintable(d.error));
        QCOMPARE(d.sections.size(), 2);
        QCOMPARE(d.sections[DiffEngine::kStagedSection].title, QString("Staged"));
        QCOMPARE(d.sections[DiffEngine::kUnstagedSection].title, QString("Unstaged and untracked"));
        // Untracked files in path order with the tracked ones.
        QCOMPARE(entries(d), QStringList({"0 M both.txt", "0 M staged.txt", "1 M both.txt", "1 ? new.txt",
                                          "1 M unstaged.txt"}));

        auto all = [](const FileDiff &) { return true; };
        for (const FileDiff &f : d.files) QVERIFY2(f.lines.size() > 1, qPrintable(f.path()));
        QCOMPARE(hunks(d, DiffEngine::kStagedSection, all),
                 hunks(fx.r.git({"diff", "--no-color", stash + "^1", stash + "^2"})));
        QCOMPARE(hunks(d, DiffEngine::kUnstagedSection, [](const FileDiff &f) { return f.status != QChar('?'); }),
                 hunks(fx.r.git({"diff", "--no-color", stash + "^2", stash})));
        QCOMPARE(hunks(d, DiffEngine::kUnstagedSection, [](const FileDiff &f) { return f.status == QChar('?'); }),
                 hunks(fx.r.git({"show", "--no-color", "--format=", stash + "^3"})));
    }

    void repeatedFileHasItsOwnId() {
        StashFixture fx;
        Repository repo = fx.r.open();
        const DiffResult d = DiffEngine::diffStash(repo, Oid::fromHex(fx.r.rev("stash@{1}")), DiffOptions());
        QSet<QString> ids;
        for (const FileDiff &f : d.files) {
            QVERIFY2(!ids.contains(f.id()), qPrintable(f.path()));
            ids.insert(f.id());
            QCOMPARE(FileDiff::pathOfId(f.id()), f.path());
            if (f.section == DiffEngine::kUnstagedSection && f.path() == QLatin1String("both.txt")) {
                QCOMPARE(f.key, FileDiff::sectionKey(DiffEngine::kUnstagedSection, "both.txt"));
                QVERIFY(f.id() != f.path());
                QVERIFY(f.id().endsWith("/both.txt"));
            } else {
                QVERIFY2(f.key.isEmpty(), qPrintable(f.path()));
                QCOMPARE(f.id(), f.path());
            }
        }
        QCOMPARE(FileDiff::pathOfId("dir/plain.txt"), QString("dir/plain.txt"));
    }

    void stashWithoutUntrackedFiles() {
        StashFixture fx;
        Repository repo = fx.r.open();
        const QString stash = fx.r.rev("stash@{0}");
        const DiffResult d = DiffEngine::diffStash(repo, Oid::fromHex(stash), DiffOptions());
        QVERIFY2(d.error.isEmpty(), qPrintable(d.error));
        QCOMPARE(d.sections.size(), 2);
        QCOMPARE(entries(d), QStringList({"1 M keep.txt"}));
        QCOMPARE(hunks(d, DiffEngine::kUnstagedSection, [](const FileDiff &) { return true; }),
                 hunks(fx.r.git({"diff", "--no-color", stash + "^2", stash})));
    }

    void diffOfACommitThatIsNoStash() {
        StashFixture fx;
        Repository repo = fx.r.open();
        const DiffResult d = DiffEngine::diffStash(repo, Oid::fromHex(fx.init), DiffOptions());
        QVERIFY(!d.error.isEmpty());
        QVERIFY(d.files.isEmpty());
    }

    void stashesAreLogRows() {
        StashFixture fx;
        Repository repo = fx.r.open();
        LogOptions o;
        o.stashes = true;
        o.paths = {"no/such/path"};   // the view's limits don't apply to the stash list
        QStringList ids, subjects;
        bool parentless = true;
        const QString err = loadLog(repo, o, [&](CommitPtrList &&batch) {
            for (const auto &c : batch) {
                ids << c->id.hex();
                subjects << c->subject;
                if (!c->parents.isEmpty()) parentless = false;
                QVERIFY(!c->id.isPseudo());
            }
        });
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QCOMPARE(ids, QStringList({fx.r.rev("stash@{0}"), fx.r.rev("stash@{1}")}));
        QCOMPARE(subjects, QStringList({QString("WIP on master: %1 init").arg(fx.init.left(7)), "On master: first"}));
        QVERIFY(parentless);

        fx.r.git({"stash", "clear"});
        ids.clear();
        QVERIFY(loadLog(repo, o, [&](CommitPtrList &&batch) {
                    for (const auto &c : batch) ids << c->id.hex();
                }).isEmpty());
        QVERIFY(ids.isEmpty());
    }
};

QTEST_GUILESS_MAIN(TestStashes)
#include "tst_stashes.moc"
