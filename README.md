# gitq

A reimplementation of **gitk**, the git history browser, in C++ with Qt 6 Widgets and libgit2.
The goal is gitk's behaviour and layout on a codebase that is easy to extend.

## Build

Requirements: CMake ≥ 3.28, a C++20 compiler, Qt 6 (Widgets, Concurrent, Test, private GUI headers),
libxcb, libgit2 ≥ 1.7; at run time, `git` (≥ 2.26) for staging and committing. The [Qt Advanced Docking System](https://github.com/githubuser0xFFFF/Qt-Advanced-Docking-System)
is downloaded at configure time and linked statically.

```sh
cmake -B build -G Ninja
cmake --build build
ctest --test-dir build          # unit + GUI smoke tests (run offscreen)
./build/gitq --all              # run inside any git repository
```

Ubuntu packages: `apt install build-essential cmake ninja-build pkg-config qt6-base-dev qt6-base-private-dev libxcb1-dev libgit2-dev`.

### Packages

CI (`.github/workflows/ci.yml`) builds and tests on Ubuntu 24.04 and 26.04 and produces a `.deb` and an
AppImage for each; pushing a `v*` tag attaches them to a GitHub release. `packaging/ci-build.sh` does
the whole build inside an `ubuntu:<version>` container. To build just the `.deb` locally:
`cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build && (cd build && cpack -G DEB)`.

**Build numbers.** Each CI build is numbered with its GitHub Actions run number, the `#N` in the
Actions list. The number is in the package file names (`gitq_0.2.0+25-ubuntu24.04_amd64.deb`,
`gitq-0.2.0+25-ubuntu24.04-x86_64.AppImage`) and on the run's summary page. gitq shows it, with the
commit it was built from, in Help ▸ About and `gitq --version` (`gitq 0.2.0 build 25 (dcce1d7)`), and
the `.deb`'s version carries it (`dpkg -l gitq` shows `0.2.0+25`), so a newer build installs as an
upgrade. To see whether you have the latest build, compare it with the newest successful run on
`master`; pull request runs use up numbers too. Local builds say `(local build)` instead; pass
`-DGITQ_BUILD_NUMBER=<n> -DGITQ_COMMIT=<id>` to `cmake` to number one.

## Usage

The command line is gitk's: `gitq [rev-list options] [revisions] [--] [paths]`, e.g.
`gitq --all`, `gitq master..topic`, `gitq v1.0...v2.0`, `gitq --author=alice -- src/`.

Each repository opens in a tab, and the open tabs are remembered. Started inside a repository, gitq
reopens the previous tabs and adds (or switches to) that repository, applying the command line to it;
started elsewhere, it just reopens the previous tabs. With no tab open, a welcome page lists the
recently opened repositories. File ▸ Open repository (Ctrl-O) opens another one; Ctrl-W closes a tab,
Ctrl-Tab / Ctrl-Shift-Tab switch between them.

Supported rev-list options: revisions, `^rev`, `a..b`, `a...b`, `rev^!`, `rev^@`, `--not`, `--all`,
`--branches[=glob]`, `--tags[=glob]`, `--remotes[=glob]`, `--glob=`, `--date-order`, `--topo-order`,
`--first-parent`, `--merges`, `--no-merges`, `--min-parents`, `--max-parents`, `-n`/`--max-count`,
`--skip`, `--since`/`--after`, `--until`/`--before`, `--author`, `--committer`, `--grep`,
`--all-match`, `-i`, `-F`, `-E`, `--full-history`. Path limiting uses git's default history
simplification and parent rewriting (tested against `git rev-list --parents`).

## Features (gitk parity)

- Tabs: several repositories in one window, restored on the next start; welcome page with recent
  repositories.
- Visual Studio style dockable panes: drag the Commits, Diff, Files or Commit title bar (or its tab, shown at the bottom when panes share an area) to dock it beside another
  pane, tab it with one, or float it in its own window. To dock a floating pane again, drag its title bar onto one of the drop markers
  that appear over the main window. All repository tabs share the layout, which is remembered; View ▸ Reset layout
  restores the gitk arrangement and the View menu reopens closed panes.
- Commit list with graph (one colour per lane, curved lane changes, hollow merge commits, a ring around
  HEAD), ref labels with icons (heads, remotes, tags; the checked-out branch in bold; a branch and its
  upstream at the same commit share a label, otherwise the branch shows ↑ahead ↓behind), author, date
  (relative, "3 hours ago", with the exact time in the tooltip; Preferences switch to absolute dates);
  the row under the mouse is highlighted; streaming load; long edges elided with arrows like gitk; local
  uncommitted / staged changes rows.
- Branch chip at the left of the find bar: whose commits the list shows. The current branch (or the
  command line's revisions) by default; pick all branches, all refs, or one local branch, remote
  branch or tag from a list with a filter field (type to filter, Up / Down and Return to pick). The
  choice replaces only the revisions of the view shown, so its paths, authors and dates still apply;
  with another branch, a remote branch or a tag chosen, the local changes rows aren't listed (they
  go with the branch checked out); each tab keeps its choice across restarts. A ref label's menu
  offers *Show this branch's commits* too, and if the branch shown is removed the list goes back to
  the view's commits.
- Stashes: when there are any, the branch chip offers *Stashes (N)*, which lists the stashes instead
  of the commits, newest first, each labelled `stash@{n}`. A stash's diff has two parts, each with a
  heading: *Staged* (what was in the index, against the commit it was made on) and *Unstaged and
  untracked* (the work tree against that index, with the untracked files of `git stash -u`). A file
  both staged and changed again is in each part, folded and expanded on its own; the file list has a
  node per part. The header's Parent link leads back to the commits, at the stash's base. Selecting
  two stashes compares their work trees. Viewing only: stashes are made, applied and dropped with
  git, and the list follows (it goes back to the commits when the last one is gone).
- Multi-line commit list (View menu): author and date under the headline, the commit id at the top
  right (shortened when the row is narrow).
- Range of commits: Shift+click (or drag) in the commit list selects a continuous range of rows and
  shows their combined diff, from the oldest one's parent to the newest one (local changes rows
  included); a note says when the range isn't a single line of history.
