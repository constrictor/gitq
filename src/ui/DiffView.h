// The commit details + diff text pane (gitk's lower-left pane).
#pragma once

#include "git/CommitInfo.h"
#include "git/DiffEngine.h"
#include "git/MovedLines.h"
#include "git/NearbyRefs.h"
#include "git/Search.h"
#include "ui/Markdown.h"
#include "ui/RefPills.h"

#include <QHash>
#include <QImage>
#include <QMap>
#include <QPlainTextEdit>
#include <QSet>
#include <functional>
#include <optional>

class QFrame;
class QPainter;
class QSyntaxHighlighter;
class QTimer;

namespace gitq {

struct DiffLineInfo {
    // The file's FileDiff::id(): its path, unless it is in more than one section of the diff
    // (FileDiff::pathOfId() gives the path). The `path` arguments of DiffView's functions are ids
    // too, and so are the paths it reports (files(), fileAtTop(), its signals).
    QString path;
    QChar kind;        // '+', '-', ' ' or null for non-content lines
    int oldLine = 0;   // 1-based, 0 if n/a
    int newLine = 0;
    int hunk = -1;     // index of the hunk in the file's diff (its "@@" line and body), -1 if none
};

class DiffView : public QPlainTextEdit {
    Q_OBJECT
public:
    enum Mode { ShowDiff, ShowOld, ShowNew };
    enum WordMode { LineDiff, MarkupWords, ColorWords };

    // Buttons on file header bars and hunk lines of local changes.
    enum Action { StageAction = 1, UnstageAction = 2, DiscardAction = 4, DeleteAction = 8 };
    enum ActionSet {
        NoActions,
        WorkdirActions,   // "Local uncommitted changes": stage, discard / delete
        IndexActions,     // "Local changes checked in to index": unstage
    };

    explicit DiffView(QWidget *parent = nullptr);

    void clearAll();
    // Commit header (author, parents, children, message). `refs` are the refs at this commit.
    using Link = QPair<Oid, QString>;   // id, headline
    // The header is a "card": the author's initials in a circle, the subject as a heading, author
    // and dates, the commit id (click to copy), ref labels, parents and children; then the message.
    void showHeader(const CommitInfo &c, const QList<RefInfo> &refs, const QString &headBranch,
                    const QList<Link> &parents, const QList<Link> &children, const QString &dateFormat);
    void showRangeHeader(const QString &text);
    void showNearby(const NearbyRefs &nearby, int maxRefs);
    // A diff in sections (DiffResult::sections) has a heading before each section's files, and
    // a chip naming the section on each file's header bar.
    void appendDiff(const DiffResult &diff);
    // Replaces the diff shown below the header (nothing if no diff was appended yet).
    void replaceDiff(const DiffResult &diff);
    // A file's contents (Tree mode). A Markdown file is rendered like its diffs, showing
    // `pictures` (repository path -> contents, see DiffEngine::markdownPictures()).
    void showFileContents(const QString &path, const QString &text, const QHash<QString, QByteArray> &pictures = {});

    void setMode(Mode m) { m_mode = m; }
    // Whether the gutter shows line numbers (not for texts whose numbers mean nothing to the reader,
    // like a diff of two patches). Takes effect with the next appendDiff().
    void setLineNumbers(bool on) { m_lineNumbers = on; }
    void setWordMode(WordMode m) { m_wordMode = m; }
    // Whether code the diff moves (MovedLines) is marked: moved lines in colours of their own, the
    // first line of each run with a link to the other end. Line diffs of the changes only; takes
    // effect with the next appendDiff().
    void setMarkMoved(bool on) { m_markMoved = on; }
    // The moved runs marked in the diff shown.
    const QList<MovedBlock> &moves() const { return m_moves; }
    // The move a line of the diff belongs to (-1: none); `old`: whether it is the removed end. In
    // side by side rows, the side under `viewportPos`.
    int moveAt(const QPoint &viewportPos, bool *old = nullptr) const;
    // Shows the other end of a move, seen from its `fromOld` end: scrolls to it and selects its lines.
    bool goToMoveEnd(int move, bool fromOld);
    // The link to the other end at the start of a move's `old` (or added) end, in viewport
    // coordinates; null if not shown.
    QRectF moveLink(int move, bool old) const;
    // A move whose lines changed as they moved (MovedBlock::edited) also has a "compare" link next
    // to that one, which shows the diff of its two ends in a popup (showMoveDiff()).
    QRectF moveCompareLink(int move, bool old) const;
    // The diff of a move's two ends: one file, titled with where it moved, its lines as they were
    // and as they are (lines only indented differently shown as unchanged).
    DiffResult moveDiff(int move) const;
    // Shows moveDiff() in a popup below the link on the `old` (or added) end, or below the view's top.
    bool showMoveDiff(int move, bool old);

    // Folding files: the arrow at the left of a file's header bar folds its diff away, to one row
    // saying what is hidden, with a "Show" button. When the diff has other files, generated files
    // (DiffEngine::isGenerated()) and diffs of kFoldLines changed lines or more start folded. A
    // file folded or opened stays so while its diff is the same.
    static constexpr int kFoldLines = 1500;
    bool canFold(const QString &path) const;   // the file is shown, with something to fold
    bool isFolded(const QString &path) const;
    void setFolded(const QString &path, bool folded);
    void setAllFolded(bool folded);
    // Whether some file shown can be folded / is folded.
    bool anyFolded(bool folded) const;
    // The fold arrow of `path` (the sticky header's when it covers the file's own bar) and the
    // "Show" button of its folded row, in viewport coordinates; null if not shown.
    QRectF foldButton(const QString &path) const;
    QRectF unfoldButton(const QString &path) const;

