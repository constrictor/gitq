#include "TestRepo.h"
#include "git/DiffEngine.h"
#include "git/LogLoader.h"

#include <QTemporaryDir>

using namespace gitq;

namespace {
// Hunk lines (from the first "@@") of every file, to compare with git's output.
QStringList hunks(const QStringList &lines) {
    QStringList out;
    bool in = false;
    for (const QString &l : lines) {
        if (l.startsWith("diff ")) in = false;
        if (l.startsWith("@@")) in = true;
        if (in) out << l;
    }
    return out;
}

QStringList allHunks(const DiffResult &d) {
    QStringList out;
    for (const FileDiff &f : d.files) out << hunks(f.lines);
    return out;
}
// Superproject `r` with the submodule `sub` at lib/sub: "add sub" records s1, "bump sub" moves
// it to s3 (s2 changes x.c, s3 adds z.c) and changes main.c.
struct SubmoduleFixture {
    test::TestRepo sub, r;
    QString s1, s2, s3, addSub, bump;
    SubmoduleFixture() {
        s1 = sub.commit("s1", {{"x.c", "1\n2\n3\n"}, {"y.c", "y\n"}});
        r.commit("init", {{"main.c", "m\n"}});
        r.addSubmodule(sub.path(), "lib/sub");
        addSub = r.commit("add sub");
        s2 = sub.commit("s2", {{"x.c", "1\ntwo\n3\n"}});
        s3 = sub.commit("s3", {{"z.c", "z\n"}});
        r.moveSubmodule("lib/sub", s3);
        bump = r.commit("bump sub", {{"main.c", "m2\n"}});
    }
};

QStringList paths(const DiffResult &d) {
    QStringList out;
    for (const FileDiff &f : d.files) out << f.path();
    return out;
}

} // namespace

class TestDiffEngine : public QObject {
    Q_OBJECT
    LibGit2Init init;
private slots:
    void simpleDiffMatchesGit() {
        test::TestRepo r;
        r.commit("a", {{"f.txt", "1\n2\n3\n4\n5\n6\n7\n8\n9\n10\n"}, {"g.txt", "g\n"}});
        QString b = r.commit("b", {{"f.txt", "1\n2\nthree\n4\n5\n6\n7\n8\nnine\n10\n"}, {"h.txt", "new\n"}});
        Repository repo = r.open();
        DiffResult d = DiffEngine::diffCommit(repo, Oid::fromHex(b), DiffOptions());
        QVERIFY(d.error.isEmpty());
        QCOMPARE(d.files.size(), 2);
        QCOMPARE(d.files[0].path(), QString("f.txt"));
        QCOMPARE(d.files[1].status, QChar('A'));
        QStringList want = hunks(r.git({"diff-tree", "-p", "--no-color", b}).split('\n', Qt::SkipEmptyParts));
        QCOMPARE(allHunks(d), want);

        DiffOptions o;
        o.context = 1;
        d = DiffEngine::diffCommit(repo, Oid::fromHex(b), o);
        want = hunks(r.git({"diff-tree", "-p", "-U1", "--no-color", b}).split('\n', Qt::SkipEmptyParts));
        QCOMPARE(allHunks(d), want);

        o.paths = {"h.txt"};
        d = DiffEngine::diffCommit(repo, Oid::fromHex(b), o);
        QCOMPARE(d.files.size(), 1);
    }

