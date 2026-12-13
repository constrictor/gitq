// Branch review: the fingerprints that tell whether a file's changes are still the ones viewed, the
// base branch picked by default, and the marks kept in .git/gitq/reviews.json.
#include "TestRepo.h"
#include "git/DiffEngine.h"
#include "git/Review.h"

#include <QFile>

using namespace gitq;

namespace {

QString textLines(const QString &prefix, int n) {
    QString s;
    for (int i = 1; i <= n; ++i) s += QStringLiteral("%1 %2\n").arg(prefix).arg(i);
    return s;
}

// path -> fingerprint of the review of `topic` against `base`: the diff from their merge base.
QHash<QString, QString> fingerprints(test::TestRepo &r, const QString &base, const QString &topic) {
    Repository repo = r.open();
    const Oid t = Oid::fromHex(r.rev(topic)), b = Oid::fromHex(r.rev(base));
    const DiffResult d = DiffEngine::diffBetween(repo, repo.mergeBase(b, t), t, Reviews::fingerprintOptions());
    QHash<QString, QString> out;
    for (const FileDiff &f : d.files) out.insert(f.path(), Reviews::fingerprint(f));
    return out;
}

} // namespace

class TestReview : public QObject {
    Q_OBJECT
    LibGit2Init init;
private slots:
    void fingerprintFollowsTheChanges() {
        test::TestRepo r;
        r.commit("Base", {{"a.c", textLines("a", 30).toUtf8()}, {"b.c", textLines("b", 10).toUtf8()},
                          {"pic.bin", QByteArray("\0one", 4)}});
        r.git({"checkout", "-q", "-b", "topic"});
        r.commit("Topic", {{"a.c", textLines("a", 30).replace("a 20\n", "a twenty\n").toUtf8()},
                           {"b.c", textLines("b", 10).replace("b 5\n", "b five\n").toUtf8()},
                           {"pic.bin", QByteArray("\0two", 4)}});
        const auto before = fingerprints(r, "master", "topic");
        QCOMPARE(before.size(), 3);
        QVERIFY(before["a.c"] != before["b.c"]);

        // master changes a.c far from the topic's change; the topic is rebased onto it: its changes
        // to a.c are the same, at other line numbers.
        r.git({"checkout", "-q", "master"});
        r.commit("Master", {{"a.c", ("top\n" + textLines("a", 30)).toUtf8()}});
        r.git({"checkout", "-q", "topic"});
        r.m_tick++;
        r.git({"rebase", "-q", "master"});
        QVERIFY(r.git({"diff", "master...topic", "--", "a.c"}).contains("@@ -18,7 +18,7 @@"));   // moved down a line
        auto after = fingerprints(r, "master", "topic");
        QCOMPARE(after, before);

        // A change to b.c changes its fingerprint only; so does a new version of the binary file.
        r.commit("More", {{"b.c", textLines("b", 10).replace("b 5\n", "b five\n").replace("b 9\n", "b nine\n").toUtf8()}});
        after = fingerprints(r, "master", "topic");
        QCOMPARE(after["a.c"], before["a.c"]);
        QVERIFY(after["b.c"] != before["b.c"]);
        QCOMPARE(after["pic.bin"], before["pic.bin"]);
        r.commit("Picture", {{"pic.bin", QByteArray("\0three", 6)}});
        QVERIFY(fingerprints(r, "master", "topic")["pic.bin"] != before["pic.bin"]);

        // Undoing the change to b.c brings its fingerprint back.
        r.commit("Undo", {{"b.c", textLines("b", 10).replace("b 5\n", "b five\n").toUtf8()}});
        QCOMPARE(fingerprints(r, "master", "topic")["b.c"], before["b.c"]);
    }

    void fingerprintOfModeAndRename() {
        test::TestRepo r;
        r.commit("Base", {{"run.sh", "echo hi\n"}, {"old.txt", textLines("line", 20).toUtf8()}});
        r.git({"checkout", "-q", "-b", "topic"});
        r.git({"mv", "old.txt", "new.txt"});
        r.commit("Rename");
        const auto renamed = fingerprints(r, "master", "topic");
        QCOMPARE(renamed.keys(), QStringList{"new.txt"});
        const QString script = r.path() + "/run.sh";
        const auto perms = QFile::permissions(script);
        QFile::setPermissions(script, perms | QFile::ExeOwner | QFile::ExeGroup | QFile::ExeOther);
        r.commit("Executable");
        const auto both = fingerprints(r, "master", "topic");
        QCOMPARE(both["new.txt"], renamed["new.txt"]);
        QVERIFY(both.contains("run.sh"));
        QFile::setPermissions(script, perms);
        r.commit("Not executable");
        QVERIFY(!fingerprints(r, "master", "topic").contains("run.sh"));
    }