    // Changed images (FileDiff::image) are shown above their file's diff: side by side, as an onion
    // skin (the new version over the old one, its opacity set with a slider) or swiped (the old
    // version left of a divider dragged across, the new one right of it).
    enum ImageMode { ImageSideBySide, ImageOnionSkin, ImageSwipe };
    void setImageMode(int mode);
    int imageMode() const { return m_imageMode; }
    double onionOpacity() const { return m_onion; }
    double swipePosition() const { return m_swipe; }
    // The images shown: their paths, in order.
    QStringList imagePaths() const;
    // Parts of the comparison of the `image`th image, in viewport coordinates (null if not shown):
    // a mode's button, the comparison area (where swiping is dragged), the onion skin's slider.
    QRectF imageModeButton(int image, int mode) const;
    QRectF imageArea(int image) const;
    QRectF imageSlider(int image) const;
    // Markdown files (FileDiff::markdown, and file contents) are shown rendered: one row per line
    // of the file as for its source, with the markup taken out and the text formatted (headings,
    // emphasis, lists, quotes, code, tables, pictures). The header bar of each has a
    // Source | Rendered switch, which applies to all of them (Settings::renderMarkdown).
    void setMarkdownRendered(bool on);
    bool markdownRendered() const;
    // Whether the file at `path` is shown rendered.
    bool isRendered(const QString &path) const;
    // A segment of the Source | Rendered switch on the header bar of `path`, in viewport
    // coordinates (the sticky header's when it covers the file's own bar); null if not shown.
    QRectF markdownModeButton(const QString &path, bool rendered) const;
    // The pictures that rendered Markdown shows (repository paths, in order, each once), and
    // those of them that could be read as images.
    QStringList pictures() const;
    // Side by side: old and new versions in two columns (two-way diffs in Diff mode; the line /
    // word diff choice doesn't apply). Takes effect with the next appendDiff().
    void setSideBySide(bool on);
    bool sideBySide() const { return m_sideBySide; }
    // The chips on the header bar of the file at `path` ("+x", "renamed 92%", ...), and where the
    // `i`-th one is in the viewport (null if not shown).
    QStringList headerChips(const QString &path) const;
    QRectF headerChip(const QString &path, int i) const;
    // White space errors on added lines marked, as git diff --check finds them: trailing white space
    // (a carriage return too) and spaces before a tab in the indent. A carriage return is always
    // shown, as ␍.
    void setWhitespaceErrors(bool on);
    bool whitespaceErrors() const { return m_whitespaceErrors; }
    // The white space errors of the text of an added line (start, length).
    static QList<QPair<int, int>> whitespaceErrorRanges(const QString &line);
    // What a white space error at `pos` of the row at viewport position `at` is; empty if none.
    QString whitespaceErrorAt(const QPoint &at) const;
    // Whether the next showHeader() shows the commit message below the card ("Selected files only"
    // leaves it out: the files' diffs are what is wanted).
    void setShowMessage(bool on) { m_showMessage = on; }
    // Which buttons the next appendDiff() shows; `hunks`: also on each hunk (in Diff mode, not an
    // old / new version).
    void setActions(ActionSet set, bool hunks) {
        m_actionSet = set;
        m_hunkActionsOn = hunks;
    }
    ActionSet actionSet() const { return m_actionSet; }
    // The buttons (Action flags) the file at `path` of the diff shown has on its header / its hunks.
    int fileActions(const QString &path) const;
    int hunkActions(const QString &path) const;
    // Text of an action's button ("Stage", "Stage hunk", ...).
    static QString actionLabel(int action, bool hunk);
    // A staging operation runs: no button acts until clearActionsBusy(). The buttons of `files`
    // (their header bars and hunks) and of hunk `hunk` of `hunkFile` disappear; the others are shown
    // disabled. Kept while diffs are shown, until cleared.
    void setActionsBusy(const QStringList &files, const QString &hunkFile = {}, int hunk = -1);
    void clearActionsBusy();
    bool actionsBusy() const { return m_actionsBusy; }
    // The diff shown (the last appendDiff()).
    const DiffResult &result() const { return m_lastResult; }