    void lineCompareMatchesGit() {
        // Each option changes the diff, the same way as git's (hunk staging looks the hunks up in
        // git's diff).
        const QByteArray frob = "#include <stdio.h>\n\n// Frobs foo heartily\nint frobnitz(int foo)\n{\n    int i;\n"
                                "    for(i = 0; i < 10; i++)\n    {\n        printf(\"Your answer is: \");\n"
                                "        printf(\"%d\\n\", foo);\n    }\n}\n\nint fact(int n)\n{\n    if(n > 1)\n    {\n"
                                "        return fact(n-1) * n;\n    }\n    return 1;\n}\n\nint main(int argc, char **argv)\n"
                                "{\n    frobnitz(fact(10));\n}\n";
        const QByteArray fib = "#include <stdio.h>\n\nint fib(int n)\n{\n    if(n > 2)\n    {\n"
                               "        return fib(n-1) + fib(n-2);\n    }\n    return 1;\n}\n\n// Frobs foo heartily\n"
                               "int frobnitz(int foo)\n{\n    int i;\n    for(i = 0; i < 10; i++)\n    {\n"
                               "        printf(\"%d\\n\", foo);\n    }\n}\n\nint main(int argc, char **argv)\n{\n"
                               "    frobnitz(fib(10));\n}\n";
        QByteArray lines, blankAndChange;
        for (int i = 1; i <= 20; ++i) {
            lines += QByteArray::number(i) + '\n';
            blankAndChange += (i == 15 ? QByteArray("fifteen") : QByteArray::number(i)) + '\n' + (i == 2 ? "\n" : "");
        }
        test::TestRepo r;
        r.commit("a", {{"blank.txt", lines}, {"ih.txt", "1\n2\na\n\nb\n3\n4\n"}, {"p.c", frob},
                       {"ws.txt", "a b\nkeep\n4\nx\n"}});
        const QString b = r.commit("b", {{"blank.txt", blankAndChange}, {"ih.txt", "1\n2\na\n\nb\na\n\nb\n3\n4\n"},
                                         {"p.c", fib}, {"ws.txt", "ab\nkeep\n4  \nx2\n"}});
        Repository repo = r.open();
        auto diff = [&](const LineCompare &c) {
            DiffOptions o;
            o.compare = c;
            return DiffEngine::diffCommit(repo, Oid::fromHex(b), o);
        };
        auto fileHunks = [](const DiffResult &d, const QString &path) {
            for (const FileDiff &f : d.files)
                if (f.path() == path) return hunks(f.lines);
            return QStringList();
        };
        auto changed = [&](const DiffResult &d, const QString &path) {
            QStringList out;
            for (const QString &l : fileHunks(d, path))
                if (l.startsWith('-') || l.startsWith('+')) out << l;
            return out;
        };
        LineCompare c;
        const DiffResult plain = diff(c);
        QCOMPARE(changed(plain, "ws.txt"), (QStringList{"-a b", "+ab", "-4", "-x", "+4  ", "+x2"}));
        const QStringList blankHunks = fileHunks(plain, "blank.txt");
        QCOMPARE(std::count_if(blankHunks.cbegin(), blankHunks.cend(), [](const QString &l) { return l.startsWith("@@"); }), 2);
        const QList<std::pair<LineCompare, QStringList>> cases = [] {
            QList<std::pair<LineCompare, QStringList>> out;
            LineCompare x;
            x.ignoreAllSpace = true;
            out.append({x, {"-x", "+x2"}});
            x = {};
            x.ignoreSpaceChange = true;
            out.append({x, {"-a b", "+ab", "-x", "+x2"}});
            x = {};
            x.ignoreSpaceAtEol = true;
            out.append({x, {"-a b", "+ab", "-x", "+x2"}});
            x = {};
            x.ignoreBlankLines = true;
            out.append({x, {}});
            x = {};
            x.algorithm = LineCompare::Patience;
            out.append({x, {}});
            x = {};
            x.algorithm = LineCompare::Minimal;
            out.append({x, {}});
            x = {};
            x.indentHeuristic = true;
            out.append({x, {}});
            return out;
        }();
        for (const auto &[compare, wsChanged] : cases) {
            const DiffResult d = diff(compare);
            QVERIFY(d.error.isEmpty());
            QStringList args = {"diff-tree", "-p", "--no-color"};
            args << compare.gitArgs() << b;
            const QStringList want = hunks(r.git(args).split('\n', Qt::SkipEmptyParts));
            QCOMPARE(allHunks(d), want);
            if (!wsChanged.isEmpty()) QCOMPARE(changed(d, "ws.txt"), wsChanged);
        }
        // Blank lines: only the hunk with the other change; patience and the indent heuristic
        // match up the lines differently.
        LineCompare blank;
        blank.ignoreBlankLines = true;
        QCOMPARE(changed(diff(blank), "blank.txt"), (QStringList{"-15", "+fifteen"}));
        LineCompare patience;
        patience.algorithm = LineCompare::Patience;
        QVERIFY(changed(plain, "p.c").contains("-// Frobs foo heartily"));
        QVERIFY(!changed(diff(patience), "p.c").contains("-// Frobs foo heartily"));
        LineCompare indent;
        indent.indentHeuristic = true;
        QVERIFY(fileHunks(diff(indent), "ih.txt") != fileHunks(plain, "ih.txt"));
    }

    void combinedDiffMatchesGit() {
        test::TestRepo r;
        r.commit("base", {{"f.txt", "a\nb\nc\nd\ne\n"}});
        r.git({"checkout", "-q", "-b", "side"});
        r.commit("side", {{"f.txt", "a\nB-side\nc\nd\ne\n"}});
        r.git({"checkout", "-q", "master"});
        r.commit("main", {{"f.txt", "a\nB-main\nc\nd\ne\n"}});
        r.git({"merge", "-q", "side"}, false);   // conflicts
        r.write("f.txt", "a\nB-resolved\nc\nd\ne\n");
        r.git({"add", "f.txt"});
        r.m_tick++;
        r.git({"commit", "-q", "-m", "merge"});
        QString m = r.rev("HEAD");
        Repository repo = r.open();
        DiffResult d = DiffEngine::diffCommit(repo, Oid::fromHex(m), DiffOptions());
        QCOMPARE(d.files.size(), 1);
        QCOMPARE(d.files[0].numParents, 2);
        QStringList want = hunks(r.git({"diff-tree", "--cc", "-p", "--no-color", m}).split('\n', Qt::SkipEmptyParts));
        QCOMPARE(hunks(d.files[0].lines), want);
    }

