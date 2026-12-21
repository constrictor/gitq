// Code a diff moves: runs of removed lines that are added again elsewhere, in the same file or in
// another one, as `git diff --color-moved` finds them.
#pragma once

#include "git/DiffEngine.h"

namespace gitq {

struct MovedBlock {
    // Where the lines were removed and where they were added again: an index into DiffResult::files
    // and the index of the run's first line in that file's FileDiff::lines.
    int oldFile = -1, oldLine = -1;
    int newFile = -1, newLine = -1;
    int oldLength = 0, newLength = 0;   // lines in each place (consecutive; the same unless edited)
    bool reindented = false;   // some of the same lines differ in their indentation
    bool edited = false;       // lines changed, added or removed within the run as it moved
    // The lines that are the same in both places apart from indentation, in order: offsets from
    // oldLine and newLine. All of them unless edited.
    QList<QPair<int, int>> same;
};

namespace MovedLines {
// The moved runs of the two-way diffs in `diff`, in the order of their new place. A run is moved
// when its lines are the same in both places apart from indentation and they hold at least
// `minAlnum` letters and digits (git's threshold, so that a lone "}" doesn't count). Lines that
// only changed their indentation where they are (the removed and added runs of one change) are
// not moves. In a diff in sections (a stash's staged and unstaged changes) runs move only within
// a section. Huge diffs (hundreds of thousands of changed lines) are not searched.
// Unless `exactOnly`, such a run also takes in the lines around it that were edited as they moved
// (which git doesn't): up to kMaxGap lines changed, added or removed before more of the same lines,
// and at either end, lines similar to each other (half of their text the same, a renamed function's
// first line say). Runs that then meet become one.
constexpr int kMaxGap = 3;
QList<MovedBlock> find(const DiffResult &diff, int minAlnum = 20, bool exactOnly = false);
// How similar two lines are, word by word: 0 nothing in common, 1 the same (apart from spaces).
double similarity(const QString &a, const QString &b);
} // namespace MovedLines

} // namespace gitq
