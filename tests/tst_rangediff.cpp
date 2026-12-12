// Range diffs: the pairs match git range-diff's, the patches and their diffs read as git's do.
#include "TestRepo.h"
#include "git/RangeDiff.h"

#include <QRegularExpression>

using namespace gitq;

class TestRangeDiff : public QObject {
    Q_OBJECT
    LibGit2Init init;

    // topic (A, B, C, D on "base") rebased onto master (which gained M): A unchanged, B changed, C
    // dropped, D unchanged, E added. topic@{1} is the old version.
    // main.c with x and y far apart, so changing one doesn't conflict with the other.
    static QByteArray mainC(int x, int y) {
        QByteArray s = "int main;\nint x = " + QByteArray::number(x) + ";\n";
        for (int i = 0; i < 8; ++i) s += "int pad" + QByteArray::number(i) + ";\n";
        return s + "int y = " + QByteArray::number(y) + ";\n";
    }

    // topic (A, B, C, D on "base") rebased onto master (which gained M): A unchanged, B changed, C
    // dropped, D unchanged, E added. topic@{1} is the old version.
    static void makeRebase(test::TestRepo &r) {
        r.commit("base", {{"main.c", mainC(1, 1)}, {"README", "readme\n"}});
        r.git({"checkout", "-q", "-b", "topic"});
        r.commit("A: add a", {{"a.txt", "a\n"}});
        r.commit("B: change x", {{"main.c", mainC(2, 1)}});
        r.commit("C: debug output", {{"debug.txt", "debug\n"}});
        r.commit("D: change y", {{"main.c", mainC(2, 2)}});
        r.git({"checkout", "-q", "master"});
        r.commit("M: master moves on", {{"README", "readme 2\n"}});
        r.git({"checkout", "-q", "-b", "rebased"});
        r.m_tick++;
        r.git({"cherry-pick", "topic~3"});
        r.commit("B: change x", {{"main.c", mainC(5, 1)}});
        r.m_tick++;
        r.git({"cherry-pick", "topic"});
        r.commit("E: new test", {{"test.c", "test\n"}});
        r.git({"checkout", "-q", "topic"});
        r.git({"reset", "-q", "--hard", "rebased"});
        r.git({"checkout", "-q", "master"});
        r.git({"branch", "-q", "-D", "rebased"});
    }

    struct GitSection {
        QString pair;        // "<old>|<mark>|<new>", 0 for none, e.g. "2|!|2"
        QStringList body;    // the diff of a changed pair, without git's indent
    };

    // git range-diff's output.
    static QList<GitSection> gitRangeDiff(test::TestRepo &r, const QStringList &args) {
        static const QRegularExpression re(QStringLiteral("^\\s*(-|\\d+):\\s+[0-9a-f-]+ ([=!<>]) +(-|\\d+):\\s+[0-9a-f-]+ "));
        QList<GitSection> out;
        for (const QString &l : r.git(QStringList{"range-diff", "--no-color"} + args).split(QLatin1Char('\n'))) {
            const auto m = re.match(l);
            if (m.hasMatch()) {
                auto num = [](const QString &s) { return s == QLatin1String("-") ? QStringLiteral("0") : s; };
                out.append({num(m.captured(1)) + QLatin1Char('|') + m.captured(2) + QLatin1Char('|') + num(m.captured(3)), {}});
            } else if (l.startsWith(QLatin1String("    ")) && !out.isEmpty()) {
                out.last().body << l.mid(4);
            }
        }
        return out;
    }

    static QStringList pairsOf(const QList<GitSection> &sections) {
        QStringList out;
        for (const GitSection &s : sections) out << s.pair;
        return out;
    }

    static QStringList ourPairs(const RangeDiff &d) {
        static const char marks[] = {'=', '!', '<', '>'};
        QStringList out;
        for (const RangeDiffPair &p : d.pairs)
            out << QStringLiteral("%1|%2|%3").arg(p.oldIndex + 1).arg(QLatin1Char(marks[p.kind])).arg(p.newIndex + 1);
        return out;
    }