    void cleanMergeHasNoCombinedDiff() {
        test::TestRepo r;
        r.commit("base", {{"f.txt", "a\n"}, {"g.txt", "g\n"}});
        r.git({"checkout", "-q", "-b", "side"});
        r.commit("side", {{"f.txt", "a2\n"}});
        r.git({"checkout", "-q", "master"});
        r.commit("main", {{"g.txt", "g2\n"}});
        r.m_tick++;
        r.git({"merge", "-q", "--no-edit", "side"});
        Repository repo = r.open();
        DiffResult d = DiffEngine::diffCommit(repo, Oid::fromHex(r.rev("HEAD")), DiffOptions());
        QVERIFY(d.files.isEmpty());
    }

    void localChanges() {
        test::TestRepo r;
        r.commit("a", {{"f.txt", "1\n"}, {"g.txt", "g\n"}});
        r.write("f.txt", "2\n");
        r.write("g.txt", "staged\n");
        r.git({"add", "g.txt"});
        Repository repo = r.open();
        DiffResult wd = DiffEngine::diffCommit(repo, Oid::workdirId(), DiffOptions());
        QCOMPARE(wd.files.size(), 1);
        QCOMPARE(wd.files[0].path(), QString("f.txt"));
        DiffResult idx = DiffEngine::diffCommit(repo, Oid::indexId(), DiffOptions());
        QCOMPARE(idx.files.size(), 1);
        QCOMPARE(idx.files[0].path(), QString("g.txt"));
        DiffResult rev = DiffEngine::diffBetween(repo, Oid::indexId(), Oid::fromHex(r.rev("HEAD")), DiffOptions());
        QCOMPARE(rev.files.size(), 1);
        QVERIFY(rev.files[0].lines.contains("-staged"));
    }

    void fileVersions() {
        auto numbered = [](int n, int changed = 0) {
            QByteArray t;
            for (int i = 1; i <= n; ++i) t += (i == changed ? "changed " : "line ") + QByteArray::number(i) + '\n';
            return t;
        };
        auto lines = [](const QByteArray &t) { return QString::fromUtf8(t).split('\n', Qt::SkipEmptyParts); };
        test::TestRepo r;
        r.commit("base", {{"f.txt", numbered(50)}, {"old.txt", numbered(40)}});
        r.git({"mv", "old.txt", "new.txt"});
        const QString id = r.commit("change", {{"f.txt", numbered(50, 25)}, {"new.txt", numbered(40, 2)}});
        Repository repo = r.open();
        DiffResult d = DiffEngine::diffCommit(repo, Oid::fromHex(id), DiffOptions());
        QCOMPARE(d.context, 3);
        QCOMPARE(paths(d), (QStringList{"f.txt", "new.txt"}));
        QStringList oldLines, newLines;
        QVERIFY(DiffEngine::fileVersions(repo, d, d.files[0], &oldLines, &newLines));
        QCOMPARE(oldLines, lines(numbered(50)));
        QCOMPARE(newLines, lines(numbered(50, 25)));
        // A renamed file: the old version by its old path.
        QCOMPARE(d.files[1].status, QChar('R'));
        QVERIFY(DiffEngine::fileVersions(repo, d, d.files[1], &oldLines, &newLines));
        QCOMPARE(oldLines, lines(numbered(40)));
        QCOMPARE(newLines, lines(numbered(40, 2)));

        // The work tree: the new version is the file on disk.
        r.write("f.txt", numbered(50, 10));
        d = DiffEngine::diffCommit(repo, Oid::workdirId(), DiffOptions());
        QCOMPARE(paths(d), QStringList{"f.txt"});
        QVERIFY(d.files[0].newWorkdir);
        QVERIFY(DiffEngine::fileVersions(repo, d, d.files[0], &oldLines, &newLines));
        QCOMPARE(oldLines, lines(numbered(50, 25)));
        QCOMPARE(newLines, lines(numbered(50, 10)));

        // A combined diff has no two versions.
        FileDiff merge = d.files[0];
        merge.numParents = 2;
        QVERIFY(!DiffEngine::fileVersions(repo, d, merge, &oldLines, &newLines));
        QVERIFY(oldLines.isEmpty() && newLines.isEmpty());
    }

