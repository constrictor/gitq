// Reading reflogs: where HEAD and the branches pointed before, and which of those commits no branch
// holds any more ("lost" commits, which git keeps until the reflog entries expire and gc prunes them).
#pragma once

#include "git/Repository.h"

#include <QStringList>
#include <atomic>

namespace gitq {

struct ReflogEntry {
    int index = 0;          // n in <ref>@{n}; 0 is the newest
    Oid oldId, newId;       // the ref moved from oldId to newId: newId is the commit <ref>@{n} names
    Person committer;       // who moved it, and when
    QString message;        // first line of the reflog message: "commit (amend): Fix", "reset: moving to HEAD~2"
    QString subject;        // headline of newId (empty if the commit is gone)
    bool exists = false;    // newId is a commit still in the object database
    bool lost = false;      // ... that no branch, tag or remote branch contains, nor HEAD

    QString selector(const QString &refShortName) const {
        return QStringLiteral("%1@{%2}").arg(refShortName).arg(index);
    }
};

struct Reflog {
    QString ref;                  // full name: "HEAD", "refs/heads/master"
    QList<ReflogEntry> entries;   // newest first
    int lostCount = 0;            // entries whose commit is lost
    QString error;
};

namespace Reflogs {
// The refs that have a reflog: HEAD (if it has one) first, then local branches and remote branches,
// each sorted by name. The stash and remote HEADs are left out.
QStringList refsWithLog(const Repository &repo);
// "HEAD", "master", "origin/master".
QString shortName(const QString &fullName);
// The reflog of `ref` (full name), at most `max` entries, newest first. With `refs`, an entry whose
// commit none of them nor HEAD contains is marked lost.
Reflog read(const Repository &repo, const QString &ref, const RefSet *refs = nullptr, int max = 5000,
            const std::atomic<bool> *cancel = nullptr);
} // namespace Reflogs

} // namespace gitq
