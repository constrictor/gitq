// Moved code: the lines found moved are the ones git diff --color-moved marks.
#include "TestRepo.h"
#include "git/DiffEngine.h"
#include "git/MovedLines.h"

#include <QRegularExpression>
#include <QSet>

using namespace gitq;

namespace {

// "path:-12" for removed line 12 of path, "path:+3" for added line 3.
using Lines = QSet<QString>;

// The lines git marks moved in the diff of `rev`: with --color-moved=blocks, which like gitq leaves
// out runs of fewer than 20 letters and digits, moved removed lines are bold magenta and moved added
// ones bold cyan.
Lines gitMoved(test::TestRepo &r, const QString &rev, const QStringList &extra = {}) {
    static const QRegularExpression ansi(QStringLiteral("\x1b\\[[0-9;]*m"));
    static const QRegularExpression hunk(QStringLiteral("^@@ -(\\d+)(?:,\\d+)? \\+(\\d+)(?:,\\d+)? @@"));
    const QString out = r.git(QStringList{"show", "--color=always", "--color-moved=blocks", "--format="} + extra + QStringList{rev});
    Lines moved;
    QString path;
    int oldNo = 0, newNo = 0;
    for (const QString &raw : out.split(QLatin1Char('\n'))) {
        const QString l = QString(raw).remove(ansi);
        if (l.startsWith(QLatin1String("+++ b/"))) {
            path = l.mid(6);
            continue;
        }
        if (l.startsWith(QLatin1String("--- ")) || l.startsWith(QLatin1String("+++ ")) || l.startsWith(QLatin1String("diff ")) ||
            l.startsWith(QLatin1String("index ")))
            continue;
        if (const auto m = hunk.match(l); m.hasMatch()) {
            oldNo = m.captured(1).toInt();
            newNo = m.captured(2).toInt();
            continue;
        }
        if (l.startsWith(QLatin1Char('-'))) {
            if (raw.startsWith(QLatin1String("\x1b[1;35m"))) moved << QStringLiteral("%1:-%2").arg(path).arg(oldNo);
            ++oldNo;
        } else if (l.startsWith(QLatin1Char('+'))) {
            if (raw.startsWith(QLatin1String("\x1b[1;36m"))) moved << QStringLiteral("%1:+%2").arg(path).arg(newNo);
            ++newNo;
        } else if (l.startsWith(QLatin1Char(' '))) {
            ++oldNo;
            ++newNo;
        }
    }
    return moved;
}

// Line numbers of the lines of a file's diff (old for removed lines, new for added ones).
QList<int> lineNumbers(const FileDiff &f) {
    static const QRegularExpression hunk(QStringLiteral("^@@ -(\\d+)(?:,\\d+)? \\+(\\d+)(?:,\\d+)? @@"));
    QList<int> out(f.lines.size(), 0);
    int oldNo = 0, newNo = 0;
    bool in = false;
    for (int i = 0; i < f.lines.size(); ++i) {
        const QString &l = f.lines[i];
        if (const auto m = hunk.match(l); m.hasMatch()) {
            in = true;
            oldNo = m.captured(1).toInt();
            newNo = m.captured(2).toInt();
            continue;
        }
        if (!in) continue;
        if (l.startsWith(QLatin1Char('-'))) out[i] = oldNo++;
        else if (l.startsWith(QLatin1Char('+'))) out[i] = newNo++;
        else if (!l.startsWith(QLatin1Char('\\'))) {
            ++oldNo;
            ++newNo;
        }
    }
    return out;
}

// The lines of the runs that are the same in both places (all of them unless edited).
Lines ourMoved(const DiffResult &d, const QList<MovedBlock> &blocks) {
    Lines moved;
    for (const MovedBlock &b : blocks) {
        const FileDiff &of = d.files[b.oldFile], &nf = d.files[b.newFile];
        const QList<int> on = lineNumbers(of), nn = lineNumbers(nf);
        for (int k = 0; k < b.oldLength; ++k)
            if (!of.lines[b.oldLine + k].startsWith(QLatin1Char('-'))) moved << QStringLiteral("not a removed line");
        for (int k = 0; k < b.newLength; ++k)
            if (!nf.lines[b.newLine + k].startsWith(QLatin1Char('+'))) moved << QStringLiteral("not an added line");
        for (const auto &[o, n] : b.same) {
            moved << QStringLiteral("%1:-%2").arg(of.path()).arg(on[b.oldLine + o]);
            moved << QStringLiteral("%1:+%2").arg(nf.path()).arg(nn[b.newLine + n]);
        }
    }
    return moved;
}

// The text of the `k`th line of a run's old / new place.
QString oldText(const DiffResult &d, const MovedBlock &b, int k) { return d.files[b.oldFile].lines[b.oldLine + k].mid(1); }
QString newText(const DiffResult &d, const MovedBlock &b, int k) { return d.files[b.newFile].lines[b.newLine + k].mid(1); }

const QByteArray kFirst = "int first(void)\n{\n    return compute_something(1, 2, 3);\n}\n";
const QByteArray kSecond = "int second(void)\n{\n    return other_thing(4, 5);\n}\n";
const QByteArray kThird = "static void third(int n)\n{\n    for (int i = 0; i < n; ++i)\n        step(i);\n}\n";

} // namespace

