#include "git/MovedLines.h"

#include <QHash>

#include <algorithm>

namespace gitq {

namespace {

struct Line {
    int file, index;   // into DiffResult::files and its lines
    int section;       // FileDiff::section of its file
    int change;        // the run of -/+ lines it is in (no context between them)
    QString text;      // without its mark
    QString key;       // `text` without indentation
    bool used = false;
};

// Removed and added lines of the two-way diffs, in diff order.
void collect(const DiffResult &diff, QList<Line> *removed, QList<Line> *added) {
    int change = 0;
    for (int f = 0; f < diff.files.size(); ++f) {
        const FileDiff &fd = diff.files[f];
        if (fd.numParents > 1 || fd.binary || fd.submodule >= 0) continue;
        bool inHunks = false;
        ++change;
        for (int i = 0; i < fd.lines.size(); ++i) {
            const QString &l = fd.lines[i];
            if (l.startsWith(QLatin1String("@@"))) {
                inHunks = true;
                ++change;
                continue;
            }
            if (!inHunks) continue;
            const QChar mark = l.isEmpty() ? QLatin1Char(' ') : l[0];
            if (mark != QLatin1Char('-') && mark != QLatin1Char('+')) {
                ++change;
                continue;
            }
            Line line{f, i, fd.section, change, l.mid(1), l.mid(1).trimmed()};
            (mark == QLatin1Char('-') ? removed : added)->append(line);
        }
    }
}

int alnum(const QString &s) {
    int n = 0;
    for (QChar c : s) n += c.isLetterOrNumber();
    return n;
}

// Whether `b` is the line after `a` in the diff.
bool follows(const Line &a, const Line &b) { return a.file == b.file && b.index == a.index + 1; }

// Whether a removed and an added line may be the two ends of a move: the same text apart from
// indentation, but not merely re-indented where they are, and in the same section of the diff (a
// stash's staged changes and its unstaged ones are two diffs).
bool compatible(const Line &r, const Line &a) {
    return r.key == a.key && r.section == a.section && (r.change != a.change || r.text == a.text);
}

} // namespace

namespace MovedLines {

double similarity(const QString &a, const QString &b) {
    if (a.size() > 1000 || b.size() > 1000) return 0;
    // Characters other than white space: in words the two have in common, and in all.
    auto ink = [](const QString &s) { return int(std::count_if(s.cbegin(), s.cend(), [](QChar c) { return !c.isSpace(); })); };
    int same = 0;
    for (const WordSeg &s : DiffEngine::wordDiff(a, b))
        if (s.kind == WordSeg::Same) same += ink(s.text);
    const int total = ink(a) + ink(b);
    return total == 0 ? 0 : 2.0 * same / total;
}

QList<MovedBlock> find(const DiffResult &diff, int minAlnum, bool exactOnly) {
    QList<Line> removed, added;
    collect(diff, &removed, &added);
    QList<MovedBlock> out;
    constexpr qsizetype kMaxLines = 200000;   // changed lines; a bigger diff is shown without moves
    if (removed.isEmpty() || added.isEmpty() || removed.size() + added.size() > kMaxLines) return out;
    QHash<QString, QList<int>> byKey;   // removed lines by their text
    for (int k = 0; k < removed.size(); ++k)
        if (!removed[k].key.isEmpty()) byKey[removed[k].key].append(k);

    // A run: removed lines [r0, r1) and added lines [a0, a1) (indices into the lists above).
    struct Run {
        int r0, r1, a0, a1;
        QList<QPair<int, int>> same;   // removed and added line that are the same
        bool edited = false;
        bool merged = false;           // into another run
    };
    QList<Run> runs;
    QList<int> remRun(removed.size(), -1), addRun(added.size(), -1);   // the run a line is in

    // The runs of lines the same in both places, each the longest one found for its first added line.
    constexpr int kMaxCandidates = 100;   // places a line is looked for (common lines have many)
    for (int i = 0; i < added.size();) {
        const Line &a = added[i];
        // A run starts at a line with some content: blank lines and lone braces go along with
        // their neighbours but don't start a move.
        const auto it = alnum(a.key) > 0 ? byKey.constFind(a.key) : byKey.cend();
        int best = -1, bestLen = 0;
        if (it != byKey.cend()) {
            int tried = 0;
            for (int r : *it) {
                if (remRun[r] >= 0 || !compatible(removed[r], a)) continue;
                if (++tried > kMaxCandidates) break;
                int len = 1;
                while (i + len < added.size() && r + len < removed.size()) {
                    const Line &na = added[i + len], &nr = removed[r + len];
                    if (!follows(added[i + len - 1], na) || !follows(removed[r + len - 1], nr) || addRun[i + len] >= 0 ||
                        remRun[r + len] >= 0 || !compatible(nr, na))
                        break;
                    ++len;
                }
                if (len > bestLen) {
                    best = r;
                    bestLen = len;
                }
            }
        }
        if (best < 0) {
            ++i;
            continue;
        }
        int chars = 0;
        for (int k = 0; k < bestLen; ++k) chars += alnum(added[i + k].key);
        if (chars < minAlnum) {
            ++i;
            continue;
        }
        Run run{best, best + bestLen, i, i + bestLen, {}};
        for (int k = 0; k < bestLen; ++k) {
            run.same.append({best + k, i + k});
            remRun[best + k] = addRun[i + k] = int(runs.size());
        }
        runs.append(run);
        i += bestLen;
    }

    // Then each run takes in the lines edited around it. `dir`: forward (1) or backward (-1).
    // Whether line `i` of `list` is the one after (before) line i - dir in the diff.
    auto next = [](const QList<Line> &list, int i, int dir) {
        if (i < 0 || i >= list.size() || i - dir < 0 || i - dir >= list.size()) return false;
        return dir > 0 ? follows(list[i - 1], list[i]) : follows(list[i], list[i + 1]);
    };
    auto grow = [&](int id, int dir) {
        int similar = 0;   // lines edited on both sides in a row
        for (;;) {
            Run &run = runs[id];
            const int r = dir > 0 ? run.r1 : run.r0 - 1, a = dir > 0 ? run.a1 : run.a0 - 1;
            auto take = [&](int rr, int aa) {   // a line on each side, or -1 for none
                if (rr >= 0) {
                    remRun[rr] = id;
                    run.r0 = qMin(run.r0, rr);
                    run.r1 = qMax(run.r1, rr + 1);
                }
                if (aa >= 0) {
                    addRun[aa] = id;
                    run.a0 = qMin(run.a0, aa);
                    run.a1 = qMax(run.a1, aa + 1);
                }
            };
            // Up to kMaxGap free lines on each side, then the same line again (unless it is the
            // next one, with enough content not to be a common one like "} else {"), or the end
            // of another run that lines up.
            constexpr int kMinAnchor = 8;
            int gapR = -1, gapA = -1, other = -1;
            for (int sum = 0; sum <= 2 * kMaxGap && gapR < 0; ++sum) {
                for (int gr = qMax(0, sum - kMaxGap); gr <= qMin(sum, kMaxGap) && gapR < 0; ++gr) {
                    const int ga = sum - gr;
                    bool ok = true;
                    for (int k = 0; k <= gr && ok; ++k) ok = next(removed, r + k * dir, dir) && (k == gr || remRun[r + k * dir] < 0);
                    for (int k = 0; k <= ga && ok; ++k) ok = next(added, a + k * dir, dir) && (k == ga || addRun[a + k * dir] < 0);
                    if (!ok) continue;
                    const int R = r + gr * dir, A = a + ga * dir;
                    const int o = remRun[R];
                    if (o >= 0 || addRun[A] >= 0) {
                        if (o >= 0 && o != id && addRun[A] == o && !runs[o].merged &&
                            (dir > 0 ? runs[o].r0 == R && runs[o].a0 == A : runs[o].r1 - 1 == R && runs[o].a1 - 1 == A)) {
                            gapR = gr;
                            gapA = ga;
                            other = o;
                        }
                        continue;
                    }
                    if (compatible(removed[R], added[A]) && (sum == 0 || alnum(added[A].key) >= kMinAnchor)) {
                        gapR = gr;
                        gapA = ga;
                    }
                }
            }
            if (gapR >= 0) {
                similar = 0;
                for (int k = 0; k < gapR; ++k) take(r + k * dir, -1);
                for (int k = 0; k < gapA; ++k) take(-1, a + k * dir);
                run.edited |= gapR + gapA > 0;
                int R = r + gapR * dir, A = a + gapA * dir;
                if (other >= 0) {
                    Run &o = runs[other];
                    o.merged = true;
                    for (int k = o.r0; k < o.r1; ++k) take(k, -1);
                    for (int k = o.a0; k < o.a1; ++k) take(-1, k);
                    run.same += o.same;
                    run.edited |= o.edited;
                    continue;
                }
                // The same lines from there on.
                while (next(removed, R, dir) && next(added, A, dir) && remRun[R] < 0 && addRun[A] < 0 &&
                       compatible(removed[R], added[A])) {
                    take(R, A);
                    run.same.append({R, A});
                    R += dir;
                    A += dir;
                }
                continue;
            }
            // A line edited on both sides: similar enough to count as the same line changed.
            if (similar < kMaxGap && next(removed, r, dir) && next(added, a, dir) && remRun[r] < 0 && addRun[a] < 0 &&
                alnum(removed[r].key) > 0 && alnum(added[a].key) > 0 && similarity(removed[r].key, added[a].key) >= 0.5) {
                ++similar;
                take(r, a);
                run.edited = true;
                continue;
            }
            return;
        }
    };
    if (!exactOnly) {
        for (int id = 0; id < runs.size(); ++id) {
            // Not lines changed where they are (the two ends of one change).
            if (runs[id].merged || removed[runs[id].r0].change == added[runs[id].a0].change) continue;
            grow(id, 1);
            grow(id, -1);
        }
    }

    for (Run &run : runs) {
        if (run.merged) continue;
        std::sort(run.same.begin(), run.same.end());
        MovedBlock b;
        b.oldFile = removed[run.r0].file;
        b.oldLine = removed[run.r0].index;
        b.newFile = added[run.a0].file;
        b.newLine = added[run.a0].index;
        b.oldLength = run.r1 - run.r0;
        b.newLength = run.a1 - run.a0;
        b.edited = run.edited;
        for (const auto &[r, a] : std::as_const(run.same)) {
            b.same.append({r - run.r0, a - run.a0});
            b.reindented |= removed[r].text != added[a].text;
        }
        out.append(b);
    }
    std::sort(out.begin(), out.end(), [](const MovedBlock &x, const MovedBlock &y) {
        return x.newFile != y.newFile ? x.newFile < y.newFile : x.newLine < y.newLine;
    });
    return out;
}

} // namespace MovedLines

} // namespace gitq