    // The unchanged lines a file's diff leaves out (before its first hunk, between hunks, after the
    // last one) can be shown: buttons where they are show kExpandStep more of them above the hunk
    // below, below the hunk above, or all of them. They come from the file's two versions, which
    // `reader` reads when first wanted (DiffEngine::fileVersions(); without a reader, no buttons).
    // Two-way diffs only. The lines shown of a file stay while its diff is the same.
    using VersionsReader =
        std::function<bool(const DiffResult &, const FileDiff &, QStringList *oldLines, QStringList *newLines)>;
    void setVersionsReader(VersionsReader reader) { m_versionsReader = std::move(reader); }
    enum Expand { ExpandUp, ExpandDown, ExpandAll };
    static constexpr int kExpandStep = 20;
    // Shows more of gap `gap` of the file at `path`, the lines before its gap-th hunk (gap = the
    // number of hunks: after the last one). False if there is nothing more to show that way.
    bool expandGap(const QString &path, int gap, int how);
    // Whether some unchanged lines of the file at `path` are hidden and can be shown; whether some
    // are shown.
    bool canExpand(const QString &path) const;
    bool hasExpanded(const QString &path) const;
    // Shows every unchanged line of the file; hides the ones shown again.
    bool expandWholeFile(const QString &path);
    void collapseExpanded(const QString &path);
    // The button doing `how` (Expand) to gap `gap` of the file at `path`, in viewport coordinates;
    // null if not shown.
    QRectF gapButton(const QString &path, int gap, int how) const;
    // Shows the unchanged lines of the function hunk `hunk` of the file at `path` is in, as git diff
    // -W does: from the function line its first change is under (and the comment lines right above
    // it) to the line before the next function line after its last change, blank lines left out.
    // Function lines are those git's default rule takes for one (starting with a letter, '_' or '$'),
    // as the hunks' "@@" lines name. False if nothing more is shown.
    bool expandFunction(const QString &path, int hunk);
    // The "Whole function" button of hunk `hunk` of `path`, in viewport coordinates; null if not shown.
    QRectF functionButton(const QString &path, int hunk) const;
    // The function (or for rendered Markdown, the section) the line at the top of the view is in,
    // as the sticky header shows it after the path; empty if none.
    QString stickyFunction() const;

    // Symbol renames: a word swapped for the same other word on kMinRenameLines changed lines or
    // more, where that (with other such renames) is all that changed, in files of a known language
    // (Syntax::languageFor(): code, not text). A banner at the top of the
    // diff names them; folded (Settings::foldRenames), each such removed and added line is one row,
    // the new line with the renamed words marked, so that the other changes stand out. Side by
    // side, the pair keeps its row, tinted as a rename. Line diffs of two-way diffs in Diff mode.
    void setFoldRenames(bool on);
    bool foldRenames() const;
    static constexpr int kMinRenameLines = 3;
    // The renames of the diff shown, most lines first: "from → to" and how many lines.
    QList<QPair<QString, int>> renames() const;
    // Rows that are folded renames.
    int renameRows() const { return int(m_renameRows.size()); }
    // The banner's button (folds or unfolds), in viewport coordinates; null if not shown.
    QRectF foldRenamesButton() const;

    void scrollToFile(const QString &path);
    void scrollToTop();
    QString fileAtTop() const;
    // The visual line where a file's diff starts (-1 if not shown): with the scroll bar's value
    // (the line on top), where the view is within the file.
    int fileTopLine(const QString &path) const;
    // Paths of the files shown, in order.
    QStringList files() const;
    DiffLineInfo lineInfoAt(const QPoint &viewportPos) const;
    // Scroll to the given line of a file's diff (new side when `newSide`), returns success.
    bool scrollToLine(const QString &path, int line, bool newSide);
    // Hunks of a file's diff: how many are shown, the visual line of the `hunk`th one's "@@" line
    // relative to the top of the view (none if not shown), and scrolling so that line is
    // `lineOffset` lines below the top (false if not shown).
    int hunkCount(const QString &path) const;
    std::optional<int> hunkLineOffset(const QString &path, int hunk) const;
    bool scrollToHunk(const QString &path, int hunk, int lineOffset);
    // The button after the path in the header bar of the file at `path` that copies the path, in
    // viewport coordinates (the sticky header's when it covers the file's own bar); null if not shown.
    QRectF copyPathButton(const QString &path) const;
    // The `action` button on the "@@" line of the `hunk`th hunk of `path`, in viewport coordinates;
    // null if not shown.
    QRectF hunkButton(const QString &path, int hunk, int action) const;
    // Reviewing: the header bar of each file of `states` (path -> ViewedState) gets a "Viewed"
    // checkbox; clicking it emits viewedToggled().
    enum ViewedState { NotViewed, Viewed, ChangedSinceViewed };
    void setViewedFiles(const QHash<QString, int> &states);
    // Where the "Viewed" checkbox of `path` is, if its header bar is visible (null otherwise).
    QRectF viewedButton(const QString &path) const;

    // Diff-pane search (gitk's "Search" field).
    void setSearchText(const QString &text);
    bool searchNext(bool backward);
    // A word marked wherever it is in the diff, as a whole word, with marks in the scroll bar:
    // double-clicking a word marks it; double-clicking it again, or Esc, clears the marks. It stays
    // marked in other diffs shown. Empty: none.
    void setMarkedWord(const QString &word);
    QString markedWord() const { return m_markedWord; }
    int markedWordCount() const { return m_markedCount; }   // places marked
    // The scroll bar strip's marks of the marked word (fractions of the document).
    QList<double> markedWordMarks() const;
    // Highlight find-bar matches in the comment part.
    void setFindSpec(const FindSpec &spec);

    void applyFonts();