    void fileVersionsInSubmodule() {
        SubmoduleFixture fx;
        Repository repo = fx.r.open();
        DiffOptions o;
        o.submodules = DiffOptions::SubmoduleDiff;
        DiffResult d = DiffEngine::diffCommit(repo, Oid::fromHex(fx.bump), o);
        QCOMPARE(d.files[1].path(), QString("lib/sub/x.c"));
        QStringList oldLines, newLines;
        QVERIFY(DiffEngine::fileVersions(repo, d, d.files[1], &oldLines, &newLines));
        QCOMPARE(oldLines, (QStringList{"1", "2", "3"}));
        QCOMPARE(newLines, (QStringList{"1", "two", "3"}));
        // Added: no old version.
        QCOMPARE(d.files[2].path(), QString("lib/sub/z.c"));
        QVERIFY(DiffEngine::fileVersions(repo, d, d.files[2], &oldLines, &newLines));
        QVERIFY(oldLines.isEmpty());
        QCOMPARE(newLines, QStringList{"z"});
        // The submodule's work tree.
        fx.r.write("lib/sub/x.c", "1\ntwo\nthree\n");
        d = DiffEngine::diffCommit(repo, Oid::workdirId(), o);
        QCOMPARE(paths(d), (QStringList{"lib/sub", "lib/sub/x.c"}));
        QVERIFY(DiffEngine::fileVersions(repo, d, d.files[1], &oldLines, &newLines));
        QCOMPARE(oldLines, (QStringList{"1", "two", "3"}));
        QCOMPARE(newLines, (QStringList{"1", "two", "three"}));
        // The submodule entry itself has no versions.
        QVERIFY(!DiffEngine::fileVersions(repo, d, d.files[0], &oldLines, &newLines));
    }

    void treeAndContents() {
        test::TestRepo r;
        QString a = r.commit("a", {{"dir/x.txt", "x\n"}, {"y.txt", "y\n"}});
        Repository repo = r.open();
        QStringList files = DiffEngine::treeFiles(repo, Oid::fromHex(a));
        QCOMPARE(files, (QStringList{"dir/x.txt", "y.txt"}));
        QCOMPARE(DiffEngine::fileContents(repo, Oid::fromHex(a), "dir/x.txt"), QByteArray("x\n"));
    }

    void submoduleSummary() {
        SubmoduleFixture fx;
        Repository repo = fx.r.open();
        DiffResult d = DiffEngine::diffCommit(repo, Oid::fromHex(fx.bump), DiffOptions());
        QCOMPARE(paths(d), (QStringList{"lib/sub", "main.c"}));
        QCOMPARE(d.files[0].submodule, 0);
        QCOMPARE(d.submodules.size(), 1);
        const SubmoduleChange &s = d.submodules[0];
        QCOMPARE(s.oldId, Oid::fromHex(fx.s1));
        QCOMPARE(s.newId, Oid::fromHex(fx.s3));
        QVERIFY(!s.detailed);
        QVERIFY(s.added.isEmpty());
        QVERIFY(d.files[0].lines.contains("+Subproject commit " + fx.s3));
    }

    void submoduleLog() {
        SubmoduleFixture fx;
        Repository repo = fx.r.open();
        DiffOptions o;
        o.submodules = DiffOptions::SubmoduleLog;
        DiffResult d = DiffEngine::diffCommit(repo, Oid::fromHex(fx.bump), o);
        QCOMPARE(paths(d), (QStringList{"lib/sub", "main.c"}));
        const SubmoduleChange &s = d.submodules[0];
        QVERIFY(s.detailed);
        QVERIFY(!s.expanded);
        QVERIFY(s.expandable);
        QVERIFY(s.notes.isEmpty());
        QCOMPARE(s.status, QChar('M'));
        QVERIFY(!s.repoPath.isEmpty());
        QCOMPARE(s.added, (QList<CommitLink>{{Oid::fromHex(fx.s3), "s3"}, {Oid::fromHex(fx.s2), "s2"}}));
        QVERIFY(s.removed.isEmpty());

        // Expanding it adds its file changes, as paths in the superproject.
        o.expandSubmodules = {"lib/sub"};
        d = DiffEngine::diffCommit(repo, Oid::fromHex(fx.bump), o);
        QCOMPARE(paths(d), (QStringList{"lib/sub", "lib/sub/x.c", "lib/sub/z.c", "main.c"}));
        QVERIFY(d.submodules[0].expanded);
        QCOMPARE(d.files[1].inSubmodule, QString("lib/sub"));
        QCOMPARE(d.files[2].status, QChar('A'));
        QVERIFY(d.files[3].inSubmodule.isEmpty());
        QVERIFY(d.files[1].lines.contains("--- a/lib/sub/x.c"));
        QStringList want = hunks(fx.sub.git({"diff", "--no-color", fx.s1, fx.s3, "--", "x.c"}).split('\n', Qt::SkipEmptyParts));
        QCOMPARE(hunks(d.files[1].lines), want);
        QCOMPARE(d.submoduleFor("lib/sub/x.c")->path, QString("lib/sub"));
        QCOMPARE(d.submoduleFor("lib/sub")->path, QString("lib/sub"));
        QVERIFY(!d.submoduleFor("main.c"));

        // Full diff mode expands every submodule; path limits apply inside it.
        o.expandSubmodules.clear();
        o.submodules = DiffOptions::SubmoduleDiff;
        d = DiffEngine::diffCommit(repo, Oid::fromHex(fx.bump), o);
        QCOMPARE(paths(d), (QStringList{"lib/sub", "lib/sub/x.c", "lib/sub/z.c", "main.c"}));
        o.paths = {"lib/sub/x.c"};
        d = DiffEngine::diffCommit(repo, Oid::fromHex(fx.bump), o);
        QCOMPARE(paths(d), (QStringList{"lib/sub", "lib/sub/x.c"}));

        // Moving it back is a rewind.
        fx.r.moveSubmodule("lib/sub", fx.s2);
        QString rewind = fx.r.commit("rewind sub");
        o = DiffOptions();
        o.submodules = DiffOptions::SubmoduleLog;
        d = DiffEngine::diffCommit(repo, Oid::fromHex(rewind), o);
        QVERIFY(d.submodules[0].added.isEmpty());
        QCOMPARE(d.submodules[0].removed, (QList<CommitLink>{{Oid::fromHex(fx.s3), "s3"}}));

        // Adding a submodule lists no commits and is not expanded.
        o.submodules = DiffOptions::SubmoduleDiff;
        d = DiffEngine::diffCommit(repo, Oid::fromHex(fx.addSub), o);
        QCOMPARE(paths(d), (QStringList{".gitmodules", "lib/sub"}));
        QCOMPARE(d.submodules[0].status, QChar('A'));
        QVERIFY(d.submodules[0].oldId.isNull());
        QVERIFY(!d.submodules[0].expandable);
        QVERIFY(!d.submodules[0].expanded);
    }

