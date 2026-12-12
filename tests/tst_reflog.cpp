// Reflogs: entries as git lists them, lost commits as git's reachability says, extra tips in the log.
#include "TestRepo.h"
#include "git/LogLoader.h"
#include "git/Reflog.h"

#include <QFile>
#include <QSet>

using namespace gitq;

class TestReflog : public QObject {
    Q_OBJECT
    LibGit2Init init;

    // master: a - b, after "c" was committed, amended and reset away; topic: b - d.
    static void makeHistory(test::TestRepo &r) {
        r.commit("a", {{"f", "1\n"}});
        r.commit("b", {{"f", "2\n"}});
        r.commit("c", {{"f", "3\n"}});
        r.m_tick++;
        r.git({"commit", "-q", "--amend", "-m", "c amended"});
        r.git({"reset", "-q", "--hard", "HEAD~1"});
        r.git({"checkout", "-q", "-b", "topic"});
        r.commit("d", {{"g", "1\n"}});
        r.git({"checkout", "-q", "master"});
    }

    // git's reflog of `ref`: "<id>\t<reflog subject>" per entry, newest first.
    static QStringList gitReflog(test::TestRepo &r, const QString &ref) {
        return r.git({"reflog", "show", "--format=%H%x09%gs", ref}).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    }

private slots:
    void entriesMatchGit() {
        test::TestRepo r;
        makeHistory(r);
        Repository repo = r.open();
        for (const QString ref : {"HEAD", "refs/heads/master", "refs/heads/topic"}) {
            const Reflog log = Reflogs::read(repo, ref);
            QVERIFY2(log.error.isEmpty(), qPrintable(log.error));
            QStringList ours;
            for (const ReflogEntry &e : log.entries) ours << e.newId.hex() + QLatin1Char('\t') + e.message;
            QCOMPARE(ours, gitReflog(r, ref));
            for (int i = 0; i < log.entries.size(); ++i) QCOMPARE(log.entries[i].index, i);
        }
        const Reflog head = Reflogs::read(repo, QStringLiteral("HEAD"));
        // HEAD@{1} is the reset's previous position: the amended commit.
        QCOMPARE(head.entries[0].message, QStringLiteral("checkout: moving from topic to master"));
        QCOMPARE(head.entries[0].selector(QStringLiteral("HEAD")), QStringLiteral("HEAD@{0}"));
        QCOMPARE(head.entries[0].committer.email, QStringLiteral("tester@example.com"));
        const ReflogEntry &amend = head.entries[4];
        QCOMPARE(amend.message, QStringLiteral("commit (amend): c amended"));
        QCOMPARE(amend.subject, QStringLiteral("c amended"));
        QVERIFY(amend.exists);
        QCOMPARE(amend.oldId.hex(), head.entries[5].newId.hex());   // moved from the original "c"

        // At most `max` entries.
        QCOMPARE(Reflogs::read(repo, QStringLiteral("HEAD"), nullptr, 2).entries.size(), 2);
    }

    void lostCommitsMatchReachability() {
        test::TestRepo r;
        makeHistory(r);
        Repository repo = r.open();
        const RefSet refs = repo.loadRefs();
        const Reflog log = Reflogs::read(repo, QStringLiteral("HEAD"), &refs);
        const QStringList reachable = r.git({"rev-list", "--all"}).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        QSet<QString> lost;
        for (const ReflogEntry &e : log.entries) {
            QCOMPARE(e.lost, !reachable.contains(e.newId.hex()));
            if (e.lost) lost << e.subject;
        }
        QCOMPARE(lost, QSet<QString>({"c", "c amended"}));
        QCOMPARE(log.lostCount, 2);

        // Kept by a branch: no longer lost.
        r.git({"branch", "-q", "keep", log.entries[4].newId.hex()});
        const RefSet refs2 = repo.loadRefs();
        const Reflog log2 = Reflogs::read(repo, QStringLiteral("HEAD"), &refs2);
        QCOMPARE(log2.lostCount, 1);
        QVERIFY(!log2.entries[4].lost);
        QVERIFY(log2.entries[5].lost);   // the original "c"

        // A detached HEAD keeps its commit too.
        r.git({"checkout", "-q", "--detach", log2.entries[5].newId.hex()});
        const RefSet refs3 = repo.loadRefs();
        QCOMPARE(Reflogs::read(repo, QStringLiteral("HEAD"), &refs3).lostCount, 0);
    }

