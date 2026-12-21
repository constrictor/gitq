#include "git/Stashes.h"

namespace gitq {

namespace Stashes {

QString branchOf(const QString &message) {
    QString rest;
    if (message.startsWith(QLatin1String("WIP on "))) rest = message.mid(7);
    else if (message.startsWith(QLatin1String("On "))) rest = message.mid(3);
    else return {};
    const int colon = int(rest.indexOf(QLatin1Char(':')));
    if (colon <= 0) return {};
    const QString branch = rest.left(colon);
    return branch == QLatin1String("(no branch)") ? QString() : branch;
}

QList<StashEntry> list(const Repository &repo) {
    struct Found {
        int index;
        QString message;
        Oid id;
    };
    QList<Found> found;
    const int rc = git_stash_foreach(
        repo.raw(),
        [](size_t index, const char *message, const git_oid *id, void *payload) -> int {
            static_cast<QList<Found> *>(payload)->append({int(index), QString::fromUtf8(message ? message : ""), Oid(id)});
            return 0;
        },
        &found);
    if (rc < 0) git_error_clear();   // no stash (GIT_ENOTFOUND), or it can't be read

    QList<StashEntry> out;
    for (const Found &f : std::as_const(found)) {
        CommitPtr c = repo.lookupCommit(f.id);
        if (!c) continue;
        StashEntry e;
        e.index = f.index;
        e.id = f.id;
        e.message = f.message;
        e.branch = branchOf(f.message);
        const unsigned np = git_commit_parentcount(c.get());
        if (np > 0) e.base = Oid(git_commit_parent_id(c.get(), 0));
        if (np > 1) e.indexCommit = Oid(git_commit_parent_id(c.get(), 1));
        if (np > 2) e.untracked = Oid(git_commit_parent_id(c.get(), 2));
        e.committer = personFrom(git_commit_committer(c.get()));
        out.append(e);
    }
    return out;
}

} // namespace Stashes

} // namespace gitq
