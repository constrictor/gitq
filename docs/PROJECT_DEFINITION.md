# gitq — Project Definition

## 1. Summary

gitq is a desktop application for browsing and inspecting the history of git repositories. It
presents the commit graph, commit details and diffs in a single window, lets the user search and
filter history, offers a small set of everyday history operations (branching, tagging,
cherry-pick, revert, reset) directly from the history view, and prepares commits: staging and
discarding files and hunks and writing the commit message while reviewing the diff.

It is written in C++20 with Qt 6 Widgets and libgit2, targets Linux desktops, and is distributed
under the GPL v2.

## 2. Problem statement

Developers regularly need to answer questions about a repository's past: what changed, when, by
whom, on which branch, and why. Command-line tools answer these one query at a time and do not show
the shape of history. Existing graphical browsers tend to be either heavyweight IDE-style clients
focused on committing and syncing, or older tools that are hard to extend and do not integrate with
modern desktops (themes, high-DPI, flexible layouts).

gitq fills the gap with a fast, focused history browser that:

- opens instantly on large repositories and streams history as it loads;
- accepts the same revision and filtering syntax developers already use with git;
- is built on a clean, layered codebase that is straightforward to test and extend.

## 3. Goals

1. **History browsing.** Show the commit graph with branch/tag/remote labels, and let the user
   inspect any commit's metadata, message and diff.
2. **git-native selection.** Accept `git rev-list` style arguments (revisions, ranges, ref globs,
   date/author/message filters, path limiting) and produce the same commit set and parent
   relationships git does.
3. **Search.** Find commits by text in any field, by touched paths, by added/removed strings and by
   changed lines matching a pattern; search within diffs.
4. **Everyday operations.** Create branches and tags, check out, cherry-pick, revert, reset, write
   patches, and compare arbitrary commits, all from context menus; find and recover commits lost
   to a reset, an amend or a rebase through the reflog; compare two versions of a branch (before
   and after a rebase) commit by commit, as `git range-diff` does; review a branch file by file,
   marking each file viewed, entirely locally.
5. **Commit preparation.** Stage, unstage and discard whole files or single hunks, delete new
   files, and commit (or amend) the staged changes with a message written while reviewing them,
   without leaving the history view.
6. **Performance.** Remain responsive on repositories with hundreds of thousands of commits: load
   incrementally, lay out the graph incrementally, and run expensive work (reference reachability,
   searches) in the background.
7. **Desktop integration.** Follow the system light/dark theme, support configurable fonts and
   colours, remember window and pane layout, and install as a regular desktop application.
8. **Maintainability.** Keep git access, graph layout, models and UI in separate layers with
   automated tests that compare results against the git CLI.

## 4. Non-goals

- Line-level (partial hunk) staging, creating, applying or dropping stashes, and editing files in
  the work tree.
- Network operations: fetch, pull, push, remote management.
- Merge/rebase conflict resolution UI; conflicted operations are left for the user to finish with
  git.
- Hosting-service integration (pull requests, issues, CI status).
- Platforms other than Linux, for now.

## 5. Target users

- Developers who live on the command line and want a visual view of history that understands the
  revision syntax they already know.
- Reviewers and maintainers who need to trace where a change came from, which releases contain it,
  and how branches relate.

## 6. Functional scope

### 6.1 Launch and repository selection

- `gitq [rev-list options] [revisions] [--] [paths]`, run inside a repository (or with `GIT_DIR`).
- Each repository opens in its own tab; open tabs are restored on the next start. Started inside a
  repository, gitq adds (or switches to) that repository's tab and applies the command line to it.
- With no tab open, a welcome page lists recently opened repositories; further repositories can be
  opened from the File menu.
- Paths given on the command line are relative to the current directory.
- `--help` and `--version` work without a display.

### 6.2 Commit list