    // Our pairs are git's, and each changed pair's diff reads as git's.
    static void checkAgainstGit(test::TestRepo &r, const RangeDiff &d, const QStringList &gitArgs) {
        const QList<GitSection> git = gitRangeDiff(r, gitArgs);
        QCOMPARE(ourPairs(d), pairsOf(git));
        for (int k = 0; k < d.pairs.size(); ++k) {
            if (d.pairs[k].kind != RangeDiffPair::Changed) continue;
            const FileDiff *f = nullptr;
            for (const FileDiff &x : d.diff.files)
                if (x.path() == d.pairs[k].key) f = &x;
            QVERIFY(f);
            QVERIFY(!git[k].body.isEmpty());
            QCOMPARE(f->lines, git[k].body);
        }
    }

private slots:
    void pairsMatchGit() {
        test::TestRepo r;
        makeRebase(r);
        Repository repo = r.open();
        const Oid oldTip = Oid::fromHex(r.rev("topic@{1}")), newTip = Oid::fromHex(r.rev("topic"));
        const RefSet refs = repo.loadRefs();
        const RangeDiffBase base = RangeDiffs::autoBase(repo, refs, oldTip, newTip);
        QCOMPARE(base.names, QStringList({"master"}));   // topic itself holds the new version
        const RangeDiff d = RangeDiffs::compare(repo, oldTip, newTip, base.hide);
        QVERIFY2(d.error.isEmpty(), qPrintable(d.error));
        QCOMPARE(d.oldCommits.size(), 4);
        QCOMPARE(d.newCommits.size(), 4);
        // B changed too much to count as the same commit (git's creation factor of 60%).
        checkAgainstGit(r, d, {"master", "topic@{1}", "topic"});
        QCOMPARE(ourPairs(d), QStringList({"1|=|1", "2|<|0", "3|<|0", "0|>|2", "4|=|3", "0|>|4"}));
        QVERIFY(!d.truncated);
        // A section per pair that differs, named like git's header line, with the whole patch.
        QCOMPARE(d.diff.files.size(), 4);
        QCOMPARE(d.diff.files[0].status, QLatin1Char('D'));
        QCOMPARE(d.diff.files[0].path(), d.pairs[1].key);
        QCOMPARE(d.diff.files[0].title, QStringLiteral("2: %1 < -: ---------- B: change x").arg(d.oldCommits[1].id.shortHex(10)));
        QVERIFY(d.diff.files[0].lines.contains(QStringLiteral("-+int x = 2;")));
        QCOMPARE(d.diff.files[2].status, QLatin1Char('A'));
        QCOMPARE(d.diff.files[2].title, QStringLiteral("-: ---------- > 2: %1 B: change x").arg(d.newCommits[1].id.shortHex(10)));
        QVERIFY(d.diff.files[2].lines.contains(QStringLiteral("+    B: change x")));
        int added = 0, removed = 0;
        d.diff.files[2].countChanges(&added, &removed);
        QVERIFY(added > 0);
        QCOMPARE(removed, 0);

        // With a higher creation factor they pair, and the pair's diff shows how B changed.
        const RangeDiff d2 = RangeDiffs::compare(repo, oldTip, newTip, base.hide, 3, false, 100);
        checkAgainstGit(r, d2, {"--creation-factor=100", "master", "topic@{1}", "topic"});
        QCOMPARE(ourPairs(d2), QStringList({"1|=|1", "2|!|2", "3|<|0", "4|=|3", "0|>|4"}));
        const FileDiff &changed = d2.diff.files[0];
        QCOMPARE(changed.status, QLatin1Char('M'));
        QCOMPARE(changed.title, QStringLiteral("2: %1 ! 2: %2 B: change x")
                                    .arg(d2.oldCommits[1].id.shortHex(10), d2.newCommits[1].id.shortHex(10)));
        QVERIFY(changed.lines.contains(QStringLiteral("-+int x = 2;")));
        QVERIFY(changed.lines.contains(QStringLiteral("++int x = 5;")));
        QVERIFY(changed.lines.contains(QStringLiteral(" -int x = 1;")));
        QCOMPARE(changed.lines.first(), QStringLiteral("@@ main.c"));   // where in the patches, no line numbers

        // tip~depth of each commit, for labels.
        QCOMPARE(d.newCommits.last().depth, 0);
        QCOMPARE(d.newCommits.first().depth, 3);
        QCOMPARE(d.oldCommits[2].depth, 1);
    }