    void defaultBase() {
        test::TestRepo r;
        r.commit("Base", {{"f", "1\n"}});
        r.git({"checkout", "-q", "-b", "topic"});
        r.commit("Topic", {{"f", "2\n"}});
        Repository repo = r.open();
        auto base = [&](const QString &topic) { return Reviews::defaultBase(repo, repo.loadRefs(), topic); };
        QCOMPARE(base("refs/heads/topic"), QString("refs/heads/master"));
        QCOMPARE(base("refs/heads/master"), QString());   // not itself
        r.git({"branch", "main", "master"});
        QCOMPARE(base("refs/heads/topic"), QString("refs/heads/main"));
        QCOMPARE(base("refs/heads/main"), QString("refs/heads/master"));

        // A clone: origin's default branch comes first.
        test::TestRepo c;
        c.git({"remote", "add", "origin", r.path()});
        c.git({"fetch", "-q", "origin"});
        c.git({"remote", "set-head", "origin", "master"});
        c.git({"checkout", "-q", "-b", "topic", "origin/topic"});
        Repository clone = c.open();
        QCOMPARE(Reviews::defaultBase(clone, clone.loadRefs(), "refs/heads/topic"), QString("refs/remotes/origin/master"));
        QCOMPARE(Reviews::defaultBase(clone, clone.loadRefs(), "refs/remotes/origin/master"), QString("refs/remotes/origin/main"));
    }

    void store() {
        test::TestRepo r;
        r.commit("Base", {{"f", "1\n"}});
        r.git({"branch", "topic"});
        r.git({"branch", "other"});
        Repository repo = r.open();
        QCOMPARE(Reviews::storePath(repo), QDir(repo.path()).filePath("gitq/reviews.json"));
        QVERIFY(Reviews::load(repo, "refs/heads/topic") == ReviewState());

        ReviewState s;
        s.base = "refs/heads/master";
        s.viewed = {{"a.c", "1234"}, {"dir/b c.txt", "5678"}};
        QString error;
        QVERIFY2(Reviews::save(repo, "refs/heads/topic", s, &error), qPrintable(error));
        QVERIFY(QFile::exists(QDir(repo.path()).filePath("gitq/reviews.json")));
        ReviewState o;
        o.base = "refs/heads/topic";
        QVERIFY(Reviews::save(repo, "refs/heads/other", o));
        QVERIFY(Reviews::load(repo, "refs/heads/topic") == s);
        QVERIFY(Reviews::load(repo, "refs/heads/other") == o);

        // An empty review is removed; the others stay.
        QVERIFY(Reviews::save(repo, "refs/heads/other", ReviewState()));
        QVERIFY(Reviews::load(repo, "refs/heads/other") == ReviewState());
        QVERIFY(Reviews::load(repo, "refs/heads/topic") == s);
        QVERIFY(!r.git({"status", "--porcelain"}).contains("gitq"));   // inside .git: not a change

        // A linked work tree shares them.
        const QString wt = r.path() + "-wt";
        r.git({"worktree", "add", "-q", wt, "other"});
        Repository linked = Repository::open(wt);
        QVERIFY(linked.path() != repo.path());
        QCOMPARE(QFileInfo(Reviews::storePath(linked)).canonicalFilePath(), QFileInfo(Reviews::storePath(repo)).canonicalFilePath());
        QVERIFY(Reviews::load(linked, "refs/heads/topic") == s);
        r.git({"worktree", "remove", "--force", wt});

        // A damaged file reads as no reviews, and is replaced on the next save.
        QFile f(Reviews::storePath(repo));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("{not json");
        f.close();
        QVERIFY(Reviews::load(repo, "refs/heads/topic") == ReviewState());
        QVERIFY(Reviews::save(repo, "refs/heads/topic", s));
        QVERIFY(Reviews::load(repo, "refs/heads/topic") == s);
    }
};

QTEST_GUILESS_MAIN(TestReview)
#include "tst_review.moc"