class TestMovedLines : public QObject {
    Q_OBJECT
    LibGit2Init init;

    QList<MovedBlock> movesOf(test::TestRepo &r, const QString &rev, DiffResult *out = nullptr) {
        Repository repo = r.open();
        const DiffResult d = DiffEngine::diffCommit(repo, Oid::fromHex(r.rev(rev)), DiffOptions());
        if (out) *out = d;
        return MovedLines::find(d);
    }

private slots:
    void movedToAnotherFile() {
        test::TestRepo r;
        r.commit("a", {{"a.c", kFirst + "\n" + kSecond}, {"b.c", "int z;\n"}});
        r.commit("b", {{"a.c", kSecond}, {"b.c", "int z;\n" + kFirst}});
        DiffResult d;
        const QList<MovedBlock> moves = movesOf(r, "HEAD", &d);
        QCOMPARE(moves.size(), 1);
        QCOMPARE(d.files[moves[0].oldFile].path(), QStringLiteral("a.c"));
        QCOMPARE(d.files[moves[0].newFile].path(), QStringLiteral("b.c"));
        QCOMPARE(moves[0].newLength, 4);
        QCOMPARE(moves[0].oldLength, 4);
        QVERIFY(!moves[0].reindented && !moves[0].edited);
        QCOMPARE(moves[0].same.size(), 4);
        const Lines ours = ourMoved(d, moves);
        QCOMPARE(ours, gitMoved(r, "HEAD"));
        QVERIFY(ours.contains("a.c:-1") && ours.contains("b.c:+5"));
        QVERIFY(!ours.contains("a.c:-5"));   // the blank line after it: removed, not moved
    }

    void notAcrossSections() {
        // A stash: a function removed from a.c in what was staged and added to b.c in what wasn't
        // is no move; one moved from c.c to d.c in the unstaged changes is.
        test::TestRepo r;
        r.commit("a", {{"a.c", kFirst + "\n" + kSecond}, {"b.c", "int z;\n"}, {"c.c", kThird}, {"d.c", "int d;\n"}});
        r.write("a.c", kSecond);
        r.git({"add", "a.c"});
        r.write("b.c", "int z;\n" + kFirst);
        r.write("c.c", "");
        r.write("d.c", "int d;\n" + kThird);
        r.git({"stash", "-q"});
        Repository repo = r.open();
        const Oid stash = Oid::fromHex(r.rev("stash@{0}"));
        const DiffResult d = DiffEngine::diffStash(repo, stash, DiffOptions());
        QVERIFY2(d.error.isEmpty(), qPrintable(d.error));
        const QList<MovedBlock> moves = MovedLines::find(d);
        QCOMPARE(moves.size(), 1);
        QCOMPARE(d.files[moves[0].oldFile].path(), QStringLiteral("c.c"));
        QCOMPARE(d.files[moves[0].newFile].path(), QStringLiteral("d.c"));
        QCOMPARE(d.files[moves[0].oldFile].section, DiffEngine::kUnstagedSection);
        QCOMPARE(d.files[moves[0].newFile].section, DiffEngine::kUnstagedSection);
        // From the base to the stashed work tree in one diff, both are moves.
        QCOMPARE(MovedLines::find(DiffEngine::diffBetween(repo, Oid::fromHex(r.rev("stash@{0}^1")), stash, DiffOptions())).size(), 2);
    }

