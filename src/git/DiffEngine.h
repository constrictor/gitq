// Producing textual diffs (git-compatible format) with libgit2.
#pragma once

#include "git/LineCompare.h"
#include "git/Oid.h"

#include <QHash>
#include <QList>
#include <QPair>
#include <QString>
#include <QStringList>

namespace gitq {

class Repository;

struct DiffOptions {
    // How a change of the commit recorded for a submodule is shown (like git's diff.submodule).
    enum Submodules {
        SubmoduleSummary,   // git's "Subproject commit" lines only
        SubmoduleLog,       // the commits between the two, and the file changes of `expandSubmodules`
        SubmoduleDiff,      // the commits, and the file changes inside every submodule
    };

    int context = 3;
    LineCompare compare;              // algorithm and white space options
    bool detectRenames = true;
    QStringList paths;                // limit to these repo-relative paths (empty: all)
    int submodules = SubmoduleSummary;
    QStringList expandSubmodules;     // SubmoduleLog: submodule paths whose file changes are included
    bool includeUntracked = false;    // index -> work tree: list untracked files (status '?')
    bool images = false;              // read both versions of image files (FileDiff::oldContents / newContents)
    // Read both versions of Markdown files and the pictures their changed parts show
    // (FileDiff::markdown).
    bool markdown = false;
    bool operator==(const DiffOptions &) const = default;
};

using CommitLink = QPair<Oid, QString>;   // commit id, headline

// Where a path inside a submodule lives.
struct SubmoduleLocation {
    QString prefix;     // path of the (innermost) submodule containing it
    QString repoPath;   // git directory of the submodule's repository
    Oid commit;         // commit recorded for the submodule (work tree pseudo id: its work tree)
    QString path;       // the path inside the submodule (empty: the submodule itself)
};

// A change of the commit recorded for a submodule.
struct SubmoduleChange {
    QString path;               // of the submodule in the diffed repository (nested ones: full path)
    QString repoPath;           // git directory of the submodule's repository; empty if unavailable
    QChar status;               // A, M, D
    Oid oldId, newId;           // recorded commits (null when added / deleted)
    bool newIsWorkdir = false;  // new side is the submodule's work tree (local changes)
    bool oldIsWorkdir = false;
    bool detailed = false;      // commits looked up (not SubmoduleSummary)
    QList<CommitLink> added;    // in new but not in old, newest first (git's '>')
    QList<CommitLink> removed;  // in old but not in new: the new commit is a rewind (git's '<')
    int moreAdded = 0, moreRemoved = 0;   // commits left out of the lists
    bool expandable = false;    // its file changes can be shown (SubmoduleLog: on request)
    bool expanded = false;      // the submodule's file changes follow it in DiffResult::files
    QStringList notes;          // why commits or files can't be shown, local modifications, ...
};

struct FileDiff {
    QString oldPath;
    QString newPath;
    QChar status = QLatin1Char('M');  // A, M, D, R, C, T; '?' untracked, 'U' unmerged (local changes)
    int numParents = 1;               // >1 for combined (merge) diffs
    bool binary = false;
    QStringList lines;                // full text, git format, without trailing newlines
    int submodule = -1;               // index into DiffResult::submodules if this is a submodule
    QString inSubmodule;              // innermost submodule containing this file (empty: none)
    // Shown in the header bar as it is instead of the path (which then only identifies the entry):
    // a section that is not a file, such as a pair of commits compared by a range diff.
    QString title;
    // An image file (DiffOptions::images) or a Markdown file (DiffOptions::markdown), in two-way
    // diffs: its old and new contents, empty for a side it is absent from (added / deleted) or too
    // big to show.
    bool image = false;
    bool markdown = false;
    QByteArray oldContents, newContents;
    // A Markdown file: the pictures its lines in `lines` show, on each side (repository path, as
    // DiffEngine::resolveMarkdownLink() gives it -> contents). Pictures not found or too big are
    // left out.
    QHash<QString, QByteArray> oldPictures, newPictures;
    // Where the two versions are (DiffEngine::fileVersions()): their blobs (null when the side has
    // no file or its id isn't known) and whether a side is the work tree file.
    Oid oldId, newId;
    bool oldWorkdir = false, newWorkdir = false;
    // The file's linguist-generated attribute (.gitattributes, as GitHub reads it): 1 set (or
    // "true"), 0 unset (or "false"), -1 unspecified.
    int generatedAttr = -1;
    // A diff in sections (DiffResult::sections): the one the file is in. A file can be in more
    // than one section (a stash's file both staged and changed again), so its path alone doesn't
    // tell the entries apart: one that is already in an earlier section gets a `key` of its own,
    // sectionKey(), which id() returns. Everything that tells files apart (folds, the lines shown,
    // buttons, the file list) goes by id(); reading the repository, showing and copying the path
    // go by the paths.
    int section = 0;
    QString key;

