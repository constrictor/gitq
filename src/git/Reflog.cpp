#include "git/Reflog.h"

#include <QSet>
#include <algorithm>

namespace gitq {

namespace Reflogs {

QStringList refsWithLog(const Repository &repo) {
    QStringList heads, remotes;
    git_reference_iterator *it = nullptr;
    if (git_reference_iterator_new(&it, repo.raw()) == 0) {
        RefIterPtr iter(it);
        const char *name = nullptr;
        while (git_reference_next_name(&name, iter.get()) == 0) {
            const QString n = QString::fromUtf8(name);
            const bool head = n.startsWith(QLatin1String("refs/heads/"));
            const bool remote = n.startsWith(QLatin1String("refs/remotes/")) && !n.endsWith(QLatin1String("/HEAD"));
            if ((head || remote) && git_reference_has_log(repo.raw(), name) == 1) (head ? heads : remotes) << n;
        }
    }
    git_error_clear();
    heads.sort();
    remotes.sort();
    QStringList out;
    if (git_reference_has_log(repo.raw(), "HEAD") == 1) out << QStringLiteral("HEAD");
    git_error_clear();
    return out + heads + remotes;
}

QString shortName(const QString &fullName) {
    for (const char *prefix : {"refs/heads/", "refs/remotes/", "refs/tags/", "refs/"})
        if (fullName.startsWith(QLatin1String(prefix))) return fullName.mid(int(qstrlen(prefix)));
    return fullName;
}

Reflog read(const Repository &repo, const QString &ref, const RefSet *refs, int max, const std::atomic<bool> *cancel) {
    Reflog out;
    out.ref = ref;
    git_reflog *log = nullptr;
    if (git_reflog_read(&log, repo.raw(), ref.toUtf8().constData()) < 0) {
        out.error = lastGitError(QStringLiteral("reflog of %1").arg(shortName(ref)));
        git_error_clear();
        return out;
    }
    const size_t count = qMin(git_reflog_entrycount(log), size_t(qMax(0, max)));
    struct Looked {
        bool exists = false;
        QString subject;
    };
    QHash<Oid, Looked> commits;   // the entries' commits, looked up once each
    for (size_t i = 0; i < count; ++i) {
        const git_reflog_entry *e = git_reflog_entry_byindex(log, i);
        if (!e) continue;
        ReflogEntry entry;
        entry.index = int(i);
        entry.oldId = Oid(git_reflog_entry_id_old(e));
        entry.newId = Oid(git_reflog_entry_id_new(e));
        entry.committer = personFrom(git_reflog_entry_committer(e));
        const char *msg = git_reflog_entry_message(e);
        entry.message = QString::fromUtf8(msg ? msg : "").section(QLatin1Char('\n'), 0, 0).trimmed();
        auto known = commits.constFind(entry.newId);
        if (known == commits.cend()) {
            Looked l;
            if (!entry.newId.isNull())
                if (CommitPtr c = repo.lookupCommit(entry.newId)) {
                    const char *s = git_commit_summary(c.get());
                    l.exists = true;
                    l.subject = QString::fromUtf8(s ? s : "");
                }
            known = commits.insert(entry.newId, l);
        }
        entry.exists = known->exists;
        entry.subject = known->subject;
        out.entries.append(entry);
    }
    git_reflog_free(log);
    git_error_clear();

    if (!refs) return out;
    // The commits reachable from the entries but not from any ref: walk from the entries' commits,
    // hiding the refs. A commit of an entry that the walk yields is lost.
    QSet<Oid> pushed;
    git_revwalk *w = nullptr;
    if (git_revwalk_new(&w, repo.raw()) < 0) {
        git_error_clear();
        return out;
    }
    RevwalkPtr walk(w);
    git_revwalk_sorting(w, GIT_SORT_NONE);
    for (const ReflogEntry &e : std::as_const(out.entries))
        if (e.exists && !pushed.contains(e.newId) && git_revwalk_push(w, e.newId.ptr()) == 0) pushed.insert(e.newId);
    QSet<Oid> hidden;
    auto hide = [&](const Oid &id) {
        if (id.isNull() || hidden.contains(id)) return;
        hidden.insert(id);
        if (git_revwalk_hide(w, id.ptr()) < 0) git_error_clear();
    };
    for (const RefInfo &r : refs->refs) hide(r.commit);
    hide(refs->head);
    git_error_clear();
    QSet<Oid> lost;
    qsizetype remaining = pushed.size();
    git_oid o;
    while (remaining > 0 && git_revwalk_next(&o, w) == 0) {
        if (cancel && cancel->load()) break;
        if (pushed.contains(Oid(o))) {
            lost.insert(Oid(o));
            --remaining;
        }
    }
    git_error_clear();
    for (ReflogEntry &e : out.entries) {
        e.lost = lost.contains(e.newId);
        if (e.lost) ++out.lostCount;
    }
    return out;
}

} // namespace Reflogs

} // namespace gitq