    void goneCommit() {
        test::TestRepo r;
        r.commit("a", {{"f", "1\n"}});
        const QString a = r.rev("HEAD");
        // An entry whose commit is no longer in the repository (pruned).
        QFile f(r.path() + "/.git/logs/HEAD");
        QVERIFY(f.open(QIODevice::Append));
        f.write(QStringLiteral("%1 1111111111111111111111111111111111111111 Tester <t@example.com> 1700000100 +0000\t"
                               "reset: moving to nowhere\n")
                    .arg(a)
                    .toUtf8());
        f.close();
        Repository repo = r.open();
        const RefSet refs = repo.loadRefs();
        const Reflog log = Reflogs::read(repo, QStringLiteral("HEAD"), &refs);
        QCOMPARE(log.entries.size(), 2);
        QVERIFY(!log.entries[0].exists);
        QVERIFY(!log.entries[0].lost);
        QVERIFY(log.entries[0].subject.isEmpty());
        QCOMPARE(log.entries[0].message, QStringLiteral("reset: moving to nowhere"));
        QVERIFY(log.entries[1].exists);
    }

    void refsWithLog() {
        test::TestRepo r;
        makeHistory(r);
        const QString b = r.rev("master");
        r.git({"update-ref", "refs/remotes/origin/master", b});
        r.git({"symbolic-ref", "refs/remotes/origin/HEAD", "refs/remotes/origin/master"});
        r.git({"update-ref", "refs/remotes/origin/HEAD", b});
        r.write("f", "changed\n");
        r.git({"stash", "-q"});
        r.git({"tag", "v1"});
        Repository repo = r.open();
        QCOMPARE(Reflogs::refsWithLog(repo), QStringList({"HEAD", "refs/heads/master", "refs/heads/topic",
                                                          "refs/remotes/origin/master"}));
        QCOMPARE(Reflogs::shortName(QStringLiteral("HEAD")), QStringLiteral("HEAD"));
        QCOMPARE(Reflogs::shortName(QStringLiteral("refs/heads/topic")), QStringLiteral("topic"));
        QCOMPARE(Reflogs::shortName(QStringLiteral("refs/remotes/origin/master")), QStringLiteral("origin/master"));
        // No reflog: no entries, no error.
        const Reflog none = Reflogs::read(repo, QStringLiteral("refs/tags/v1"));
        QVERIFY(none.entries.isEmpty());
    }

    void extraTipsInLog() {
        test::TestRepo r;
        makeHistory(r);
        Repository repo = r.open();
        const Reflog log = Reflogs::read(repo, QStringLiteral("HEAD"));
        const Oid amended = log.entries[4].newId;
        LogOptions o;
        o.extraTips << amended;
        QStringList ids;
        const QString err = loadLog(repo, o, [&](CommitPtrList &&batch) {
            for (const auto &c : batch) ids << c->id.hex();
        });
        QVERIFY2(err.isEmpty(), qPrintable(err));
        // HEAD's commits (still the default without revisions) and the lost one.
        QCOMPARE(ids, r.git({"rev-list", "--topo-order", "HEAD", amended.hex()}).split(QLatin1Char('\n'), Qt::SkipEmptyParts));
        QCOMPARE(ids.size(), 3);
    }
};

QTEST_GUILESS_MAIN(TestReflog)
#include "tst_reflog.moc"