    QString path() const { return newPath.isEmpty() ? oldPath : newPath; }
    QString id() const { return key.isEmpty() ? path() : key; }
    // The key of `path` in section `section`: a NUL (which no path holds), the section and a
    // slash before the path, so that the file's name and extension stay at its end.
    static QString sectionKey(int section, const QString &path) {
        return QChar(0) + QString::number(section) + QLatin1Char('/') + path;
    }
    // The path an id() stands for.
    static QString pathOfId(const QString &id) {
        return id.startsWith(QChar(0)) ? id.mid(id.indexOf(QLatin1Char('/')) + 1) : id;
    }
    // Numbers of added and removed lines (for combined diffs: lines added / removed against any parent).
    void countChanges(int *added, int *removed) const;

    // The hunks in `lines`: index of each "@@" line and of the line after the hunk's last line.
    struct Hunk {
        int start, end;
    };
    QList<Hunk> hunks() const;
};

// A section of a diff made of several diffs one after the other (DiffResult::sections).
struct DiffSection {
    QString title;   // its heading: "Staged"
    QString label;   // the chip on its files' header bars: "staged"
    QString tip;     // what it is, for the chip's tooltip
    bool operator==(const DiffSection &) const = default;
};

struct DiffResult {
    QList<FileDiff> files;            // a submodule's file changes follow its entry
    QList<SubmoduleChange> submodules;
    QString error;
    int context = -1;                 // lines of context the hunks were made with (-1: not known)
    // A diff made of several diffs one after the other (a stash: its staged changes, then its
    // unstaged ones). The files are in section order (FileDiff::section). Empty: one diff, no
    // sections.
    QList<DiffSection> sections{};

    // The expanded submodule whose files contain `path`, or the submodule at `path` itself.
    const SubmoduleChange *submoduleFor(const QString &path) const;
};

// One run of a line after word diffing.
struct WordSeg {
    enum Kind { Same, Removed, Added };
    Kind kind;
    QString text;
};

class DiffEngine {
public:
    // Diff of a commit against its parents: normal diff for 0/1 parent, combined (--cc) for merges.
    // Pseudo ids: Oid::workdirId() = index vs work tree; Oid::indexId() = HEAD vs index.
    static DiffResult diffCommit(const Repository &repo, const Oid &id, const DiffOptions &opts);
    // Diff from `from` to `to` (either may be a pseudo id; `from` may be Oid::emptyTreeId()).
    static DiffResult diffBetween(const Repository &repo, const Oid &from, const Oid &to, const DiffOptions &opts);
    // Diff of a merge against one of its parents (1-based index), like `git diff M^n M`.
    static DiffResult diffAgainstParent(const Repository &repo, const Oid &id, int parent, const DiffOptions &opts);
    // What the stash commit `stash` holds, in two sections: the changes that were staged (its
    // base to its index commit, `git diff stash^1 stash^2`) and the ones that were not (the index
    // commit to the stash, `git diff stash^2 stash`) with the untracked files of `git stash -u`
    // (its third parent, status '?'), in path order.
    static DiffResult diffStash(const Repository &repo, const Oid &stash, const DiffOptions &opts);
    static constexpr int kStagedSection = 0, kUnstagedSection = 1;