    void reorderedWithinAFile() {
        test::TestRepo r;
        r.commit("a", {{"f.c", kFirst + "\n" + kSecond + "\n" + kThird}});
        r.commit("b", {{"f.c", kThird + "\n" + kSecond + "\n" + kFirst}});
        DiffResult d;
        const QList<MovedBlock> moves = movesOf(r, "HEAD", &d);
        QVERIFY(!moves.isEmpty());
        for (const MovedBlock &b : moves) QVERIFY(b.oldFile == b.newFile && !b.edited);
        QCOMPARE(ourMoved(d, moves), gitMoved(r, "HEAD"));
    }

    void smallChangesAreNotMoves() {
        // A lone brace or a short line removed in one place and added in another is not a move.
        test::TestRepo r;
        r.commit("a", {{"f.c", "int a;\n}\nint b;\nx = 1;\nint c;\nint d;\nint e;\nint f;\n"}});
        r.commit("b", {{"f.c", "int a;\nint b;\nint c;\nint d;\nint e;\n}\nx = 1;\nint f;\n"}});
        DiffResult d;
        QVERIFY(movesOf(r, "HEAD", &d).isEmpty());
        QVERIFY(gitMoved(r, "HEAD").isEmpty());
    }

    void reindentedMove() {
        // Moved into a block, one level deeper: git's allow-indentation-change finds it too.
        test::TestRepo r;
        r.commit("a", {{"f.c", "void setup(void)\n{\n    init_everything(42);\n    load_configuration(\"x\");\n}\n\n"
                                "void run(void)\n{\n    if (ready) {\n        go();\n    }\n}\n"}});
        r.commit("b", {{"f.c", "void setup(void)\n{\n}\n\nvoid run(void)\n{\n    if (ready) {\n        go();\n    }\n"
                                "    if (again) {\n        init_everything(42);\n        load_configuration(\"x\");\n    }\n}\n"}});
        DiffResult d;
        const QList<MovedBlock> moves = movesOf(r, "HEAD", &d);
        QCOMPARE(moves.size(), 1);
        QCOMPARE(moves[0].newLength, 2);
        QVERIFY(moves[0].reindented && !moves[0].edited);
        QCOMPARE(ourMoved(d, moves), gitMoved(r, "HEAD", {"--color-moved-ws=allow-indentation-change"}));
        QVERIFY(gitMoved(r, "HEAD").isEmpty());   // git's default needs the lines exactly the same
    }

    void reindentedInPlaceIsNotAMove() {
        // Lines whose indentation changed where they are: a change, not a move.
        test::TestRepo r;
        r.commit("a", {{"f.c", "void f(void)\n{\n    init_everything(42);\n    load_configuration(\"x\");\n}\n"}});
        r.commit("b", {{"f.c", "void f(void)\n{\n    if (ok) {\n        init_everything(42);\n        load_configuration(\"x\");\n    }\n}\n"}});
        QVERIFY(movesOf(r, "HEAD").isEmpty());
    }

    void blockOrder() {
        // Two runs moved to the same place one after the other stay two runs.
        test::TestRepo r;
        r.commit("a", {{"a.c", kFirst}, {"b.c", kThird}, {"c.c", "int keep;\n"}});
        r.commit("b", {{"a.c", ""}, {"b.c", ""}, {"c.c", "int keep;\n" + kThird + kFirst}});
        DiffResult d;
        const QList<MovedBlock> moves = movesOf(r, "HEAD", &d);
        QCOMPARE(moves.size(), 2);
        QCOMPARE(d.files[moves[0].oldFile].path(), QStringLiteral("b.c"));   // in the order of the new place
        QCOMPARE(d.files[moves[1].oldFile].path(), QStringLiteral("a.c"));
        QCOMPARE(moves[0].newLine + moves[0].newLength, moves[1].newLine);
        QCOMPARE(ourMoved(d, moves), gitMoved(r, "HEAD"));
    }