    void threeDotLikeGit() {
        // Without a base to leave out, both versions reach down to their merge base: as git's
        // "topic@{1}...topic", master's new commit shows as added.
        test::TestRepo r;
        makeRebase(r);
        Repository repo = r.open();
        const Oid oldTip = Oid::fromHex(r.rev("topic@{1}")), newTip = Oid::fromHex(r.rev("topic"));
        const Oid mb = repo.mergeBase(oldTip, newTip);
        const RangeDiff d = RangeDiffs::compare(repo, oldTip, newTip, {mb});
        checkAgainstGit(r, d, {"topic@{1}...topic"});
        QCOMPARE(d.newCommits.size(), 5);
    }

    void patchText() {
        test::TestRepo r;
        makeRebase(r);
        Repository repo = r.open();
        const QString text = RangeDiffs::patchText(repo, Oid::fromHex(r.rev("topic~2")));   // B: change x (new)
        QCOMPARE(text.split(QLatin1Char('\n')),
                 QStringList({" ## Metadata ##", "Author: Tester <tester@example.com>", "", " ## Commit message ##",
                              "    B: change x", "", " ## main.c ##", "@@", " int main;", "-int x = 1;", "+int x = 5;",
                              " int pad0;", " int pad1;", " int pad2;", ""}));
        // New and deleted files, renames, mode changes, functions.
        r.git({"checkout", "-q", "topic"});
        r.git({"mv", "a.txt", "b.txt"});
        r.git({"rm", "-q", "README"});
        r.write("new.txt", "n\n");
        QFile::setPermissions(QDir(r.path()).filePath("test.c"), QFile::permissions(QDir(r.path()).filePath("test.c")) |
                                                                     QFileDevice::ExeOwner);
        r.write("main.c", "int f(void)\n{\n    return 1;\n}\n\nint g(void)\n{\n    int a;\n    int b;\n    return 2;\n}\n");
        const QString c = r.commit("files\n\nThe body,  \nwith trailing spaces.   ");
        const QString t2 = RangeDiffs::patchText(repo, Oid::fromHex(c));
        const QStringList l2 = t2.split(QLatin1Char('\n'));
        QVERIFY2(l2.contains(QStringLiteral(" ## a.txt => b.txt ##")), qPrintable(t2));
        QVERIFY(l2.contains(QStringLiteral(" ## new.txt (new) ##")));
        QVERIFY(l2.contains(QStringLiteral(" ## README (deleted) ##")));
        QVERIFY(l2.contains(QStringLiteral(" ## test.c (mode change 100644 => 100755) ##")));
        QVERIFY(l2.contains(QStringLiteral("    The body,")));
        QVERIFY(l2.contains(QStringLiteral("    with trailing spaces.")));
        QVERIFY(!t2.contains(QStringLiteral("@@ -")));   // no line numbers
        // Every changed pair's diff matches git's: a hunk of g() changed, the message reworded.
        r.m_tick++;
        r.write("main.c", "int f(void)\n{\n    return 1;\n}\n\nint g(void)\n{\n    int a;\n    int b;\n    return 3;\n}\n");
        r.git({"commit", "-q", "-a", "--amend", "-m", "files, reworded"});
        const RangeDiff d = RangeDiffs::compare(repo, Oid::fromHex(r.rev("topic@{1}")), Oid::fromHex(r.rev("topic")),
                                                {Oid::fromHex(r.rev("topic~1"))});
        checkAgainstGit(r, d, {"topic~1", "topic@{1}", "topic"});
        QCOMPARE(ourPairs(d), QStringList({"1|!|1"}));
    }

