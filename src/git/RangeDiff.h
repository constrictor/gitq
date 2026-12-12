// Comparing two versions of a series of commits, like `git range-diff`: a branch before and after a
// rebase, an amend or a force-push. Each commit of the old version is paired with its counterpart in
// the new one, and each pair shows how the change itself changed: a diff of the two patches.
#pragma once

#include "git/DiffEngine.h"
#include "git/Repository.h"

#include <QStringList>
#include <atomic>

namespace gitq {

struct RangeDiffCommit {
    Oid id;
    QString subject;
    int depth = -1;   // first-parent steps from the version's tip (tip~depth), -1 if not on that line
};

struct RangeDiffPair {
    enum Kind {
        Same,      // git's '=': the same patch, message and author
        Changed,   // '!': the commit was changed
        Removed,   // '<': only in the old version
        Added,     // '>': only in the new version
    };
    Kind kind = Same;
    int oldIndex = -1, newIndex = -1;   // into RangeDiff::oldCommits / newCommits, -1 for none
    QString key;                        // path of the pair's section in RangeDiff::diff (empty for Same)
};

// What both versions leave out: the history they are based on.
struct RangeDiffBase {
    QList<Oid> hide;
    QStringList names;   // what `hide` stands for, for the user ("master", "merge base 1a2b3c4d5e")
};

struct RangeDiff {
    QList<RangeDiffCommit> oldCommits, newCommits;   // oldest first
    QList<RangeDiffPair> pairs;                       // in git range-diff's order: the new version's
    // A section per pair that is not Same, like a file of a diff: its path is the pair's key, its
    // title says which commits it pairs, and its lines are the diff from the old patch to the new.
    DiffResult diff;
    bool truncated = false;   // a version had more than `max` commits: the oldest were left out
    QString error;
};

namespace RangeDiffs {
// The commits of `tip` that none of `hide` contains, oldest first, merges left out; at most `max`
// (the newest ones; `truncated` says if there were more).
QList<RangeDiffCommit> series(const Repository &repo, const Oid &tip, const QList<Oid> &hide, int max,
                              bool *truncated = nullptr);
// The base to leave out when comparing `oldTip` with `newTip`: the branches and remote branches
// that contain neither (say master, after a rebase onto it). When the versions share a long history
// besides (more than `maxShared` commits below their merge base), their merge base too; a short one
// shows as unchanged commits.
RangeDiffBase autoBase(const Repository &repo, const RefSet &refs, const Oid &oldTip, const Oid &newTip,
                       int maxShared = 30);
// A commit's patch as the comparison sees it (git range-diff's form): its author, its message
// indented, then for each file a "## path ##" line and its hunks, whose "@@" lines name the file
// and function instead of line numbers, so a patch that only moved compares equal.
QString patchText(const Repository &repo, const Oid &id);
// The minimal cost assignment of an n x n cost matrix (row-major): the column of each row.
QList<int> assignment(const QList<qint64> &cost, int n);
// Compares the series `oldTip` and `newTip` reach, leaving out `hide`. `context` lines around the
// changes between two patches; `creationFactor` (percent, git's default 60): how much a pair may
// differ before its commits count as removed and added instead.
RangeDiff compare(const Repository &repo, const Oid &oldTip, const Oid &newTip, const QList<Oid> &hide,
                  int context = 3, bool ignoreSpaceChange = false, int creationFactor = 60, int max = 250,
                  const std::atomic<bool> *cancel = nullptr);
} // namespace RangeDiffs

} // namespace gitq
