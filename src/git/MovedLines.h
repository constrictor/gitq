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
    int length = 0;            // lines (consecutive in both places)
    bool reindented = false;   // some lines differ in their indentation
};

namespace MovedLines {
// The moved runs of the two-way diffs in `diff`, in the order of their new place. A run is moved
// when its lines are the same in both places apart from indentation and they hold at least
// `minAlnum` letters and digits (git's threshold, so that a lone "}" doesn't count). Lines that
// only changed their indentation where they are (the removed and added runs of one change) are
// not moves. Huge diffs (hundreds of thousands of changed lines) are not searched.
QList<MovedBlock> find(const DiffResult &diff, int minAlnum = 20);
} // namespace MovedLines

} // namespace gitq