- Graph column with lane assignment, merge/fork edges, and elision of long edges (drawn as arrows).
- Reference labels for local branches, remote branches, tags, with the checked-out branch emphasised.
- Author and date columns (relative or absolute dates); rows for uncommitted and staged local changes.
- Streaming load with a progress indicator; selection by SHA prefix, ref name or any revision
  expression (the find bar's "commit id" mode); back/forward navigation history.
- Selecting a continuous range of rows (Shift+click, drag) shows the combined diff of those commits
  (oldest one's parent to newest one).
- Stashes, chosen in the branch chip in place of the commits: one row per `stash@{n}`, newest first.
  A stash's diff comes in two sections with headings, *Staged* (base → index commit) and *Unstaged
  and untracked* (index commit → stashed work tree, plus the untracked-files commit); a file in both
  is two entries, each with its own fold and shown lines, and the file list has a node per section.
  Viewing only; the list follows stashes made or dropped outside gitq.

### 6.3 Commit details and diff

- Author, committer, tags, clickable parent/child links, and the branches containing the commit and
  the nearest tags before/after it (computed in the background).
- Unified or side-by-side diff with configurable context and whitespace handling, word-level diff
  modes, syntax highlighting, and views of the old or new file version. Merge commits show a combined diff.
- git diff's line matching options: ignore space change / all white space / white space at line
  ends / blank lines, the Myers, minimal and patience algorithms and the indent heuristic; hunk
  staging works with all of them. White space errors on added lines (`git diff --check`) are marked.
- Unchanged lines left out of a two-way diff (before the first hunk, between hunks, after the last
  one) can be shown where they are, 20 at a time from either side or all at once; a file's whole
  text from the diff menu, or a hunk's whole function (as `git diff -W` extends a hunk). They are
  read from the file's two versions when first wanted and shown for reading only: hunks and hunk
  staging stay as git made them.
- Moved code (as `git diff --color-moved=blocks` finds it: runs of at least 20 letters and digits
  removed in one place and added in another, within a file or between files, indentation aside
  unless the lines stay where they were) is shown in colours of its own, each run linking to its
  other end. Runs that were also edited as they moved are found too: up to three lines changed, added
  or removed between pieces moved as they were, and similar lines (at least half their text the same)
  around them. Their changed lines keep the removed / added look, and a link shows the diff of the
  two ends in a popup. Line diffs only; a preference turns it off.
- Symbol renames (the same identifier swapped for another on at least three changed lines of
  code, where such swaps are all that changed) are named in a banner, and each such pair of lines is folded
  into one row so that the other changes stand out; the banner and the ⋯ menu unfold them. Line
  diffs only.
- Images (PNG, JPEG, GIF, BMP, WebP, SVG and the other formats Qt reads) are shown instead of
  "Binary files differ": both versions side by side at the same scale, as an onion skin (the new
  version over the old one, its opacity on a slider) or with a swipe divider dragged across them.
  Small images are enlarged with square pixels; SVG keeps its text diff below the pictures.
- Markdown files are shown rendered, one row per line of the file, so that line numbers, hunks
  (and their staging buttons), changed words and moved code work as for source: headings, emphasis,
  code, links, lists, quotes and GitHub alerts, tables, highlighted code blocks, and pictures read
  from the repository at each side's version. A Source | Rendered switch on the header bar applies
  to all Markdown files and is remembered. Also in Full tree mode and the review window.
- Each file's diff starts with a header bar (status, path, line counts); the bar of the file being
  read sticks to the top, naming the function (git's default function lines, as `@@` lines name
  them; Markdown headings when rendered) the line under it is in, and a button after the path
  copies it to the clipboard. Mode changes and
  rename similarity are chips on the bar (`+x`, `renamed 92%`) instead of raw extended header lines.
- Files fold: an arrow on the header bar hides a file's diff behind one row with a *Show* button.
  When other files are shown too, generated files (the `linguist-generated` attribute, else lock
  files, minified scripts, source maps) and diffs of 1,500 changed lines or more start folded.
- Search within the diff.
- Double-clicking a word marks it everywhere in the diff (whole words), with marks in the scroll bar.
- Submodule changes: the submodule's commits between the two recorded commits, and optionally its
  file changes shown inline as files under the submodule's path (by expanding the submodule's node
  in the file list); opening the submodule in its own tab.

### 6.4 File list

A tree view in four modes:

- Flat mode: lists files changed by the commit with their status and line counts, and keeps the
  selection in sync with the diff position. Submodules are nodes that expand to their changed files.
- Grouped mode: the same, with the files under a node per folder.
- Tree mode: the same, with the files under nested folder nodes.
- Full tree mode: browse the commit's tree in nested folders and view file contents.

In Grouped and Tree mode a folder shows the added / removed line counts of its files together (in
Tree mode, of every file below it), so a collapsed folder still tells how much changed in it. Binary
files have no lines to count, and a submodule's files count for the submodule's own folders, not for
the folder holding the submodule.

Selection: clicking a row or moving to it with the arrow keys shows its file in the diff (a folder:
its first file in the diff); scrolling the diff selects the file on top, unless the selection
already holds it (the file, or a folder holding it). Refreshes, redisplays and mode changes keep the
selection (in another mode, the same files); another commit's diff starts with "Comments" selected
(a row at the top for the commit's message; the local changes rows and a range of commits have none
and start with nothing selected) and every node as by default (folders expanded, in Full tree collapsed; submodules' files not shown
with "Commits in between"), while the same commit (refreshed, or reloaded after staging) keeps the
nodes as they were.
Collapsing a node keeps what is selected inside it: the node becomes the current row and is tinted,
and expanding it shows the rows still selected. With "Selected files only", the list picks the files
and scrolling the diff leaves the selection alone.

### 6.5 Search and views

- Find bar: text in all fields or a specific one (headline, message, author, committer), touched
  paths, string added/removed (pickaxe), lines changed matching a regex; exact, case-insensitive or
  regex matching; next/previous navigation with highlighted matches.
- Named views: saved combinations of revisions, filters and paths that can be created, edited,
  deleted and remembered between sessions.

### 6.6 Operations

- Commit context menu: diff against selected/marked commit, make patch, create tag, create branch,
  copy commit reference, write commit to file, cherry-pick, revert, reset (soft/mixed/hard),
  mark/return to mark/compare with mark, find common descendant.
- Branch label menu: checkout, rename, remove, copy name, show the branch's reflog, compare with the
  previous version, compare with the upstream, review the branch.
- File menu: highlight commits touching the file, external diff, blame at the parent or at this
  commit, copy path.
- Diff menu: show the origin of a line, blame a line.
- Built-in blame window.
- Reflog window (File ▸ Reflog, F3): the reflog of HEAD, a local branch or a remote branch, newest
  first, with each entry's selector (`HEAD@{n}`), commit, reflog message, subject and date. Entries
  whose commit no branch, tag or remote branch (nor HEAD) contains are marked lost and can be listed
  alone. An entry's commit can be selected in the commit list (a commit outside the view is added
  to it as an extra tip, labelled with its entry, until another view or branch is chosen), diffed
  against the ref's current commit, compared with it as a version (below), kept with a new branch,
  reset to or checked out. The window re-reads the reflog when the refs change.