    void amendOnSingleBranch() {
        // No other branch: a long shared history is left out from the merge base down.
        test::TestRepo r;
        for (int i = 0; i < 40; ++i) r.commit(QStringLiteral("c%1").arg(i), {{"f", QByteArray::number(i) + '\n'}});
        r.m_tick++;
        r.git({"commit", "-q", "--amend", "-m", "c39 reworded"});
        Repository repo = r.open();
        const Oid oldTip = Oid::fromHex(r.rev("master@{1}")), newTip = Oid::fromHex(r.rev("master"));
        const RangeDiffBase base = RangeDiffs::autoBase(repo, repo.loadRefs(), oldTip, newTip);
        QCOMPARE(base.names.size(), 1);
        QVERIFY(base.names.first().startsWith(QStringLiteral("merge base ")));
        const RangeDiff d = RangeDiffs::compare(repo, oldTip, newTip, base.hide);
        QCOMPARE(ourPairs(d), QStringList({"1|!|1"}));   // the same changes pair up whatever the message
        checkAgainstGit(r, d, {"master~1", "master@{1}", "master"});
        const QStringList &lines = d.diff.files.first().lines;
        QVERIFY(lines.contains(QStringLiteral("-    c39")));
        QVERIFY(lines.contains(QStringLiteral("+    c39 reworded")));
        QCOMPARE(lines.first(), QStringLiteral("@@ Metadata"));

        // A short shared history shows as unchanged commits.
        test::TestRepo s;
        s.commit("one", {{"f", "1\n"}});
        s.commit("two", {{"f", "2\n"}});
        s.m_tick++;
        s.git({"commit", "-q", "--amend", "-m", "two reworded"});
        Repository repo2 = s.open();
        const Oid o2 = Oid::fromHex(s.rev("master@{1}")), n2 = Oid::fromHex(s.rev("master"));
        const RangeDiffBase base2 = RangeDiffs::autoBase(repo2, repo2.loadRefs(), o2, n2);
        QVERIFY(base2.hide.isEmpty());
        QCOMPARE(ourPairs(RangeDiffs::compare(repo2, o2, n2, base2.hide)), QStringList({"1|=|1", "2|!|2"}));
    }

    void truncated() {
        test::TestRepo r;
        QStringList ids;
        for (int i = 0; i < 4; ++i) ids << r.commit(QStringLiteral("c%1").arg(i), {{"f", QByteArray::number(i) + '\n'}});
        Repository repo = r.open();
        bool cut = false;
        const QList<RangeDiffCommit> s = RangeDiffs::series(repo, Oid::fromHex(ids.last()), {}, 2, &cut);
        QVERIFY(cut);
        QCOMPARE(s.size(), 2);   // the newest two, oldest first
        QCOMPARE(s[0].id.hex(), ids[2]);
        QCOMPARE(s[1].id.hex(), ids[3]);
        QCOMPARE(s[1].depth, 0);
        QCOMPARE(s[0].depth, 1);
    }

    void assignment() {
        // Rows to columns at the least total cost: 1 + 2 + 2.
        const QList<qint64> cost = {4, 1, 3,
                                    2, 0, 5,
                                    3, 2, 2};
        QCOMPARE(RangeDiffs::assignment(cost, 3), QList<int>({1, 0, 2}));
        QCOMPARE(RangeDiffs::assignment({7}, 1), QList<int>({0}));
        QVERIFY(RangeDiffs::assignment({}, 0).isEmpty());
        // Large "not allowed" costs don't overflow.
        const qint64 big = qint64(1) << 30;
        QCOMPARE(RangeDiffs::assignment({big, 0, 0, big}, 2), QList<int>({1, 0}));
    }
};

QTEST_GUILESS_MAIN(TestRangeDiff)
#include "tst_rangediff.moc"