    void submoduleLocalChanges() {
        SubmoduleFixture fx;
        Repository repo = fx.r.open();
        bool index = false, workdir = false;
        repo.localChanges(&index, &workdir);
        QVERIFY(!index && !workdir);
        fx.r.write("lib/sub/y.c", "y changed\n");
        repo.localChanges(&index, &workdir);
        QVERIFY(workdir);
        DiffOptions o;
        o.submodules = DiffOptions::SubmoduleDiff;
        DiffResult d = DiffEngine::diffCommit(repo, Oid::workdirId(), o);
        QCOMPARE(paths(d), (QStringList{"lib/sub", "lib/sub/y.c"}));
        QVERIFY(d.submodules[0].newIsWorkdir);
        QVERIFY(d.submodules[0].notes.contains("modified content"));
        QVERIFY(d.files[1].lines.contains("+y changed"));
    }

    void submoduleNotCheckedOut() {
        SubmoduleFixture fx;
        QTemporaryDir dir;
        const QString clone = dir.filePath("clone");
        fx.r.git({"clone", "-q", fx.r.path(), clone});
        Repository repo = Repository::open(clone);
        DiffOptions o;
        o.submodules = DiffOptions::SubmoduleDiff;
        DiffResult d = DiffEngine::diffCommit(repo, Oid::fromHex(fx.bump), o);
        QCOMPARE(paths(d), (QStringList{"lib/sub", "main.c"}));
        QVERIFY(d.submodules[0].repoPath.isEmpty());
        QVERIFY(d.submodules[0].notes.contains("submodule not checked out"));
        QVERIFY(!d.submodules[0].expandable);
    }

    void submoduleMerge() {
        SubmoduleFixture fx;
        QString s4 = fx.sub.commit("s4", {{"w.c", "w\n"}});
        fx.r.git({"checkout", "-q", "-b", "side", fx.addSub});
        fx.r.git({"-C", "lib/sub", "checkout", "-q", fx.s2});
        fx.r.commit("side moves sub");
        fx.r.git({"checkout", "-q", "master"});
        fx.r.git({"-C", "lib/sub", "checkout", "-q", fx.s3});
        fx.r.git({"merge", "-q", "-s", "ours", "--no-commit", "side"});
        fx.r.moveSubmodule("lib/sub", s4);
        QString merge = fx.r.commit("merge side");
        Repository repo = fx.r.open();
        DiffOptions o;
        QVERIFY(DiffEngine::diffCommit(repo, Oid::fromHex(merge), o).files.isEmpty());
        o.submodules = DiffOptions::SubmoduleDiff;
        DiffResult d = DiffEngine::diffCommit(repo, Oid::fromHex(merge), o);
        QCOMPARE(paths(d), (QStringList{"lib/sub"}));
        QCOMPARE(d.files[0].numParents, 2);
        QCOMPARE(d.submodules[0].oldId, Oid::fromHex(fx.s3));
        QCOMPARE(d.submodules[0].added, (QList<CommitLink>{{Oid::fromHex(s4), "s4"}}));
        QVERIFY(!d.submodules[0].expandable);
        QVERIFY(!d.submodules[0].expanded);
    }

