// Reviewing a branch: the changes it makes since it left its base (the diff from the merge base of
// the two to the branch), read file by file and each marked viewed once read. The marks are kept
// in the repository, in .git/gitq/reviews.json, with what each file's changes were when it was
// marked: a file whose changes differ since (a commit added to the branch, an amend) is no longer
// viewed. A rebase that leaves a file's changes as they were keeps its mark.
#pragma once

#include "git/DiffEngine.h"
#include "git/Repository.h"

#include <QHash>
#include <QString>

namespace gitq {

struct ReviewState {
    QString base;                     // full name of the branch the topic is compared with (empty: none chosen)
    QHash<QString, QString> viewed;   // path -> fingerprint of the file's changes when it was marked viewed

    bool operator==(const ReviewState &) const = default;
};

namespace Reviews {
// What a file's changes are, independent of where they are: its status, its paths and its hunks'
// lines (not their line numbers), or a binary file's blobs. The same for the same changes.
QString fingerprint(const FileDiff &f);
// The diff options fingerprints are taken with, whatever the diff is shown with.
DiffOptions fingerprintOptions();
// The branch `topic` (a full ref name) is likely based on: the branch origin/HEAD points to, else a
// local main, master, trunk or develop, else origin's; never `topic` itself. Empty if none exists.
QString defaultBase(const Repository &repo, const RefSet &refs, const QString &topic);

// The file the reviews are kept in: gitq/reviews.json in the repository's (common) git directory.
QString storePath(const Repository &repo);
// The review of `topic` (a full ref name), empty if there is none.
ReviewState load(const Repository &repo, const QString &topic);
// Saves the review of `topic` (an empty one is removed); false with `error` set if it can't be written.
bool save(const Repository &repo, const QString &topic, const ReviewState &state, QString *error = nullptr);
} // namespace Reviews

} // namespace gitq
