// The stash: the changes `git stash` put aside, newest first (stash@{0}, stash@{1}, ...). Each is a
// commit W ("WIP on master: ...") whose parents are the commit it was made on, a commit I of the
// index as it was, and with `git stash -u` a commit U of the untracked files (no parent of its own).
#pragma once

#include "git/Repository.h"

namespace gitq {

struct StashEntry {
    int index = 0;        // n in stash@{n}
    Oid id;               // W: the stash commit, holding the work tree as it was
    Oid base;             // the commit it was made on (W's first parent)
    Oid indexCommit;      // I: the index as it was (W's second parent)
    Oid untracked;        // U: the untracked files (W's third parent); null if there were none
    QString message;      // "WIP on master: 1a2b3c4 Fix parser", "On master: my message"
    QString branch;       // the branch it was made on ("master"); empty if not known (detached)
    Person committer;     // who stashed, and when

    QString selector() const { return QStringLiteral("stash@{%1}").arg(index); }
};

namespace Stashes {
// The stashes, newest first. Entries whose commit is gone are left out.
QList<StashEntry> list(const Repository &repo);
// The branch a stash message names: "WIP on <branch>: ..." or "On <branch>: ..."; empty for
// "(no branch)" and other messages.
QString branchOf(const QString &message);
} // namespace Stashes

} // namespace gitq
