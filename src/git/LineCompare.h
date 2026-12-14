// How a diff matches up the lines of two versions: git diff's algorithm and white space options.
#pragma once

#include <QStringList>

namespace gitq {

struct LineCompare {
    enum Algorithm { Myers, Minimal, Patience };

    int algorithm = Myers;            // --diff-algorithm
    bool indentHeuristic = false;     // --indent-heuristic (libgit2's default is without)
    bool ignoreSpaceChange = false;   // -b: changes in the amount of white space
    bool ignoreAllSpace = false;      // -w: all white space
    bool ignoreSpaceAtEol = false;    // --ignore-space-at-eol
    bool ignoreBlankLines = false;    // --ignore-blank-lines: changes whose lines are all blank

    bool operator==(const LineCompare &) const = default;

    // Some white space is ignored: the context lines may be either version's.
    bool ignoresSpace() const { return ignoreSpaceChange || ignoreAllSpace || ignoreSpaceAtEol; }

    // The same options for `git diff`.
    QStringList gitArgs() const {
        QStringList args;
        args << (algorithm == Patience  ? QStringLiteral("--diff-algorithm=patience")
                 : algorithm == Minimal ? QStringLiteral("--diff-algorithm=minimal")
                                        : QStringLiteral("--diff-algorithm=myers"));
        args << (indentHeuristic ? QStringLiteral("--indent-heuristic") : QStringLiteral("--no-indent-heuristic"));
        if (ignoreAllSpace) args << QStringLiteral("--ignore-all-space");
        if (ignoreSpaceChange) args << QStringLiteral("--ignore-space-change");
        if (ignoreSpaceAtEol) args << QStringLiteral("--ignore-space-at-eol");
        if (ignoreBlankLines) args << QStringLiteral("--ignore-blank-lines");
        return args;
    }
};

} // namespace gitq