    // Combined diff of `result` against `parents` (exposed for tests).
    static FileDiff combinedFileDiff(const QString &path, const QList<QByteArray> &parents, const QByteArray &result,
                                     const DiffOptions &opts, bool dense, const QStringList &parentIds,
                                     const QString &resultId);

    // All file paths in the tree of `id` (Tree mode of the file list). With `submodules`, the files
    // of available submodules are listed in place of the submodule.
    static QStringList treeFiles(const Repository &repo, const Oid &id, bool submodules = false);
    // Contents of a file at a commit (pseudo ids read from index / work tree). A path inside a
    // submodule is read from the submodule's repository at the commit recorded for it.
    static QByteArray fileContents(const Repository &repo, const Oid &id, const QString &path, bool *found = nullptr);
    // Both versions of a file of a two-way diff, `diff` being the diff it is from, split into
    // lines as its hunks have them: to show the unchanged lines between the hunks. A side without
    // the file (added / deleted) is empty. False if they can't be read: a combined diff, a binary
    // file or a submodule, a side gone or bigger than kMaxVersionBytes.
    static bool fileVersions(const Repository &repo, const DiffResult &diff, const FileDiff &f, QStringList *oldLines,
                             QStringList *newLines);
    static constexpr qint64 kMaxVersionBytes = 32 * 1024 * 1024;

    // Whether `path` at commit `id` (or the index / work tree) is a submodule or inside one whose
    // repository is available.
    static bool locateInSubmodule(const Repository &repo, const Oid &id, const QString &path, SubmoduleLocation *out);

    // Word-level diff of removed vs added text.
    static QList<WordSeg> wordDiff(const QString &oldText, const QString &newText);

    // Whether a path names an image file that can be shown (by its extension: PNG, JPEG, GIF,
    // BMP, ICO, WebP, SVG, TIFF, ...).
    static bool isImagePath(const QString &path);
    // Largest image file read for DiffOptions::images.
    static constexpr qint64 kMaxImageBytes = 32 * 1024 * 1024;
    // Image files a diff loads, in all (pictures shown by Markdown files included); the ones past
    // this are left out (shown as too big).
    static constexpr qint64 kMaxImageTotal = 256 * 1024 * 1024;

    // Whether a path names a Markdown file (.md, .markdown, .mdown, .mkd, .mkdn, .mdwn).
    static bool isMarkdownPath(const QString &path);
    // Whether a file is made by a tool rather than written: its linguist-generated attribute, or
    // else its name: lock files of package managers (package-lock.json, yarn.lock, Cargo.lock,
    // go.sum, ...), minified scripts and style sheets, source maps.
    static bool isGenerated(const FileDiff &f);
    static bool isGeneratedPath(const QString &path);
    // Largest Markdown file read for DiffOptions::markdown (bigger ones show their source).
    static constexpr qint64 kMaxMarkdownBytes = 4 * 1024 * 1024;
    // The repository path a link or picture reference `ref` in the Markdown file `mdPath` points
    // to: relative to the file's folder, or to the repository's top with a leading '/'. Empty for
    // a URL ("https:", "mailto:", "//host", ...), an anchor ("#part") or a path out of the
    // repository.
    static QString resolveMarkdownLink(const QString &mdPath, const QString &ref);
    // The pictures that `shownLines` of the Markdown file `mdPath` show (![alt](src),
    // <img src="...">, ![alt][id] with its definition anywhere in `allLines`), read at `at` (a
    // commit, or the index or the work tree): repository path -> contents. Files that are not
    // images, not found or bigger than kMaxImageBytes are left out, and so are the ones past
    // `budget` bytes, which is decreased by what is read.
    static QHash<QString, QByteArray> markdownPictures(const Repository &repo, const Oid &at, const QString &mdPath,
                                                       const QStringList &shownLines, const QStringList &allLines,
                                                       qint64 *budget);
};

} // namespace gitq