    void submoduleTreeAndContents() {
        SubmoduleFixture fx;
        Repository repo = fx.r.open();
        const Oid bump = Oid::fromHex(fx.bump);
        QCOMPARE(DiffEngine::treeFiles(repo, bump), (QStringList{".gitmodules", "lib/sub", "main.c"}));
        QCOMPARE(DiffEngine::treeFiles(repo, bump, true),
                 (QStringList{".gitmodules", "lib/sub/x.c", "lib/sub/y.c", "lib/sub/z.c", "main.c"}));
        QCOMPARE(DiffEngine::treeFiles(repo, Oid::indexId(), true),
                 (QStringList{".gitmodules", "lib/sub/x.c", "lib/sub/y.c", "lib/sub/z.c", "main.c"}));
        bool found = false;
        QCOMPARE(DiffEngine::fileContents(repo, bump, "lib/sub/x.c", &found), QByteArray("1\ntwo\n3\n"));
        QVERIFY(found);
        QCOMPARE(DiffEngine::fileContents(repo, Oid::fromHex(fx.addSub), "lib/sub/x.c"), QByteArray("1\n2\n3\n"));
        QCOMPARE(DiffEngine::fileContents(repo, Oid::indexId(), "lib/sub/z.c"), QByteArray("z\n"));
        DiffEngine::fileContents(repo, Oid::fromHex(fx.addSub), "lib/sub/z.c", &found);
        QVERIFY(!found);

        SubmoduleLocation loc;
        QVERIFY(DiffEngine::locateInSubmodule(repo, bump, "lib/sub/x.c", &loc));
        QCOMPARE(loc.prefix, QString("lib/sub"));
        QCOMPARE(loc.path, QString("x.c"));
        QCOMPARE(loc.commit, Oid::fromHex(fx.s3));
        QCOMPARE(Repository::open(loc.repoPath).resolveCommit("HEAD"), Oid::fromHex(fx.s3));
        QVERIFY(DiffEngine::locateInSubmodule(repo, Oid::fromHex(fx.addSub), "lib/sub", &loc));
        QCOMPARE(loc.commit, Oid::fromHex(fx.s1));
        QVERIFY(loc.path.isEmpty());
        QVERIFY(DiffEngine::locateInSubmodule(repo, Oid::workdirId(), "lib/sub/x.c", &loc));
        QVERIFY(loc.commit.isWorkdir());
        QVERIFY(!DiffEngine::locateInSubmodule(repo, bump, "main.c", &loc));
    }

    void submodulePathFilter() {
        SubmoduleFixture fx;
        Repository repo = fx.r.open();
        auto tree = [&](const QString &rev) {
            git_tree *t = nullptr;
            CommitPtr c = repo.lookupCommit(Oid::fromHex(fx.r.rev(rev)));
            git_commit_tree(&t, c.get());
            return TreePtr(t);
        };
        TreePtr bump = tree(fx.bump), before = tree(fx.addSub), init = tree("HEAD~2");
        PathFilter inside(repo.raw(), {"lib/sub/x.c"});
        QVERIFY(!inside.treeSame(bump.get(), before.get()));   // the commit moving the submodule
        QVERIFY(!inside.treeSame(before.get(), init.get()));   // the commit adding it
        PathFilter other(repo.raw(), {"main.c"});
        QVERIFY(other.treeSame(before.get(), init.get()));
    }

    void imageSides() {
        test::TestRepo r;
        // Not real images: the engine only reads the bytes; the diff view decodes them.
        const QByteArray v1("\x89PNG\r\n\x1a\n\0\0one", 15), v2("\x89PNG\r\n\x1a\n\0\0two!", 16);
        r.commit("a", {{"pic.png", v1}, {"notes.txt", "n\n"}});
        const QString b = r.commit("b", {{"pic.png", v2}, {"notes.txt", "n2\n"}, {"new.svg", "<svg/>\n"}});
        Repository repo = r.open();
        // Off unless asked for.
        DiffResult d = DiffEngine::diffCommit(repo, Oid::fromHex(b), DiffOptions());
        for (const FileDiff &f : d.files) QVERIFY(!f.image && f.oldContents.isEmpty() && f.newContents.isEmpty());

        DiffOptions o;
        o.images = true;
        d = DiffEngine::diffCommit(repo, Oid::fromHex(b), o);
        QCOMPARE(paths(d), (QStringList{"new.svg", "notes.txt", "pic.png"}));
        QVERIFY(d.files[0].image);
        QVERIFY(d.files[0].oldContents.isEmpty());   // added
        QCOMPARE(d.files[0].newContents, QByteArray("<svg/>\n"));
        QVERIFY(!d.files[0].binary);   // SVG is text: its lines are there too
        QVERIFY(!d.files[0].lines.isEmpty());
        QVERIFY(!d.files[1].image);
        QVERIFY(d.files[2].image && d.files[2].binary);
        QCOMPARE(d.files[2].oldContents, v1);
        QCOMPARE(d.files[2].newContents, v2);

        // Work tree and index: the new side is the file on disk or the staged blob.
        const QByteArray v3("\x89PNG\r\n\x1a\n\0\0three", 17), v4("\x89PNG\r\n\x1a\n\0\0four", 16);
        r.write("pic.png", v3);
        r.git({"add", "pic.png"});
        r.write("pic.png", v4);
        QFile::remove(r.path() + "/new.svg");
        d = DiffEngine::diffCommit(repo, Oid::workdirId(), o);
        QCOMPARE(paths(d), (QStringList{"new.svg", "pic.png"}));
        QCOMPARE(d.files[0].status, QChar('D'));
        QCOMPARE(d.files[0].oldContents, QByteArray("<svg/>\n"));
        QVERIFY(d.files[0].newContents.isEmpty());
        QCOMPARE(d.files[1].oldContents, v3);
        QCOMPARE(d.files[1].newContents, v4);
        d = DiffEngine::diffCommit(repo, Oid::indexId(), o);
        QCOMPARE(paths(d), (QStringList{"pic.png"}));
        QCOMPARE(d.files[0].oldContents, v2);
        QCOMPARE(d.files[0].newContents, v3);
    }

