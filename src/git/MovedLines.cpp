#include "git/MovedLines.h"

#include <QHash>

namespace gitq {

namespace {

struct Line {
    int file, index;   // into DiffResult::files and its lines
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
            Line line{f, i, change, l.mid(1), l.mid(1).trimmed()};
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
// indentation, but not merely re-indented where they are.
bool compatible(const Line &r, const Line &a) {
    return r.key == a.key && (r.change != a.change || r.text == a.text);
}

} // namespace

namespace MovedLines {

QList<MovedBlock> find(const DiffResult &diff, int minAlnum) {
    QList<Line> removed, added;
    collect(diff, &removed, &added);
    QList<MovedBlock> out;
    constexpr qsizetype kMaxLines = 200000;   // changed lines; a bigger diff is shown without moves
    if (removed.isEmpty() || added.isEmpty() || removed.size() + added.size() > kMaxLines) return out;
    QHash<QString, QList<int>> byKey;   // removed lines by their text
    for (int k = 0; k < removed.size(); ++k)
        if (!removed[k].key.isEmpty()) byKey[removed[k].key].append(k);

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
                if (removed[r].used || !compatible(removed[r], a)) continue;
                if (++tried > kMaxCandidates) break;
                int len = 1;
                while (i + len < added.size() && r + len < removed.size()) {
                    const Line &na = added[i + len], &nr = removed[r + len];
                    if (!follows(added[i + len - 1], na) || !follows(removed[r + len - 1], nr) || na.used ||
                        nr.used || !compatible(nr, na))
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
        bool reindented = false;
        for (int k = 0; k < bestLen; ++k) {
            chars += alnum(added[i + k].key);
            reindented |= added[i + k].text != removed[best + k].text;
        }
        if (chars < minAlnum) {
            ++i;
            continue;
        }
        MovedBlock b;
        b.oldFile = removed[best].file;
        b.oldLine = removed[best].index;
        b.newFile = a.file;
        b.newLine = a.index;
        b.length = bestLen;
        b.reindented = reindented;
        out.append(b);
        for (int k = 0; k < bestLen; ++k) {
            added[i + k].used = true;
            removed[best + k].used = true;
        }
        i += bestLen;
    }
    return out;
}

} // namespace MovedLines

} // namespace gitq