    void movedAndEdited() {
        // A function moved to another file with a line in its middle changed: one run, edited,
        // whose same lines are the two runs git finds.
        const QByteArray before = "int compute(int x)\n{\n    int a = prepare_input(x);\n    int b = transform_value(a, 3);\n"
                                  "    int c = finish_up(b);\n    return combine(a, b, c);\n}\n";
        QByteArray after = before;
        after.replace("transform_value(a, 3)", "transform_value(a, 4)");
        test::TestRepo r;
        r.commit("a", {{"a.c", "int keep_a;\n" + before}, {"b.c", "int keep_b;\n"}});
        r.commit("b", {{"a.c", "int keep_a;\n"}, {"b.c", "int keep_b;\n" + after}});
        DiffResult d;
        QCOMPARE(movesOf(r, "HEAD", &d).size(), 1);
        const MovedBlock b = MovedLines::find(d).first();
        QVERIFY(b.edited && !b.reindented);
        QCOMPARE(b.oldLength, 7);
        QCOMPARE(b.newLength, 7);
        QCOMPARE(b.same, (QList<QPair<int, int>>{{0, 0}, {1, 1}, {2, 2}, {4, 4}, {5, 5}, {6, 6}}));
        QCOMPARE(ourMoved(d, {b}), gitMoved(r, "HEAD"));
        // Exact runs only: git's two.
        QCOMPARE(MovedLines::find(d, 20, true).size(), 2);
    }

    void editedAtBothEnds() {
        // Moved, its first line renamed and its last changed: lines similar to each other are
        // taken in; the line after it, added there too but nothing like it, is not.
        const QByteArray body = "{\n    int total = count_entries(text, len);\n    report_progress(total);\n";
        test::TestRepo r;
        r.commit("a", {{"a.c", "int keep_a;\nstatic int parse_header(const char *text, size_t len)\n" + body +
                                   "    return total + 1;\n}\nint next_thing(void);\n"},
                       {"b.c", "int keep_b;\n"}});
        r.commit("b", {{"a.c", "int keep_a;\n"},
                       {"b.c", "int keep_b;\nstatic int parse_title(const char *text, size_t len)\n" + body +
                                   "    return total + 2;\n}\nvoid unrelated_call(int x, int y, int z);\n"}});
        DiffResult d;
        const QList<MovedBlock> moves = movesOf(r, "HEAD", &d);
        QCOMPARE(moves.size(), 1);
        const MovedBlock &b = moves[0];
        QVERIFY(b.edited);
        QCOMPARE(oldText(d, b, 0), QStringLiteral("static int parse_header(const char *text, size_t len)"));
        QCOMPARE(newText(d, b, 0), QStringLiteral("static int parse_title(const char *text, size_t len)"));
        QCOMPARE(b.oldLength, 6);   // not "int next_thing(void);"
        QCOMPARE(b.newLength, 6);
        QCOMPARE(newText(d, b, 5), QStringLiteral("}"));
        QCOMPARE(b.same.size(), 4);   // all but the first and the "return"
    }

    void lineAddedInAMovedRun() {
        // A line added in the middle as it moved, and a short piece after it: one run.
        test::TestRepo r;
        const QByteArray head = "void configure(void)\n{\n    load_settings_from_disk();\n    apply_theme_colors();\n";
        r.commit("a", {{"a.c", "int keep_a;\n" + head + "    configured = true;\n}\n"}, {"b.c", "int keep_b;\n"}});
        r.commit("b", {{"a.c", "int keep_a;\n"}, {"b.c", "int keep_b;\n" + head + "    log_it();\n    configured = true;\n}\n"}});
        DiffResult d;
        const QList<MovedBlock> moves = movesOf(r, "HEAD", &d);
        QCOMPARE(moves.size(), 1);
        QVERIFY(moves[0].edited);
        QCOMPARE(moves[0].oldLength, 6);
        QCOMPARE(moves[0].newLength, 7);
        QCOMPARE(moves[0].same, (QList<QPair<int, int>>{{0, 0}, {1, 1}, {2, 2}, {3, 3}, {4, 5}, {5, 6}}));
    }

    void similarity() {
        QCOMPARE(MovedLines::similarity(QStringLiteral("a b"), QStringLiteral("a  b")), 1.0);
        QVERIFY(MovedLines::similarity(QStringLiteral("return total + 1;"), QStringLiteral("return total + 2;")) > 0.7);
        QVERIFY(MovedLines::similarity(QStringLiteral("int next_thing(void);"),
                                       QStringLiteral("void unrelated_call(int x, int y, int z);")) < 0.5);
        QCOMPARE(MovedLines::similarity(QString(), QString()), 0.0);
    }
};

QTEST_GUILESS_MAIN(TestMovedLines)
#include "tst_movedlines.moc"