    void imagePaths() {
        for (const char *p : {"a.png", "dir/b.JPG", "c.jpeg", "d.gif", "e.svg", "f.webp", "g.bmp", "h.ico"})
            QVERIFY2(DiffEngine::isImagePath(p), p);
        for (const char *p : {"a.txt", "png", "b.png.orig", "c.pdf", "dir.png/x.c", ""})
            QVERIFY2(!DiffEngine::isImagePath(p), p);
    }

    void markdownSides() {
        test::TestRepo r;
        const QByteArray pic1("\x89PNG\r\n\x1a\n\0\0one", 15), pic2("\x89PNG\r\n\x1a\n\0\0two!", 16);
        const QByteArray top("\x89PNG\r\n\x1a\n\0\0top", 15);
        const QByteArray v1 = "# Doc\n\n![a](img/a.png)\n\ntext\n";
        r.commit("a", {{"docs/guide.md", v1}, {"docs/img/a.png", pic1}, {"logo.png", top}, {"docs/notes.txt", "n\n"}});
        // The changed paragraph shows pictures: relative, rooted, by reference, from the web, missing.
        const QByteArray v2 = "# Doc\n\n![a](img/a.png)\n\ntext ![b](./img/a.png) <img src=\"/logo.png\" width=20>\n"
                              "![c][ref] ![web](https://example.com/x.png) ![gone](img/none.png)\n"
                              "![up](../logo.png) [link](img/a.png)\n\n[ref]: <img/a.png>\n";
        const QString b = r.commit("b", {{"docs/guide.md", v2}, {"docs/notes.txt", "n2\n"}});
        Repository repo = r.open();
        DiffResult d = DiffEngine::diffCommit(repo, Oid::fromHex(b), DiffOptions());
        for (const FileDiff &f : d.files) QVERIFY(!f.markdown && f.oldContents.isEmpty());

        DiffOptions o;
        o.markdown = true;
        d = DiffEngine::diffCommit(repo, Oid::fromHex(b), o);
        QCOMPARE(paths(d), (QStringList{"docs/guide.md", "docs/notes.txt"}));
        const FileDiff &md = d.files[0];
        QVERIFY(md.markdown && !md.image);
        QCOMPARE(md.oldContents, v1);
        QCOMPARE(md.newContents, v2);
        QVERIFY(!d.files[1].markdown && d.files[1].newContents.isEmpty());
        // The hunk covers the whole file: both sides show img/a.png; the new one also logo.png.
        QCOMPARE(md.oldPictures.keys(), QStringList{"docs/img/a.png"});
        QCOMPARE(md.oldPictures.value("docs/img/a.png"), pic1);
        QStringList keys = md.newPictures.keys();
        keys.sort();
        QCOMPARE(keys, (QStringList{"docs/img/a.png", "logo.png"}));
        QCOMPARE(md.newPictures.value("logo.png"), top);

        // Work tree: the file on disk, the pictures on disk; an untracked file has no old side.
        r.write("docs/img/a.png", pic2);
        r.write("docs/guide.md", v2 + "more\n");
        r.write("NEW.markdown", "![x](logo.png)\n");
        o.includeUntracked = true;
        d = DiffEngine::diffCommit(repo, Oid::workdirId(), o);
        QCOMPARE(paths(d), (QStringList{"NEW.markdown", "docs/guide.md", "docs/img/a.png"}));
        QVERIFY(d.files[0].markdown);
        QCOMPARE(d.files[0].status, QChar('?'));
        QVERIFY(d.files[0].oldContents.isEmpty() && d.files[0].oldPictures.isEmpty());
        QCOMPARE(d.files[0].newContents, QByteArray("![x](logo.png)\n"));
        QCOMPARE(d.files[0].newPictures.value("logo.png"), top);
        // Only the last lines are in the hunk: they show logo.png (../ from docs/) and the reference.
        QCOMPARE(d.files[1].newContents, v2 + "more\n");
        keys = d.files[1].newPictures.keys();
        keys.sort();
        QCOMPARE(keys, (QStringList{"docs/img/a.png", "logo.png"}));
                QCOMPARE(d.files[1].newPictures.value("docs/img/a.png"), pic2);   // the work tree's version
        QCOMPARE(d.files[1].oldPictures.value("docs/img/a.png"), pic1);   // the index's

        // The budget: no picture once it is spent.
        qint64 budget = 3;
        const QStringList lines{"![a](img/a.png)"};
        QVERIFY(DiffEngine::markdownPictures(repo, Oid::fromHex(b), "docs/guide.md", lines, lines, &budget).isEmpty());
        budget = 1000;
        QCOMPARE(DiffEngine::markdownPictures(repo, Oid::fromHex(b), "docs/guide.md", lines, lines, &budget).size(), 1);
        QCOMPARE(budget, 1000 - pic1.size());
    }

