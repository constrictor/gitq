#include "git/RangeDiff.h"

#include <QHash>
#include <QSet>
#include <algorithm>
#include <limits>
#include <vector>

namespace gitq {

namespace {

constexpr qint64 kCostMax = qint64(1) << 30;   // a pairing that is not allowed

QString decode(const char *s, size_t len) {
    if (len > 0 && s[len - 1] == '\n') --len;
    return QString::fromUtf8(s, qsizetype(len));
}

QString rtrimmed(QString s) {
    while (!s.isEmpty() && s.back().isSpace()) s.chop(1);
    return s;
}

// A commit's patch in git range-diff's form, and what git pairs commits by.
struct Patch {
    QString text;
    qsizetype diffOffset = 0;   // where the files' part starts: pairing compares only that part
    qint64 size = 0;            // the lines of that part, without the blank lines between files
    QString diffPart() const { return text.mid(diffOffset); }
};

// The " ## ... ##" line that starts a file's part of a patch.
QString fileSection(const git_diff_delta *d) {
    const QString oldPath = QString::fromUtf8(d->old_file.path), newPath = QString::fromUtf8(d->new_file.path);
    QString s;
    switch (d->status) {
    case GIT_DELTA_ADDED: s = newPath + QStringLiteral(" (new)"); break;
    case GIT_DELTA_DELETED: s = oldPath + QStringLiteral(" (deleted)"); break;
    case GIT_DELTA_RENAMED:
    case GIT_DELTA_COPIED: s = oldPath + QStringLiteral(" => ") + newPath; break;
    default: s = newPath; break;
    }
    if (d->old_file.mode != d->new_file.mode && d->old_file.mode && d->new_file.mode)
        s += QStringLiteral(" (mode change %1 => %2)")
                 .arg(d->old_file.mode, 6, 8, QLatin1Char('0'))
                 .arg(d->new_file.mode, 6, 8, QLatin1Char('0'));
    return QStringLiteral(" ## ") + s + QStringLiteral(" ##");
}

// How much two texts differ, as git range-diff counts it: the lines of their diff, with 3 lines of
// context and the hunks' "@@" lines.
qint64 diffSize(const QByteArray &a, const QByteArray &b) {
    git_diff_options opts = GIT_DIFF_OPTIONS_INIT;
    opts.context_lines = 3;
    opts.interhunk_lines = 0;
    opts.flags = GIT_DIFF_FORCE_TEXT;
    git_patch *p = nullptr;
    if (git_patch_from_buffers(&p, a.constData(), size_t(a.size()), nullptr, b.constData(), size_t(b.size()), nullptr,
                               &opts) < 0) {
        git_error_clear();
        return kCostMax;
    }
    PatchPtr patch(p);
    const size_t hunks = git_patch_num_hunks(p);
    qint64 n = qint64(hunks);
    for (size_t h = 0; h < hunks; ++h) n += git_patch_num_lines_in_hunk(p, h);
    return n;
}

// Where in a patch text the line `index` is, as git range-diff names it after a hunk's "@@": the
// section above it (" ## Commit message ##" gives "Commit message") or the inner hunk ("@@ file.c:
// main()" gives "file.c: main()"), whichever is closer, looking upwards from the line.
QString placeOf(const QStringList &lines, int index) {
    for (int i = qMin(index, int(lines.size()) - 1); i >= 0; --i) {
        const QString &l = lines[i];
        QString s;
        if (l.startsWith(QLatin1String(" ## ")) && l.endsWith(QLatin1String(" ##")) && l.size() >= 7)
            s = l.mid(4, l.size() - 7);
        else if (l.startsWith(QLatin1String("@@ ")))
            s = l.mid(3);
        else if (l.size() > 1 && l.mid(1).startsWith(QLatin1String("@@ ")))
            s = l.mid(4);
        else
            continue;
        return rtrimmed(s.left(79));   // git's function names are cut at 80 bytes
    }
    return {};
}

// The diff from one patch text to the other, as git range-diff shows it: each hunk's "@@" line names
// where in the patches it is instead of line numbers.
QStringList patchDiff(const QString &oldText, const QString &newText, int context, bool ignoreSpaceChange) {
    const QByteArray a = oldText.toUtf8(), b = newText.toUtf8();
    git_diff_options opts = GIT_DIFF_OPTIONS_INIT;
    opts.context_lines = uint32_t(qMax(0, context));
    opts.interhunk_lines = 0;
    opts.flags = GIT_DIFF_FORCE_TEXT | GIT_DIFF_INDENT_HEURISTIC |
                 (ignoreSpaceChange ? GIT_DIFF_IGNORE_WHITESPACE_CHANGE : 0);
    git_patch *p = nullptr;
    QStringList out;
    if (git_patch_from_buffers(&p, a.constData(), size_t(a.size()), nullptr, b.constData(), size_t(b.size()), nullptr,
                               &opts) < 0) {
        git_error_clear();
        return out;
    }
    PatchPtr patch(p);
    const QStringList oldLines = oldText.split(QLatin1Char('\n'));
    const size_t hunks = git_patch_num_hunks(p);
    for (size_t h = 0; h < hunks; ++h) {
        const git_diff_hunk *hunk = nullptr;
        size_t count = 0;
        if (git_patch_get_hunk(&hunk, &count, p, h) < 0) break;
        QStringList body;
        for (size_t k = 0; k < count; ++k) {
            const git_diff_line *l = nullptr;
            if (git_patch_get_line_in_hunk(&l, p, h, k) < 0) break;
            if (l->origin != GIT_DIFF_LINE_CONTEXT && l->origin != GIT_DIFF_LINE_ADDITION &&
                l->origin != GIT_DIFF_LINE_DELETION)
                continue;
            body << QChar::fromLatin1(l->origin) + decode(l->content, l->content_len);
        }
        // As git's: the old patch's nearest place above the hunk.
        const QString place = placeOf(oldLines, hunk->old_start - 2);
        // No line numbers, as git shows it: they would count the lines of the patch texts.
        out << (place.isEmpty() ? QStringLiteral("@@") : QStringLiteral("@@ ") + place) << body;
    }
    git_error_clear();
    return out;
}

Patch buildPatch(const Repository &repo, const Oid &id) {
    Patch pt;
    CommitPtr c = repo.lookupCommit(id);
    if (!c) return pt;
    QString &out = pt.text;
    auto add = [&out](const QString &l) {
        out += l;
        out += QLatin1Char('\n');
    };
    const Person author = personFrom(git_commit_author(c.get()));
    add(QStringLiteral(" ## Metadata ##"));
    add(QStringLiteral("Author: ") + author.nameEmail());
    add(QString());
    add(QStringLiteral(" ## Commit message ##"));
    QStringList message = QString::fromUtf8(git_commit_message(c.get())).split(QLatin1Char('\n'));
    while (!message.isEmpty() && message.last().trimmed().isEmpty()) message.removeLast();
    for (const QString &l : std::as_const(message)) add(rtrimmed(QStringLiteral("    ") + l));

    git_tree *tree = nullptr, *parentTree = nullptr;
    if (git_commit_tree(&tree, c.get()) < 0) {
        git_error_clear();
        return pt;
    }
    TreePtr treeGuard(tree);
    TreePtr parentGuard;
    if (git_commit_parentcount(c.get()) > 0) {
        git_commit *parent = nullptr;
        if (git_commit_parent(&parent, c.get(), 0) == 0) {
            CommitPtr pg(parent);
            if (git_commit_tree(&parentTree, parent) == 0) parentGuard.reset(parentTree);
        }
    }
    git_diff_options opts = GIT_DIFF_OPTIONS_INIT;
    opts.context_lines = 3;
    opts.flags = GIT_DIFF_INDENT_HEURISTIC;   // as git log -p
    git_diff *d = nullptr;
    if (git_diff_tree_to_tree(&d, repo.raw(), parentTree, tree, &opts) < 0) {
        git_error_clear();
        return pt;
    }
    DiffPtr diff(d);
    git_diff_find_options find = GIT_DIFF_FIND_OPTIONS_INIT;
    find.flags = GIT_DIFF_FIND_RENAMES;
    git_diff_find_similar(d, &find);
    // Counted lines of the files' part.
    auto count = [&](const QString &l) {
        add(l);
        ++pt.size;
    };
    const size_t deltas = git_diff_num_deltas(d);
    for (size_t i = 0; i < deltas; ++i) {
        git_patch *p = nullptr;
        if (git_patch_from_diff(&p, d, i) < 0 || !p) {
            git_error_clear();
            continue;
        }
        PatchPtr patch(p);
        const git_diff_delta *delta = git_patch_get_delta(p);
        const QString name = QString::fromUtf8(delta->status == GIT_DELTA_DELETED ? delta->old_file.path : delta->new_file.path);
        add(QString());
        if (pt.diffOffset == 0) pt.diffOffset = out.size();
        count(fileSection(delta));
        if (delta->flags & GIT_DIFF_FLAG_BINARY) {
            count(QStringLiteral(" Binary files %1 and %2 differ")
                      .arg(delta->status == GIT_DELTA_ADDED ? QStringLiteral("/dev/null") : QString::fromUtf8(delta->old_file.path),
                           delta->status == GIT_DELTA_DELETED ? QStringLiteral("/dev/null") : QString::fromUtf8(delta->new_file.path)));
            continue;
        }
        const size_t hunks = git_patch_num_hunks(p);
        for (size_t h = 0; h < hunks; ++h) {
            const git_diff_hunk *hunk = nullptr;
            size_t lines = 0;
            if (git_patch_get_hunk(&hunk, &lines, p, h) < 0) break;
            // "@@ -1,2 +1,3 @@ int main()" becomes "@@ file.c: int main()": no line numbers, so a
            // change that only moved compares equal.
            const QString header = decode(hunk->header, hunk->header_len);
            const int end = int(header.indexOf(QLatin1String("@@"), 2));
            const QString func = end < 0 ? QString() : header.mid(end + 2);
            count(func.isEmpty() ? QStringLiteral("@@") : QStringLiteral("@@ ") + name + QLatin1Char(':') + func);
            for (size_t k = 0; k < lines; ++k) {
                const git_diff_line *l = nullptr;
                if (git_patch_get_line_in_hunk(&l, p, h, k) < 0) break;
                switch (l->origin) {
                case GIT_DIFF_LINE_CONTEXT:
                case GIT_DIFF_LINE_ADDITION:
                case GIT_DIFF_LINE_DELETION: count(QChar::fromLatin1(l->origin) + decode(l->content, l->content_len)); break;
                case GIT_DIFF_LINE_CONTEXT_EOFNL:
                case GIT_DIFF_LINE_ADD_EOFNL:
                case GIT_DIFF_LINE_DEL_EOFNL: count(QStringLiteral(" \\ No newline at end of file")); break;
                default: break;
                }
            }
        }
    }
    git_error_clear();
    return pt;
}

} // namespace

namespace RangeDiffs {

QList<RangeDiffCommit> series(const Repository &repo, const Oid &tip, const QList<Oid> &hide, int max, bool *truncated) {
    QList<RangeDiffCommit> out;
    if (truncated) *truncated = false;
    if (tip.isNull()) return out;
    git_revwalk *w = nullptr;
    if (git_revwalk_new(&w, repo.raw()) < 0) {
        git_error_clear();
        return out;
    }
    RevwalkPtr walk(w);
    git_revwalk_sorting(w, GIT_SORT_TOPOLOGICAL | GIT_SORT_TIME);   // git log --date-order
    if (git_revwalk_push(w, tip.ptr()) < 0) {
        git_error_clear();
        return out;
    }
    for (const Oid &h : hide)
        if (!h.isNull() && git_revwalk_hide(w, h.ptr()) < 0) git_error_clear();
    QSet<Oid> walked;   // merges too
    git_oid o;
    while (git_revwalk_next(&o, w) == 0) {
        walked.insert(Oid(o));
        CommitPtr c = repo.lookupCommit(Oid(o));
        if (!c || git_commit_parentcount(c.get()) > 1) continue;   // merges are left out, as by git
        if (out.size() >= max) {
            if (truncated) *truncated = true;
            break;
        }
        RangeDiffCommit rc;
        rc.id = Oid(o);
        const char *s = git_commit_summary(c.get());
        rc.subject = QString::fromUtf8(s ? s : "");
        out.append(rc);
    }
    git_error_clear();
    std::reverse(out.begin(), out.end());
    // tip~depth along the first parents, while the walk had the commits.
    QHash<Oid, int> depth;
    Oid cur = tip;
    for (int d = 0; walked.contains(cur) && !depth.contains(cur); ++d) {
        depth.insert(cur, d);
        CommitPtr c = repo.lookupCommit(cur);
        if (!c || git_commit_parentcount(c.get()) == 0) break;
        cur = Oid(git_commit_parent_id(c.get(), 0));
    }
    for (RangeDiffCommit &c : out) c.depth = depth.value(c.id, -1);
    return out;
}

RangeDiffBase autoBase(const Repository &repo, const RefSet &refs, const Oid &oldTip, const Oid &newTip, int maxShared) {
    RangeDiffBase b;
    QSet<Oid> hidden;
    for (const RefInfo &r : refs.refs) {
        if (r.kind != RefInfo::LocalBranch && r.kind != RefInfo::RemoteBranch) continue;
        if (r.commit.isNull() || r.commit == oldTip || r.commit == newTip) continue;
        if (!hidden.contains(r.commit)) {
            // A branch with either version (the branch itself, its backup, its upstream) is part of
            // what is compared, not the base.
            if (repo.isAncestor(oldTip, r.commit) || repo.isAncestor(newTip, r.commit)) continue;
            hidden.insert(r.commit);
            b.hide << r.commit;
        }
        b.names << r.name;
    }
    const Oid mb = repo.mergeBase(oldTip, newTip);
    if (!mb.isNull() && !hidden.contains(mb)) {
        // The history both versions share, besides the base: a few commits show as unchanged, a long
        // history (no branch to leave out, say) is left out from the merge base down.
        git_revwalk *w = nullptr;
        int shared = 0;
        if (git_revwalk_new(&w, repo.raw()) == 0) {
            RevwalkPtr walk(w);
            git_revwalk_sorting(w, GIT_SORT_NONE);
            if (git_revwalk_push(w, mb.ptr()) == 0) {
                for (const Oid &h : std::as_const(b.hide))
                    if (git_revwalk_hide(w, h.ptr()) < 0) git_error_clear();
                git_oid o;
                while (shared <= maxShared && git_revwalk_next(&o, w) == 0) ++shared;
            }
        }
        git_error_clear();
        if (shared > maxShared) {
            b.hide << mb;
            b.names << QStringLiteral("merge base %1").arg(mb.shortHex(10));
        }
    }
    return b;
}

QString patchText(const Repository &repo, const Oid &id) { return buildPatch(repo, id).text; }

QList<int> assignment(const QList<qint64> &cost, int n) {
    // Hungarian algorithm (shortest augmenting paths with potentials), O(n^3). 1-based internally.
    QList<int> rowToCol(n, -1);
    if (n <= 0) return rowToCol;
    constexpr qint64 inf = std::numeric_limits<qint64>::max() / 4;
    std::vector<qint64> u(size_t(n) + 1, 0), v(size_t(n) + 1, 0);
    std::vector<int> p(size_t(n) + 1, 0), way(size_t(n) + 1, 0);
    for (int i = 1; i <= n; ++i) {
        p[0] = i;
        int j0 = 0;
        std::vector<qint64> minv(size_t(n) + 1, inf);
        std::vector<char> used(size_t(n) + 1, 0);
        do {
            used[size_t(j0)] = 1;
            const int i0 = p[size_t(j0)];
            qint64 delta = inf;
            int j1 = 0;
            for (int j = 1; j <= n; ++j) {
                if (used[size_t(j)]) continue;
                const qint64 cur = cost[qsizetype(i0 - 1) * n + (j - 1)] - u[size_t(i0)] - v[size_t(j)];
                if (cur < minv[size_t(j)]) {
                    minv[size_t(j)] = cur;
                    way[size_t(j)] = j0;
                }
                if (minv[size_t(j)] < delta) {
                    delta = minv[size_t(j)];
                    j1 = j;
                }
            }
            for (int j = 0; j <= n; ++j) {
                if (used[size_t(j)]) {
                    u[size_t(p[size_t(j)])] += delta;
                    v[size_t(j)] -= delta;
                } else {
                    minv[size_t(j)] -= delta;
                }
            }
            j0 = j1;
        } while (p[size_t(j0)] != 0);
        do {
            const int j1 = way[size_t(j0)];
            p[size_t(j0)] = p[size_t(j1)];
            j0 = j1;
        } while (j0);
    }
    for (int j = 1; j <= n; ++j)
        if (p[size_t(j)] > 0) rowToCol[p[size_t(j)] - 1] = j - 1;
    return rowToCol;
}

RangeDiff compare(const Repository &repo, const Oid &oldTip, const Oid &newTip, const QList<Oid> &hide, int context,
                  bool ignoreSpaceChange, int creationFactor, int max, const std::atomic<bool> *cancel) {
    RangeDiff r;
    auto cancelled = [cancel] { return cancel && cancel->load(); };
    bool t1 = false, t2 = false;
    r.oldCommits = series(repo, oldTip, hide, max, &t1);
    r.newCommits = series(repo, newTip, hide, max, &t2);
    r.truncated = t1 || t2;
    const int a = int(r.oldCommits.size()), b = int(r.newCommits.size());
    QStringList oldText, newText;
    QList<QByteArray> oldBytes, newBytes;   // the files' parts
    QList<qint64> oldSize, newSize;
    for (const RangeDiffCommit &c : std::as_const(r.oldCommits)) {
        const Patch p = buildPatch(repo, c.id);
        oldText << p.text;
        oldBytes << p.diffPart().toUtf8();
        oldSize << p.size;
        if (cancelled()) return r;
    }
    for (const RangeDiffCommit &c : std::as_const(r.newCommits)) {
        const Patch p = buildPatch(repo, c.id);
        newText << p.text;
        newBytes << p.diffPart().toUtf8();
        newSize << p.size;
        if (cancelled()) return r;
    }

    // Commits that make exactly the same changes pair up first, whatever their messages.
    QList<int> oldMatch(a, -1), newMatch(b, -1);
    QHash<QByteArray, QList<int>> oldByText;   // files' part -> the old commits with it, oldest first
    for (int i = 0; i < a; ++i) oldByText[oldBytes[i]].append(i);
    for (int j = 0; j < b; ++j) {
        const auto it = oldByText.constFind(newBytes[j]);
        if (it == oldByText.cend()) continue;
        for (int i : *it)
            if (oldMatch[i] < 0) {
                oldMatch[i] = j;
                newMatch[j] = i;
                break;
            }
    }

    // The rest by the least total difference (git range-diff's cost matrix): pairing two commits
    // costs how much their changes differ; leaving one out costs `creationFactor` percent of its
    // changes' size.
    const int n = a + b;
    QList<qint64> cost(qsizetype(n) * n, 0);
    for (int i = 0; i < a; ++i) {
        for (int j = 0; j < b; ++j) {
            qint64 c = kCostMax;
            if (oldMatch[i] == j) c = 0;
            else if (oldMatch[i] < 0 && newMatch[j] < 0) c = diffSize(oldBytes[i], newBytes[j]);
            cost[qsizetype(i) * n + j] = c;
            if (cancelled()) return r;
        }
        const qint64 c = oldMatch[i] < 0 ? oldSize[i] * creationFactor / 100 : kCostMax;
        for (int j = b; j < n; ++j) cost[qsizetype(i) * n + j] = c;
    }
    for (int j = 0; j < b; ++j) {
        const qint64 c = newMatch[j] < 0 ? newSize[j] * creationFactor / 100 : kCostMax;
        for (int i = a; i < n; ++i) cost[qsizetype(i) * n + j] = c;
    }
    const QList<int> assigned = assignment(cost, n);
    for (int i = 0; i < a; ++i) {
        const int j = assigned.value(i, -1);
        if (j >= 0 && j < b && oldMatch[i] < 0 && newMatch[j] < 0 && cost[qsizetype(i) * n + j] < kCostMax) {
            oldMatch[i] = j;
            newMatch[j] = i;
        }
    }

    // In the new version's order; a commit only in the old version once those before it are shown.
    QList<bool> shown(a, false);
    auto add = [&](int i, int j) {
        RangeDiffPair p;
        p.oldIndex = i;
        p.newIndex = j;
        p.kind = i < 0 ? RangeDiffPair::Added
               : j < 0 ? RangeDiffPair::Removed
               : oldText[i] == newText[j] ? RangeDiffPair::Same
                                          : RangeDiffPair::Changed;
        r.pairs.append(p);
    };
    for (int i = 0, j = 0; i < a || j < b;) {
        while (i < a && shown[i]) ++i;
        if (i < a && oldMatch[i] < 0) {
            add(i, -1);
            shown[i] = true;
            ++i;
            continue;
        }
        while (j < b && newMatch[j] < 0) add(-1, j++);
        if (j < b) {
            shown[newMatch[j]] = true;
            add(newMatch[j], j);
            ++j;
        }
    }

    // The pairs' sections.
    const QString none(10, QLatin1Char('-'));
    for (int k = 0; k < r.pairs.size(); ++k) {
        RangeDiffPair &p = r.pairs[k];
        if (p.kind == RangeDiffPair::Same) continue;
        p.key = QStringLiteral("range-diff/%1").arg(k + 1);
        FileDiff f;
        f.oldPath = f.newPath = p.key;
        f.status = p.kind == RangeDiffPair::Changed ? QLatin1Char('M') : p.kind == RangeDiffPair::Removed ? QLatin1Char('D') : QLatin1Char('A');
        const QChar mark = p.kind == RangeDiffPair::Changed ? QLatin1Char('!') : p.kind == RangeDiffPair::Removed ? QLatin1Char('<') : QLatin1Char('>');
        const QString left = p.oldIndex < 0 ? QStringLiteral("-: ") + none
                                            : QStringLiteral("%1: %2").arg(p.oldIndex + 1).arg(r.oldCommits[p.oldIndex].id.shortHex(10));
        const QString right = p.newIndex < 0 ? QStringLiteral("-: ") + none
                                             : QStringLiteral("%1: %2").arg(p.newIndex + 1).arg(r.newCommits[p.newIndex].id.shortHex(10));
        const QString subject = p.newIndex >= 0 ? r.newCommits[p.newIndex].subject : r.oldCommits[p.oldIndex].subject;
        f.title = QStringLiteral("%1 %2 %3 %4").arg(left, mark, right, subject);
        f.lines = patchDiff(p.oldIndex < 0 ? QString() : oldText[p.oldIndex], p.newIndex < 0 ? QString() : newText[p.newIndex],
                            context, ignoreSpaceChange);
        r.diff.files.append(f);
    }
    return r;
}

} // namespace RangeDiffs

} // namespace gitq