- Compare versions window (`git range-diff`): an earlier version of a branch (a reflog position or
  its upstream) against the branch now. The base both are built on is left out: the branches
  containing neither version, or a branch the user picks (and the merge base, when the versions
  share a long history otherwise). Commits are paired as git does (identical changes, then a
  minimum-cost assignment with git's creation factor of 60%) and listed in git's order with its
  `=`, `!`, `<`, `>` marks; each pair that differs shows the diff of the two patches in git's
  normalized form (metadata, indented message, `## path ##` sections, `@@` lines without line
  numbers), unified or side by side. Either commit of a pair can be shown in the commit list.
  The window compares again when the branch moves.
- Review window (File ▸ Review branch, F6, or a branch label's menu): the changes a branch makes
  since it left its base branch (the diff from their merge base to the branch; the base is
  origin's default branch, else main, master, trunk or develop, or one the user picks, remembered
  per branch). Each file has a *Viewed* checkbox, in the file list and in its header bar in the
  diff; the file list shows the progress, viewed files can be hidden from the diff, and a button
  goes to the next file not viewed. The marks are saved in `.git/gitq/reviews.json` with a
  fingerprint of each file's changes (its hunks without their line numbers, or a binary file's
  blobs): when the branch moves, a file whose changes differ from the ones viewed is unchecked and
  marked as changed since viewed, while a rebase that leaves them as they were keeps the mark.
  Nothing leaves the repository.

### 6.7 Commit preparation

Specified in detail in [COMMIT_PREPARATION.md](COMMIT_PREPARATION.md).

- Two local changes rows, kept separate: unstaged (index → work tree, including untracked files
  unless turned off) and staged (HEAD → index, what the next commit contains).
- File level: stage, unstage, discard, delete untracked files; from the diff's file header bars,
  the file list (row button, multi-selection, stage all / unstage all, context menu) and the diff's
  context menu.
- Hunk level: stage, unstage and discard single hunks from buttons on each hunk. A hunk is matched
  again against a fresh diff before it is applied; a file changed in the meantime is refused.
- Discarded and deleted content is backed up in the object database and can be restored (undo
  last discard).
- Commit pane: message editor with line-length guidance and a persistent draft, amend (warning
  when HEAD is already pushed), sign-off, commit through `git commit` so that hooks and signing
  apply; hook output is shown when a commit is refused.
- The local changes refresh by themselves when git changes the repository and when the
  application becomes active.

### 6.8 Layout and preferences

- Commit list, diff, file list and commit message are dockable panes: they can be docked side by side, tabbed
  together, or floated, with the layout shared by all repository tabs, remembered and resettable.
- Preferences for general behaviour, colours and fonts; a reference list window; a key-binding
  reference.
- Settings are stored in `~/.config/gitq/gitq.conf`.

## 7. Non-functional requirements

| Area            | Requirement                                                                                 |
|-----------------|---------------------------------------------------------------------------------------------|
| Correctness     | Commit selection, ordering and parent rewriting match `git rev-list --parents` for the supported options. |
| Responsiveness  | First rows appear while history is still loading; background work never blocks the UI thread. |
| Safety          | Destructive operations (hard reset, branch removal, discarding or deleting files) require confirmation; discarded content is backed up and can be restored. History operations run through libgit2, so git hooks are not executed for them; this is documented. Staging and committing run the `git` program, so hooks, signing and filters apply. |
| Portability     | Builds with CMake ≥ 3.28 and a C++20 compiler on current Ubuntu LTS and interim releases.   |
| Packaging       | Each release ships a `.deb` and an AppImage per supported Ubuntu version.                    |
| Quality         | Every change passes the unit and offscreen GUI test suites in CI.                           |
| Licensing       | GPL v2.                                                                                     |

## 8. Architecture

```
src/git/     git layer, no widgets: repository access, revision-argument parsing, streaming log
             loader, diff engine, operations, search, blame, nearby-reference computation, reflogs,
             range diffs, branch reviews (libgit2);
             the git program runner and commit preparation (staging, discarding, committing)
src/graph/   incremental graph lane layout with long-edge elision
src/model/   Qt item models for the commit list (with graph) and the file list
src/ui/      main window, panes, delegates, diff view, commit pane, dialogs, blame, reflog,
             compare-versions and review windows
tests/       Qt Test suites; fixtures are created with the git CLI and results compared with git
```

Dependencies: Qt 6 (Widgets, Concurrent, Test), libgit2 ≥ 1.7, and the Qt Advanced Docking System
(fetched and linked statically at build time). At run time, the `git` program (≥ 2.26) for staging
and committing.

Layering rules:

- `git/`, `graph/` and `model/` do not depend on widgets and are tested without a UI.
- The UI talks to git only through the `git/` layer. Reading uses libgit2; changes to the index, the
  work tree and history made for commit preparation run the `git` program (`GitCli`).
- Long-running work runs on worker threads and reports back through signals.

## 9. Delivery

- **Build:** `cmake -B build -G Ninja && cmake --build build`.
- **Test:** `ctest --test-dir build` (unit tests plus GUI smoke tests run offscreen).
- **CI:** GitHub Actions builds, tests and packages on Ubuntu 24.04 and 26.04 for every push to the
  default branch and every pull request; `v*` tags publish the packages as a GitHub release.

## 10. Success criteria

- Opening a large repository (100k+ commits) shows the first screen of history within a second and
  stays responsive while the rest loads.
- For every supported rev-list option, the displayed commits and parents match git's output in the
  test suite.
- The common review workflow — find a commit, read its diff, see which branches and tags contain
  it, blame a line, compare with another commit — is possible without leaving the application.
- The package installs and runs on each supported Ubuntu release from CI artifacts alone.

## 11. Future directions

- Additional platforms (macOS, Windows).
- Optional running of git hooks for operations that create commits.