    void markdownLinks() {
        QCOMPARE(DiffEngine::resolveMarkdownLink("docs/guide.md", "img/a.png"), QString("docs/img/a.png"));
        QCOMPARE(DiffEngine::resolveMarkdownLink("docs/guide.md", "./img/../b.png"), QString("docs/b.png"));
        QCOMPARE(DiffEngine::resolveMarkdownLink("docs/guide.md", "../logo.png"), QString("logo.png"));
        QCOMPARE(DiffEngine::resolveMarkdownLink("docs/guide.md", "/logo.png"), QString("logo.png"));
        QCOMPARE(DiffEngine::resolveMarkdownLink("README.md", "<my pic.png>"), QString("my pic.png"));
        QCOMPARE(DiffEngine::resolveMarkdownLink("README.md", "my%20pic.png?raw=true#x"), QString("my pic.png"));
        QCOMPARE(DiffEngine::resolveMarkdownLink("README.md", "../out.png"), QString());   // out of the repository
        QCOMPARE(DiffEngine::resolveMarkdownLink("README.md", "https://example.com/a.png"), QString());
        QCOMPARE(DiffEngine::resolveMarkdownLink("README.md", "//example.com/a.png"), QString());
        QCOMPARE(DiffEngine::resolveMarkdownLink("README.md", "mailto:a@b.c"), QString());
        QCOMPARE(DiffEngine::resolveMarkdownLink("README.md", "#section"), QString());
        for (const char *p : {"README.md", "docs/a.markdown", "b.MD", "c.mdown", "d.mkd", "e.mkdn", "f.mdwn"})
            QVERIFY2(DiffEngine::isMarkdownPath(p), p);
        for (const char *p : {"md", "a.txt", "notes.md.orig", "dir.md/x.c", ""})
            QVERIFY2(!DiffEngine::isMarkdownPath(p), p);
    }

    void generatedFiles() {
        test::TestRepo r;
        const QByteArray attrs = "gen/** linguist-generated\nyarn.lock -linguist-generated\ndocs/*.txt linguist-generated=true\n"
                                 "keep.min.js linguist-generated=false\n";
        const QStringList paths = {"gen/out.c", "yarn.lock", "package-lock.json", "src/a.c", "docs/x.txt", "app.min.js", "keep.min.js"};
        QList<QPair<QString, QByteArray>> v1{{".gitattributes", attrs}}, v2;
        for (const QString &p : paths) {
            v1.append({p, "one\n"});
            v2.append({p, "two\n"});
        }
        r.commit("a", v1);
        r.commit("b", v2);
        auto check = [&] {
            Repository repo = r.open();
            const DiffResult d = DiffEngine::diffCommit(repo, Oid::fromHex(r.rev("HEAD")), DiffOptions());
            QHash<QString, QPair<int, bool>> got;
            for (const FileDiff &f : d.files) got.insert(f.path(), {f.generatedAttr, DiffEngine::isGenerated(f)});
            QCOMPARE(got.value("gen/out.c"), qMakePair(1, true));
            QCOMPARE(got.value("yarn.lock"), qMakePair(0, false));          // the attribute wins over the name
            QCOMPARE(got.value("package-lock.json"), qMakePair(-1, true));  // by its name
            QCOMPARE(got.value("src/a.c"), qMakePair(-1, false));
            QCOMPARE(got.value("docs/x.txt"), qMakePair(1, true));
            QCOMPARE(got.value("app.min.js"), qMakePair(-1, true));
            QCOMPARE(got.value("keep.min.js"), qMakePair(0, false));
        };
        check();
        // Without the work tree's file: the index's.
        QVERIFY(QFile::remove(QDir(r.path()).filePath(".gitattributes")));
        check();

        for (const char *p : {"Cargo.lock", "web/yarn.lock", "go.sum", "poetry.lock", "a/b/pnpm-lock.yaml", "x.MIN.JS", "s.css.map"})
            QVERIFY2(DiffEngine::isGeneratedPath(p), p);
        for (const char *p : {"lock", "Cargo.toml", "go.mod", "yarn.lock.txt", "min.js", "a.js", ""})
            QVERIFY2(!DiffEngine::isGeneratedPath(p), p);
    }

    void wordDiff() {
        auto segs = DiffEngine::wordDiff("int foo = 1;", "int bar = 1;");
        QCOMPARE(segs.size(), 4);
        QCOMPARE(segs[0].kind, WordSeg::Same);
        QCOMPARE(segs[1].kind, WordSeg::Removed);
        QCOMPARE(segs[1].text, QString("foo"));
        QCOMPARE(segs[2].kind, WordSeg::Added);
        QCOMPARE(segs[2].text, QString("bar"));
    }
};

QTEST_GUILESS_MAIN(TestDiffEngine)
#include "tst_diffengine.moc"