    struct WordRange {
        int start;
        int len;
        quint8 kind;   // OldStyle / NewStyle; ErrorStyle: a white space error (setWhitespaceErrors());
                       // RenameStyle: a renamed word (setFoldRenames())
    };
    // Ranges of the words that differ between two versions of a line, positions shifted by
    // `offset` (the +/- mark); returns how similar the lines are (0: nothing in common, 1: same).
    static double changedWords(const QString &oldText, const QString &newText, int offset, QList<WordRange> *oldRanges,
                               QList<WordRange> *newRanges);
    // Pairs (old index, new index) of similar lines in a change, in order.
    static QList<QPair<int, int>> pairSimilarLines(const QStringList &olds, const QStringList &news);
    // The words swapped (old, new) between two versions of a line if that is all that changed:
    // identifiers replaced one for one; none otherwise. `newRanges`: where the new words are,
    // shifted by `offset`; `oldRanges` likewise.
    static QList<QPair<QString, QString>> wordSwaps(const QString &oldText, const QString &newText, int offset = 0,
                                                    QList<WordRange> *oldRanges = nullptr,
                                                    QList<WordRange> *newRanges = nullptr);

signals:
    void commitLinkActivated(const gitq::Oid &id);
    // Open the submodule at `path` in a tab, at `commit` (null: the commit it was changed to).
    void submoduleOpenRequested(const QString &path, const gitq::Oid &commit);
    void fileAtTopChanged(const QString &path);
    // The "Viewed" checkbox of `path` was clicked: it is to be `viewed` now.
    void viewedToggled(const QString &path, bool viewed);
    void diffContextMenu(const gitq::DiffLineInfo &info, const QPoint &globalPos);
    void statusMessage(const QString &text, int timeout);
    // A button of a file header bar / of a hunk was clicked (Action).
    void fileActionRequested(const QString &path, int action);
    void hunkActionRequested(const QString &path, int hunk, int action);

protected:
    void mouseMoveEvent(QMouseEvent *e) override;
    void mouseReleaseEvent(QMouseEvent *e) override;
    void mousePressEvent(QMouseEvent *e) override;
    void leaveEvent(QEvent *e) override;
    void contextMenuEvent(QContextMenuEvent *e) override;
    void paintEvent(QPaintEvent *e) override;
    void resizeEvent(QResizeEvent *e) override;
    void changeEvent(QEvent *e) override;
    bool viewportEvent(QEvent *e) override;
    void mouseDoubleClickEvent(QMouseEvent *e) override;
    void keyPressEvent(QKeyEvent *e) override;

private:
    friend class DiffHighlighter;
    friend class HeaderObjects;
    friend class LineGutter;
    friend class MarkerScrollBar;
    enum Style : quint8 {
        HeaderStyle, PlainStyle, OldStyle, NewStyle, HunkStyle, FileSepStyle, ErrorStyle, MetaStyle,
        SplitStyle,   // a side-by-side row; see m_splitRows
        GapStyle,     // the place of unchanged lines not shown, with buttons to show them; see m_gapRows
        RenameStyle,  // a removed and an added line differing by a rename, folded; see m_renameRows
        BannerStyle,  // the banner naming the renames
        FoldStyle,    // a folded file's row, saying what it hides; see m_foldRows
        SectionStyle, // the heading of a section of the diff (DiffResult::sections); see m_sectionRows
    };
    // A side-by-side row: the old side in the first m_splitWidth characters, the new side after
    // kSplitMiddle more. Kinds: '-' removed, '+' added, ' ' context, null for no line.
    struct SplitRow {
        QChar left, right;
    };
    // Moved code: the block range of each end of a move.
    struct MoveRows {
        int oldFirst = -1, oldLast = -1, newFirst = -1, newLast = -1;
    };
    static constexpr int kSplitMiddle = 8;   // characters between the sides (new line numbers)
    // A file's header bar: status badge, path, line counts.
    struct FileHeader {
        QString path;
        QString title;      // path, or "old → new" for renames and copies
        bool plainTitle = false;   // FileDiff::title: shown as it is, not as a folder and a name, no copy button
        QChar status;       // A, M, D, R, C, T; null in Tree mode
        int added = 0, removed = 0;
        bool binary = false;
        bool submodule = false;
        bool markdown = false;   // a Markdown file: the Source | Rendered switch
        int actions = 0;    // buttons (Action flags)
        // Chips after the path: how the file's mode changed, how similar a renamed or copied file
        // is (from its diff's extended header lines, which are then not shown).
        struct Chip {
            QString text, tip;
        };
        QList<Chip> chips;
        QString function;   // the sticky header: the function the line under it is in
        bool foldable = false, folded = false;   // the fold arrow
    };
    static QList<FileHeader::Chip> chipsOf(const FileDiff &f);
    // A diff in sections: the chip naming the section of `f` on its header bar ("staged",
    // "unstaged"; "untracked" for an untracked file), so that the sticky header says it too and
    // a file in two sections is told apart at a glance.
    QList<FileHeader::Chip> sectionChips(const FileDiff &f) const;
    // A section's heading: its title, how many files and lines it changes ("no changes").
    static QString sectionText(const DiffResult &diff, int section);
    static QColor sectionBg();
    // Adds the lines of a file's diff before its first hunk that are shown: not the paths, nor what
    // the header bar's chips show, nor "Binary files differ" for images; a note if nothing at all
    // would be shown.
    void addFileMetaLines(const FileDiff &f, const DiffLineInfo &fileMeta);
    // The tooltip of a header bar's chip at a viewport position (empty if none).
    QString chipTipAt(const QPointF &pos) const;
    // A clickable button painted over the text.
    struct Button {
        QRectF rect;
        QString path;
        int hunk = -1;      // -1: a file button
        int action = 0;     // Action, or CopyPathButton
        QString text = QString();   // label of a button that has its own (the gaps')
    };
    // Button::action of the button after a header bar's path, which copies the path.
    static constexpr int CopyPathButton = 0x100;
    // Button::action of the link at the start of a moved run to its other end (Button::hunk: the
    // move); MoveFromLink on the added end, MoveToLink on the removed one.
    static constexpr int MoveFromLink = 0x200;
    static constexpr int MoveToLink = 0x400;
    // Button::action of an image comparison's mode buttons (Button::hunk: the ImageMode).
    static constexpr int ImageModeButton = 0x800;
    static constexpr int ViewedButton = 0x1000;     // a file's "Viewed" checkbox
    // A segment of a Markdown file's Source | Rendered switch (Button::hunk: 1 Rendered, 0 Source).
    static constexpr int MarkdownModeButton = 0x2000;
    // Button::action of a gap's buttons (Button::hunk: the gap): ExpandUpButton << Expand.
    static constexpr int ExpandUpButton = 0x4000;
    static constexpr int ExpandDownButton = 0x8000;
    static constexpr int ExpandAllButton = 0x10000;
    static bool isExpandButton(int action) {
        return action == ExpandUpButton || action == ExpandDownButton || action == ExpandAllButton;
    }
    // Buttons that act (and show) while a staging operation runs.
    // The "Whole function" button on a hunk line (Button::hunk: the hunk).
    static constexpr int FunctionButton = 0x20000;
    // The renames banner's button.
    static constexpr int FoldRenamesButton = 0x40000;
    // The "compare" link next to an edited move's MoveToLink / MoveFromLink (Button::hunk: the move).
    static constexpr int MoveCompareOld = 0x80000;
    static constexpr int MoveCompareNew = 0x100000;
    // A header bar's fold arrow, and a folded file's "Show" button.
    static constexpr int FoldFileButton = 0x200000;
    static constexpr int UnfoldButton = 0x400000;
    static bool alwaysActive(int action) {
        return action == CopyPathButton || action == MoveFromLink || action == MoveToLink || action == ImageModeButton ||
               action == ViewedButton || action == MarkdownModeButton || isExpandButton(action) ||
               action == FunctionButton || action == FoldRenamesButton || action == MoveCompareOld ||
               action == MoveCompareNew || action == FoldFileButton || action == UnfoldButton;
    }
    // Unchanged lines shown between the hunks of a file.
    struct Expansion {
        QStringList diffLines;              // FileDiff::lines of the file's diff they are for
        bool loaded = false;                // versions read
        bool failed = false;                // they can't be read: no buttons
        QStringList oldLines, newLines;     // the file's two versions
        QHash<int, QPair<int, int>> shown;  // gap -> lines shown at its top (below the hunk above) and
                                            // at its bottom (above the hunk below)
    };
    // The unchanged lines before a hunk (or after the last one): where they start and how many.
    struct Gap {
        int oldStart = 1, newStart = 1;
        int size = 0;   // -1: after the last hunk, not known before the versions are read
    };
    // A row with a gap's buttons: a gap row, or the hunk line below the gap.
    struct GapRow {
        int gap = -1;
        int hidden = 0;    // lines not shown, -1 if not known
        bool up = false;   // lines can be shown above the hunk below / below the hunk above
        bool down = false;
    };
    // The gaps of a file's diff, the last one after its last hunk; none if they can't be shown.
    QList<Gap> gapsOf(const FileDiff &f, const Expansion *e) const;
    // The lines shown of a file's gaps if they are for its diff `f`.
    const Expansion *expansionFor(const FileDiff &f) const;
    // The same, its versions read first (nullptr if they can't be).
    Expansion *loadedExpansion(const FileDiff &f);
    // The file at `path` of the diff shown.
    const FileDiff *shownFile(const QString &path) const;
    // While rendering `f`: gap `gap` of `gaps`. Its lines shown at the top, its buttons on a row of
    // their own, its lines shown at the bottom. When nothing is shown at the bottom of a gap before
    // a hunk, the buttons go on the hunk line instead: returned for it. `addLine` adds a line shown
    // (old and new line numbers); addContextLine() if none.
    using GapLineAdder = std::function<void(int oldNo, int newNo)>;
    std::optional<GapRow> renderGap(const FileDiff &f, const QList<Gap> &gaps, int gap, const DiffLineInfo &fileMeta,
                                    const GapLineAdder &addLine = {});
    void addContextLine(const QString &path, const Expansion &e, int oldNo, int newNo);
    // The buttons of a gap row or of a hunk line: a gap's, the hunk's "Whole function".
    QList<Button> gapButtons(const QRectF &r, int block) const;
    // While rendering `f`, at its `hunk`th hunk (f.lines[li] its "@@" line): whether the hunk gets
    // a "Whole function" button (some of its function is hidden, or may be).
    bool offersWholeFunction(const FileDiff &f, const QList<Gap> &gaps, int hunk, int li) const;
    // The function the row `block` is in, as functionAt() finds it walking up its file's rows: the
    // nearest function line on the row's side (the old one for a removed line), else what the
    // "@@" line above names.
    QString functionAt(int block) const;
    // The row just below the sticky header `sticky`.
    int blockBelow(const QRectF &sticky) const;
    // Rows were inserted at `from`: the per-row bookkeeping from there on moves down by `k`.
    void shiftBlocks(int from, int k);
    // Finds the renames of `diff` (m_renames, m_renameFolds) before it is rendered.
    void findRenames(const DiffResult &diff);
    // While rendering a file: the folded renames among a run's removed and added lines (indices in
    // FileDiff::lines), as pairs of positions in the two lists, in order.
    QList<QPair<int, int>> foldsIn(const QList<int> &dels, const QList<int> &adds) const;
    // Adds a folded rename's row (unified): the added line, its words marked; `oldText` for its tooltip.
    void addRenameRow(const QString &oldText, const QString &newText, const DiffLineInfo &meta);
    QString bannerText() const;
    std::optional<Button> bannerButton() const;
    static QColor renameColor();
    static QColor renameBg();
    static QColor renameWordBg();
    // A row of rendered Markdown: one line of the file, rendered.
    struct MdRow {
        Markdown::Line line;
        int offset = 0;   // characters before the rendered line: the +/- mark and a space
        bool old = false; // a line of the old version (its pictures are the old version's)
        QString mdPath;   // the file's path in that version (links are relative to it)
    };
    // A picture shown by rendered Markdown (the row holds an object for it).
    struct Picture {
        QString path;          // in the repository
        QString source;        // as written
        QString alt;
        QByteArray data;       // the file, until decoded
        QSize natural;         // its own size
        QSize size;            // as shown
        QImage image;          // decoded when first painted
        QString error;
        bool decoded = false;
    };
    // Renders a two-way diff of a Markdown file; false if it can't (the texts don't match the diff).
    bool renderMarkdownFile(const FileDiff &f, const DiffLineInfo &fileMeta);
    // Adds a rendered row: `prefix` (the +/- mark), then `line` of the file at `mdPath` (in its
    // old version if `old`). Its pictures, found in `pictures` (repository path -> contents), are
    // inserted as objects.
    void addMarkdownRow(const QString &prefix, const Markdown::Line &line, bool old, const QString &mdPath, quint8 style,
                        const DiffLineInfo &meta, const QList<WordRange> &words,
                        const QHash<QString, QByteArray> &pictures);
    int addPicture(const QString &mdPath, const Markdown::Span &span, const QHash<QString, QByteArray> &pictures);
    void decodePicture(Picture &pic) const;
    // The rendered row and the span under a viewport position (nulls if none).
    const MdRow *markdownRowAt(const QPoint &pos, const Markdown::Span **span = nullptr) const;
    QString markdownTip(const QPoint &pos) const;
    // What rendered Markdown paints under the text of a row (`r`: its rectangle): code
    // backgrounds, quote bars, rules.
    void paintMarkdownRow(QPainter *p, const QRectF &r, const MdRow &row) const;
    // Repaints the rendered rows: the switch was flipped.
    void rerenderMarkdown();
    // An image file's two versions, shown above its diff.
    struct ImageDiff {
        QString path;
        QByteArray oldData, newData;  // the files, until decoded
        QImage oldImage, newImage;    // decoded (scaled down when huge) when first painted
        QSize oldSize, newSize;       // the images' own sizes
        qint64 oldBytes = 0, newBytes = 0;
        QString format;               // "PNG", "SVG", ...
        QString oldError, newError;   // why a version can't be shown
        bool showOld = true, showNew = true;   // the sides wanted (not in the New / Old views)
        int areaHeight = 0;           // of the images' area
        bool decoded = false;
        bool hasOld() const { return showOld && oldError.isEmpty() && oldSize.isValid(); }
        bool hasNew() const { return showNew && newError.isEmpty() && newSize.isValid(); }
    };
    // Where the parts of an image comparison go in `r`, the rectangle of its block.
    struct ImageLayout {
        QRectF panel, toolbar, area, caption;
        QRectF modes[3];              // mode buttons (null: no modes, only one version)
        QRectF oldBox, newBox;        // where each version is drawn
        QRectF slider;                // onion skin: the opacity slider's track
        double scale = 1;             // of both images
    };
    ImageLayout imageLayout(const QRectF &r, const ImageDiff &img) const;
    void paintImageDiff(QPainter *p, const QRectF &r, const ImageDiff &img) const;
    void addImageBlock(const FileDiff &f, const DiffLineInfo &meta);
    static void decodeImages(ImageDiff &img);
    int imageBlockHeight(int index) const;
    // The rectangle of the block showing the `image`th image (null if not visible).
    QRectF imageBlockRect(int image) const;
    // Sets the onion skin's opacity or the swipe's divider from a mouse position.
    void dragImage(const QPointF &pos);
    // Where the parts of a file header bar go.
    struct HeaderLayout {
        QRectF badge;            // status badge (null: none)
        double pathX = 0;        // the path: dimmed directory, then the file name in bold
        double dirWidth = 0;
        QString dir, name;       // as shown (elided); both empty when there is no room
        QRectF copy;             // the copy button after the name (null: no room)
        QList<QRectF> chips;     // FileHeader::chips after it (none if there is no room for them all)
        QRectF function;         // FileHeader::function after them, elided to `functionText` (null: none)
        QString functionText;
        QRectF fold;             // the fold arrow, before the badge (null: none)
    };
    HeaderLayout headerLayout(const QRectF &r, const FileHeader &h) const;
    // The right end of a header bar: buttons, line counts and change bar or "binary", "submodule".
    // Paints them unless `p` is null; returns their left edge.
    double headerRightParts(QPainter *p, const QRectF &r, const FileHeader &h) const;
    std::optional<Button> copyButton(const QRectF &r, const FileHeader &h) const;
    std::optional<Button> foldButtonOf(const QRectF &r, const FileHeader &h) const;
    // Folding: whether a file has a body to fold; whether it is folded now; why it starts folded
    // (empty: it doesn't); the text of its folded row.
    static bool foldable(const FileDiff &f);
    bool foldedNow(const FileDiff &f) const;
    QString foldReason(const FileDiff &f) const;
    QString foldRowText(const FileDiff &f) const;
    const FileDiff *anyFile(const QString &path) const;
    // The actions offered for a file / for its hunks with the current action set.
    int fileActionsFor(const FileDiff &f) const;
    int hunkActionsFor(const FileDiff &f) const;
    // Block number of the `hunk`th "@@" line of the file at `path`, -1 if not shown.
    int hunkBlock(const QString &path, int hunk) const;
    QList<Button> headerButtons(const QRectF &r, const FileHeader &h) const;
    QList<Button> hunkButtons(const QRectF &r, const QString &path, int hunk, int actions) const;
    QList<Button> visibleButtons() const;
    std::optional<Button> buttonAt(const QPointF &pos) const;
    void paintButton(QPainter *p, const Button &b, const QColor &base) const;
    // Moved code: while rendering, the move of line `index` of the file rendered (-1: none;
    // `edited`: a line changed as it moved) and noting that it is shown on block `block`.
    int movedLine(int index, bool *old = nullptr, bool *edited = nullptr) const;
    void noteMoved(int index, int block);
    // The move of a block's removed (`old`) or added line, the same or changed as it moved; -1: none.
    int blockMove(int block, bool old) const;
    // The links at the start of the moved runs on a visible line (`r`: its rectangle).
    QList<Button> moveLinks(int block, const QRectF &r) const;
    QString moveLinkText(int move, bool fromOld) const;
    static QColor movedColor(bool old);
    static QColor movedBg(bool old);
    // Header lines are inserted directly with formats (they contain links).
    void appendLine(const QString &text, const QTextCharFormat &fmt, const DiffLineInfo &meta = {},
                    const QTextBlockFormat &bfmt = QTextBlockFormat());
    // Body lines are buffered and inserted in one go by flushBody(); colours come from the highlighter.
    void addBodyLine(const QString &text, quint8 style, const DiffLineInfo &meta, const QList<WordRange> &words = {},
                     int markLen = 0);
    void flushBody();
    void appendLink(QTextCursor &cur, const QString &label, const Oid &id);
    // Header card lines: a new block indented past the avatar, in the card's font.
    QTextCursor appendCardLine(const QTextCharFormat &fmt, bool indent = true);
    QTextCharFormat cardFormat(double scale = 1.0, bool bold = false, bool dim = false) const;
    void insertObject(QTextCursor &cur, int kind, int index, const QString &href = QString());
    void renderFile(const FileDiff &f);
    void renderSplitFile(const FileDiff &f, const DiffLineInfo &fileMeta);
    // Side-by-side rows of one old and one new line (either may be absent), wrapped to the
    // column width.
    struct SideLine {
        QChar kind;   // '-', '+', ' ' or null
        QString text;
        int line = 0;
        int index = -1;   // in FileDiff::lines
    };
    void addSplitRows(const QString &path, const SideLine &left, const SideLine &right);
    // Width of a character of the diff text as the document lays it out. Measured in the view's
    // font, not the font setting: the view's font has the DPI of the screen the view is on (the
    // setting's can differ, e.g. with fractional display scaling) and follows zooming.
    double charWidth() const;
    int splitColumns() const;   // characters per side for the current width
    // Re-renders the diff below the header (the column width changed).
    void rerenderBody();
    // The x range of the new side, in viewport coordinates.
    double splitRightX() const;
    // Background of changed words (and of the gutter beside changed lines).
    static QColor wordBg(bool old);
    static QColor whitespaceErrorBg();
    // `ranges` plus the white space errors of `text` from `from` on (positions shifted by `shift`).
    static void addWhitespaceErrors(const QString &text, int from, int shift, QList<WordRange> *ranges);
    void renderSubmodule(const SubmoduleChange &s);
    void appendLinkTo(QTextCursor &cur, const QString &label, const QString &href);
    void renderWordRun(const QStringList &dels, const QStringList &adds, const QString &path, int &oldNo, int &newNo);
    void updateExtraSelections();
    // Marks in the scroll bar: changed lines, file starts, search hits.
    void updateMarkers(const QList<int> &searchHits, const QList<int> &markedWords);
    static QColor markedWordBg();
    // Line number gutter left of the text.
    int gutterWidth() const;
    void updateGutter();
    void paintGutter(QPaintEvent *e);
    // Paints a file header bar into `r`.
    void paintFileHeader(QPainter *p, const QRectF &r, const FileHeader &h) const;
    // The sticky header's rectangle and file at the top of the viewport (null rect if none).
    QRectF stickyHeader(FileHeader *out = nullptr) const;
    void onScroll();