- Find bar above the list: back/forward history buttons, one search field with match-case (Aa) and
  regex (.*) toggles and previous / next arrows, and a chip choosing what to search: text in all fields /
  headline / message / author / committer, *touching paths*, *adding/removing string* (`-S`), *changing
  lines matching* (`-G`); matches are bold, Return / Shift-Up / Shift-Down / `?` move between them.
  The chip's *commit id* mode (`g`) goes to a commit by id prefix, ref name or any revision.
- Details pane: a header card with the author's initials in a coloured circle, the subject as a heading,
  author and committer with relative and exact dates, the commit id (click to copy), the commit's ref
  labels, clickable Parent/Child links and Branches / Follows / Precedes (computed in the background);
  then the message and the diff. Merges show a combined (`--cc`) diff. Each file starts with a header bar
  (status badge, directory and file name with a button after it that copies the path, +added / −removed
  lines and a five-block bar); the header of the file being read sticks to the top of the pane, and
  clicking it goes back to the file's start. The sticky header also names the function the line
  under it is in (`src.c › int main(void)`): the nearest function line above it on that line's side,
  or what the hunk's `@@` line names, by git's default rule (a line starting with a letter, `_` or
  `$`); in rendered Markdown, the section heading. Chips after the path stand for git's extended header
  lines: `+x` / `−x` for a file made executable or no longer, `executable` / `symlink` for such a new
  file, other mode changes as `file → symlink`, and `renamed 92%` (how similar a renamed file is);
  their tooltips give the modes. A rename or mode change alone says "No changes to the content".
  The arrow at the left of a header bar folds the file's diff away, to one row saying how many
  lines changed with a *Show* button; the diff pane's menu has *Fold file*, *Fold all files* and
  *Show all files*. When a commit changes other files too, generated files start folded: those the
  `linguist-generated` attribute marks (as on GitHub; `-linguist-generated` opens them), lock files
  (`package-lock.json`, `yarn.lock`, `Cargo.lock`, `go.sum`, ...), minified scripts and source maps,
  as do diffs of 1,500 changed lines or more. A file stays folded or open while its diff is the
  same; going to one of its lines (search results, blame) opens it.
  Removed and added lines have tinted backgrounds (the text keeps its colour, the +/- marks take the
  line's); in a removed line and the most similar added line the changed words get a stronger tint.
  Code is syntax highlighted by a small built-in highlighter (keywords, types, strings, comments,
  numbers, functions, preprocessor lines, markup tags) for C/C++, Java/Kotlin/C#, JavaScript/TypeScript,
  Go, Rust, Swift, PHP, Python, shell, Ruby, Perl, Tcl, CMake, Make, SQL, Lua, JSON, XML/HTML, CSS and
  config files; old and new sides are followed separately through block comments and multi-line
  strings. Preferences can turn it off.
  Side by side, the old version is on the left and the new on the right, similar lines facing each
  other, missing lines hatched and long lines wrapped to the column width (laid out again when the
  pane is resized); the new side's line numbers are between the columns.
  The unchanged lines a diff leaves out can be shown where they are: buttons after a hunk's `@@`
  line show 20 more lines above it (*↑ 20 lines*), 20 below the hunk before (*↓ 20 lines*) or all
  of them (*Show all*), and a row after a file's last hunk shows the rest of the file. The diff
  menu's *Show whole file* opens every gap of a file and *Collapse unchanged lines* closes them.
  *Whole function* on a hunk's `@@` line shows the rest of the function the hunk is in, as
  `git diff -W` would: from its function line (and the comment right above it) to the line before
  the next function, blank lines left out.
  In rendered Markdown, the lines shown are rendered too.
  The lines are for reading only: hunks, and staging them, stay as git made them. They stay shown
  while the file's diff is the same (another file selected and back, side by side), not when it
  changes (more context, a hunk staged).
  Code a commit moves, within a file or to another one, is marked as moved rather than removed and
  added, like `git diff --color-moved`: the lines are tinted purple where they were removed and teal
  where they were added, with a bar beside each moved run. The run's first line has a link to the
  other end (*moved to b.c:12 ↓*, *moved from a.c:40 ↑*) that scrolls there and selects the lines.
  A run must hold at least 20 letters and digits, so a stray `}` doesn't count. Lines that only
  changed their indentation are still found moved, but not when they stay in place (code wrapped in
  a new `if`). Code that moved and was also edited on the way, which git doesn't find, is one run
  too: a few lines changed, added or left out between the lines that moved as they were, and lines
  at either end changed only a little (a function renamed). Its changed lines keep the red and green
  tint inside the run's bar, its links say *edited*, and a *compare* link after them shows the diff
  of the two ends in a popup. Preferences can turn this off.
  Symbol renames are folded: when the same word is swapped for another on three changed lines or
  more of code (files of a language the syntax colours know) and that is all that changed on them,
  a banner at the top of the diff names the rename (*Renamed: m_count → m_total on 37 lines,
  folded*) and each such removed and added line is one row, marked `~` and tinted amber, the new
  word marked and the old line in its tooltip, so that the real changes stand out. Side by side, the pair keeps its row with the same tint. The banner's
  *Show as changes* (or *Fold symbol renames* in the ⋯ menu) shows them as ordinary changes. Line
  diffs only: word diffs show the swapped words anyway.
  A changed image (PNG, JPEG, GIF, BMP, WebP, SVG...) is shown rather than "Binary files differ":
  *Side by side* puts both versions next to each other at the same scale, *Onion skin* lays the new
  one over the old with a slider for its opacity, and *Swipe* shows the old version left of a divider
  you drag across and the new one right of it. Sizes and formats are in the comparison's tool bar;
  small images are enlarged with square pixels, and an SVG's text diff follows its pictures. The
  mode chosen is remembered.
  Markdown files (`.md`, `.markdown`...) are shown rendered, still one row per line of the file:
  headings are large, emphasis, code and links are formatted with their markup hidden, lists get
  bullets, quotes a bar, tables line up, code blocks are highlighted in their fence's language and
  pictures (`![alt](path)`, `<img src>`) are read from the repository at the matching version.
  Removed and added lines keep their tint, changed words and line numbers; each hunk's bar names
  the section it is in (`@@ Installation · lines 12–15`). A *Source | Rendered* switch on the file's
  header bar applies to all Markdown files and is remembered. Full tree mode and the review window
  render them too.
  A strip in the diff's scroll bar marks where the removed, added and moved lines, the files and the
  search hits are.
  Double-clicking a word marks it wherever it is in the diff, as a whole word (`m_foo`, not in
  `x_m_foo`), with marks in that strip and the count in the status bar; it stays marked in other
  diffs until it is double-clicked again or Esc is pressed.
  A gutter shows old and new line numbers (the result's for merges; one column in Tree mode); clicking
  it selects the line, right-clicking it opens the line's menu.
- Diff tool bar in one compact row: Diff / Old / New version, unified or side-by-side diff, lines of
  context, ignore space change,
  line / markup words / color words, diff search (finds as you type; arrows or Ctrl-R / Ctrl-S for the
  previous / next match); the ⋯ menu wraps long lines and chooses how submodule changes are shown.
  It also has git diff's other white space options (ignore all white space, white space at line
  ends, blank lines) and its algorithms (Myers, minimal, patience, and the indent heuristic); hunks
  of such diffs are staged as shown, changes in white space only staying as they are. Added lines'
  white space errors are marked as `git diff --check` finds them (trailing white space, a space
  before a tab in the indent, a carriage return, which is always shown as ␍); the ⋯ menu turns that off.
- File list (a tree view) in four modes: *Flat* lists the changed files (scrolls to the file, tracks
  the file on screen), *Grouped* puts them under a node per folder, *Tree* under nested folders,
  *Full tree* browses all files of the commit in nested folders (file contents); each changed file has a status badge and its added /
  removed line counts (with a five-block bar when the pane is wide enough), and each folder those of
  the files in it together (in *Tree*, of all files below it); a submodule is a node
  that expands to its changed files. The selection follows the diff, clicks and arrow keys move the
  diff, and it survives refreshes and mode changes; a collapsed folder keeps the files selected in
  it and shows them with a tint.
- Submodules: a commit that moves a submodule lists the submodule's commits in between
  (⋯ ▸ Submodule changes: *Commits in between*, the default); expanding its node in the file list adds
  its file changes to the diff as ordinary files under the submodule's path (collapsing takes them out), *Full diff* does that for every submodule, *Summary*
  shows git's `Subproject commit` lines. Works for nested submodules and local changes inside them.
  Commit ids in the list and *[open in tab]* open the submodule in a tab of its own; blame, line
  origin, external diff and Tree mode reach into submodules; a path inside a submodule matches the
  commits that move it.
- Views: new / edit / delete, remembered views, gitk's view dialog fields.
- Context menus: diff this ↔ selected / marked, make patch, create tag, copy commit reference,
  write commit to file, create branch, cherry-pick, revert, reset (soft/mixed/hard), mark / return to
  mark / find common descendant / compare with marked; branch label menu (checkout, rename, remove,
  copy, show the branch's reflog, compare with the previous version or the upstream); file menu (highlight this too/only, external diff, blame parent/this commit, copy path);
  diff menu (show origin of this line, blame this line).
- Preferences (general, colours, fonts), List references (F2), gitk key bindings (Help ▸ Key bindings).

## Commit preparation

Beyond gitk, gitq prepares and makes commits (details in [docs/COMMIT_PREPARATION.md](docs/COMMIT_PREPARATION.md)):

- The *Local uncommitted changes* row (unstaged, now including untracked files) and the *Local changes
  checked in to index* row (staged, what gets committed) stay separate, as in gitk.
- Stage / discard (delete, for new files) or unstage whole files from buttons on the diff's file
  header bars, the file list (a button on the row under the mouse, multi-selection, Stage all /
  Unstage all, context menu) or the diff's context menu.
- Stage / discard / unstage single hunks from buttons on each `@@` line, also in rendered Markdown.
  A hunk is looked up again before it is applied, so a file changed in the meantime is never patched
  wrongly.
- git runs in the background. Until the diff shows the outcome, the button clicked disappears, the
  others are disabled (so a double click doesn't act twice), and the Diff and Files panes show a
  spinner.
- Discarded and deleted content is backed up in the object database; Edit ▸ Undo last discard
  restores it.
- The Commit pane: message editor with a 72-column guide and summary length hints, a draft kept
  across restarts, amend (with a warning for pushed commits), sign-off, and Commit (Ctrl+Return).
  It runs `git commit`, so hooks and commit signing work.
- The local changes refresh on their own after git changes the repository and when gitq becomes the
  active application.

## Reflog and lost commits

File ▸ Reflog (F3), or *Show this branch's reflog* in a branch label's menu, opens the reflog of
HEAD or of a branch: where it pointed before, newest first (`HEAD@{0}`, `HEAD@{1}`, ...), and what
moved it (`commit (amend): ...`, `reset: moving to HEAD~2`, `rebase (finish): ...`). The ref is
chosen at the top; the remote branches' reflogs (updated by fetches) are there too. A commit that no
branch, tag or remote branch contains any more, such as one lost to a reset, an amend or a rebase,
is marked *(lost)*, and *Only lost commits* lists just those.

- *Show in list* (or a double click) selects the commit in the commit list. A commit the view
  doesn't contain is added to the list with a label naming its entry (`HEAD@{2}`), so the graph
  shows where it forked off. The label's menu creates a branch there or takes the commit out of the
  list again; choosing another view or branch drops it too.
- *Diff with current* shows the diff from the commit to the one the ref points to now: what an
  amend or a reset changed.
- *Create branch...* keeps a lost commit. The context menu can also reset the current branch to it,
  check it out or copy its id.
- *Compare versions* compares the branch as it was at that entry with the branch now (see below).

git keeps a lost commit while the reflog lists it (unreachable entries expire after 30 days by
default), then deletes it. The window follows the repository: after a branch is created the commit
is no longer marked lost.

## Comparing versions of a branch

After a rebase, an amend or a force-push, *Compare with previous version* in a branch label's menu
shows what changed between the old version of the branch and the new one, like `git range-diff`.
*Compare with origin/topic* compares a local branch with its upstream instead. Any earlier version
can be chosen at the top: the upstream and the positions in the branch's reflog.

- The list pairs each commit of the old version with its counterpart in the new one, in the new
  version's order: `=` unchanged, `!` changed, `<` only in the old version (dropped), `>` only in
  the new one (added). Commits pair up as git pairs them: identical changes first, then by how
  little they differ; a commit changed too much counts as dropped and added.
- Below it, each pair that differs shows the diff of the two patches, as git range-diff does: each
  line has two marks, the first comparing the versions, the second the commit's own change (`-+`
  a line the old commit added, `++` one the new commit adds). The commit message and author are part
  of the patch, so a reworded commit shows too. *Side by side* puts the old patches on the left.
- The history both versions are based on is left out: by default the branches that contain neither
  version (`master` after a rebase onto it), or a branch chosen under *Leave out*.
- A double click (or the context menu) shows the old or the new commit in the commit list, labelled
  like `topic@{1}~2` when the view doesn't contain it.

## Reviewing a branch

File ▸ Review branch (F6), or *Review this branch* in a branch label's menu, opens the changes the
branch makes since it left its base: the diff from the merge base of the two to the branch, so that
what the base got meanwhile stays out. The base is picked for you (origin's default branch, else
`main`, `master`, `trunk` or `develop`) and can be changed at the top; it is remembered per branch.

- Each file has a *Viewed* checkbox, in the file list and at the right end of its header bar in the
  diff (Space checks the file chosen in the list). Above the list, *3 of 7 files viewed* and a bar
  show how far you are; viewed files are dimmed, *Hide viewed files* leaves them out of the diff,
  and *Next unviewed* (N) goes to the next file still to read.
- The marks are kept in `.git/gitq/reviews.json`, with what each file's changes were when you
  checked it. When the branch moves (a new commit, an amend), a file whose changes are not the ones
  you viewed is unchecked again and its box shows a dot: changed since viewed. A rebase that leaves
  a file's changes as they were keeps its mark, even though its line numbers moved.
- Everything stays local: no hosting service is involved, nothing is pushed.

## Differences from gitk

- Blame opens a built-in blame window instead of launching `git gui blame`.
- History operations go through libgit2, so **git hooks are not run** for cherry-pick/revert
  commits. Conflicted cherry-picks/reverts are left in the work tree for resolution with git.
  Staging and committing (see above) run the `git` program instead, so hooks, signing and filters
  such as git-lfs apply there.
- Commit preparation (staging hunks and files, the Commit pane) is gitq's own; gitk leaves it to
  `git gui`.
- `--first-parent` views show only the followed parent (git prints all parents).
- Settings live in `~/.config/gitq/gitq.conf`, not `~/.config/git/gitk`.
- The commit list, diff, file list and commit message are dockable panes rather than a fixed layout.

## Layout

```
src/git/     git layer (no widgets): Repository, RevArgs, LogLoader, DiffEngine, Ops, Search,
             Blame, NearbyRefs, Reflog, RangeDiff, Review (libgit2); MovedLines (moved code in a diff); GitCli (runs git), Staging (stage / unstage / discard
             files and hunks, commit)
src/graph/   GraphLayout: incremental lane assignment with long-edge elision
src/model/   CommitModel (list + graph), FileListModel
src/ui/      MainWindow (tabs, menus, panes), RepoTab (one repository's views and commands), WelcomePage,
             GraphDelegate, BranchPicker, DiffView, CommitPane, dialogs, BlameWindow, ReflogWindow,
             RangeDiffWindow, ReviewWindow
tests/       Qt Test suites; fixtures are built with the git CLI and compared with git's output.
             bench_load / bench_diff are manual benchmarks.
```

Debug aid: `GITQ_SCREENSHOT=out.png gitq ...` saves a screenshot after loading and exits;
`GITQ_TIMING=1` prints load times.

## License

GPL v2 (see `COPYING`), like gitk.