    Mode m_mode = ShowDiff;
    bool m_sideBySide = false;
    bool m_showMessage = true;
    int m_splitWidth = 0;                   // characters per side of the rendered split rows (0: none)
    QHash<int, SplitRow> m_splitRows;       // block number -> side-by-side row
    DiffResult m_lastResult;                // for re-rendering when the width changes
    bool m_hasResult = false;
    QTimer *m_resplitTimer = nullptr;
    WordMode m_wordMode = LineDiff;
    ActionSet m_actionSet = NoActions;
    bool m_hunkActionsOn = false;
    int m_curHunk = -1;                     // while rendering: hunk the body lines belong to
    int m_curHunkActions = 0;               // while rendering: buttons of the current file's hunks
    QHash<int, int> m_hunkActions;          // block number of a hunk line -> its buttons
    std::optional<Button> m_pressedButton;
    QRectF m_hoverButton;
    // setActionsBusy(): the buttons that are not shown, and whether the others are disabled.
    bool m_actionsBusy = false;
    QSet<QString> m_busyFiles;
    QString m_busyHunkFile;
    int m_busyHunk = -1;
    bool hiddenWhileBusy(const Button &b) const;
    QList<DiffLineInfo> m_meta;             // per block
    QList<quint8> m_style;                  // per block
    QList<quint8> m_markLen;                // per block: length of the +/- marks at its start
    QHash<int, QList<WordRange>> m_wordRanges;
    bool m_whitespaceErrors = true;
    QSyntaxHighlighter *m_highlighter = nullptr;
    bool m_markMoved = true;
    QList<MovedBlock> m_moves;              // of the diff shown
    QList<MoveRows> m_moveRows;             // per move
    struct MovedAt {
        int move;
        bool old, edited;   // the removed end; changed as it moved
    };
    QHash<quint64, MovedAt> m_movedAt;      // (file index, line index) -> its move
    int m_curFile = -1;                     // while rendering: index of the file in the diff
    QHash<int, int> m_movedOld, m_movedNew; // block number -> move of its removed / added line
    QHash<int, int> m_editedOld, m_editedNew;   // likewise, of a line changed as it moved
    struct Fold {
        QStringList diffLines;   // the file's diff it was set for
        bool folded;
    };
    QHash<QString, Fold> m_folds;           // folds set by the reader, by path
    QHash<int, QString> m_foldRows;         // block number of a folded file's row -> its path
    QHash<int, int> m_sectionRows;          // block number of a section's heading -> the section
    QFrame *m_moveDiff = nullptr;           // showMoveDiff()'s popup and its view
    DiffView *m_moveDiffView = nullptr;
    QHash<int, int> m_mdRows;               // block number -> index into m_mdRowInfo
    QList<MdRow> m_mdRowInfo;
    QList<Picture> m_pictures;              // shown by rendered Markdown
    // The file contents shown (showFileContents()), to show them again when the switch flips.
    struct Contents {
        QString path, text;
        QHash<QString, QByteArray> pictures;
    };
    std::optional<Contents> m_contents;
    QList<ImageDiff> m_images;              // of the diff shown
    QHash<int, int> m_imageBlocks;          // block number -> index into m_images
    int m_imageMode = ImageSideBySide;
    double m_onion = 0.5, m_swipe = 0.5;
    VersionsReader m_versionsReader;
    QHash<QString, Expansion> m_expansions; // by path; kept across renders
    QHash<int, int> m_functionRows;         // block number of a hunk line with a "Whole function" button -> its hunk
    struct Rename {
        QString from, to;
        int lines = 0;   // line pairs folded (where it, with other renames, is all that changed)
    };
    QList<Rename> m_renames;                // of the diff shown, most lines first
    QHash<quint64, int> m_renameFolds;      // (file, added line's index in FileDiff::lines) -> removed line's
    QHash<int, QString> m_renameRows;       // block number of a folded rename -> the removed line's text
    int m_bannerBlock = -1;                 // block number of the renames' banner
    mutable int m_functionCacheBlock = -1;  // functionAt(): the last row asked for and its answer; reset
    mutable QString m_functionCache;        // when the document changes
    QHash<int, GapRow> m_gapRows;           // block number of a gap row or of a hunk line with a gap's buttons
    QHash<QString, int> m_viewed;           // setViewedFiles()
    int m_dragImage = -1;                   // the image whose slider / divider is being dragged
    QStringList m_pending;                  // body lines not yet inserted
    QMap<int, FileHeader> m_fileStarts;     // block number of each file's header
    int m_headerEnd = 0;                    // block number where the comment ends
    int m_cardEnd = 0;                      // block number where the header card ends
    QString m_avatarText;                   // initials in the card's avatar (empty: none)
    QColor m_avatarColor;
    QList<RefPill> m_cardPills;             // ref labels in the card
    QString m_cardId;                       // full id shown in the card's id chip
    QWidget *m_gutter = nullptr;
    struct Marker {
        double from, to;   // fractions of the document
        QColor color;
    };
    QList<Marker> m_markers;
    int m_gutterDigits = 0;                 // 0: no line numbers to show
    bool m_lineNumbers = true;              // see setLineNumbers()
    bool m_singleNumberColumn = false;      // file contents (Tree mode): one number per line
    int m_nearbyBlock = -1;                 // block number where nearby refs are inserted
    QString m_searchText;
    QString m_markedWord;
    int m_markedCount = 0;
    FindSpec m_findSpec;
    QString m_lastTopFile;
    bool m_quietScroll = false;   // scrolling in steps: report the file on top once done
    QTextCursor m_currentSearchHit;
};

} // namespace gitq
