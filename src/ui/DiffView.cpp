#include "ui/DiffView.h"

#include "Settings.h"
#include "model/CommitModel.h"
#include "ui/Glyphs.h"
#include "ui/Syntax.h"

#include <QScopedValueRollback>
#include <QApplication>
#include <QBuffer>
#include <QImageReader>
#include <array>
#include <cmath>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QHelpEvent>
#include <QMouseEvent>
#include <QResizeEvent>
#include <QStyleOptionSlider>
#include <QTimer>
#include <QPainter>
#include <QPainterPath>
#include <QPlainTextDocumentLayout>
#include <QTextObjectInterface>
#include <QToolTip>
#include <QDateTime>
#include <QRegularExpression>
#include <QScrollBar>
#include <QSyntaxHighlighter>
#include <QTextBlock>
#include <QKeyEvent>
#include <QTextDocument>
#include <QUrl>
#include <QFrame>
#include <QScreen>
#include <QVBoxLayout>

namespace gitq {

namespace {

QTextCharFormat plainFormat() {
    QTextCharFormat f;
    f.setForeground(Settings::instance().fgColor);
    return f;
}

const QRegularExpression &hunkRe() {
    static const QRegularExpression re(QStringLiteral("^@@ -(\\d+)(?:,\\d+)? \\+(\\d+)(?:,\\d+)? @@"));
    return re;
}

// The old and new lines a two-way hunk covers: the first one and how many. A side with none
// starts after the line its header names.
bool parseHunk(const QString &line, int *oldFirst, int *oldCount, int *newFirst, int *newCount) {
    static const QRegularExpression re(QStringLiteral("^@@ -(\\d+)(?:,(\\d+))? \\+(\\d+)(?:,(\\d+))? @@"));
    const auto m = re.match(line);
    if (!m.hasMatch()) return false;
    *oldCount = m.capturedLength(2) ? m.captured(2).toInt() : 1;
    *newCount = m.capturedLength(4) ? m.captured(4).toInt() : 1;
    *oldFirst = m.captured(1).toInt() + (*oldCount ? 0 : 1);
    *newFirst = m.captured(3).toInt() + (*newCount ? 0 : 1);
    return true;
}

// Whether git's default rule takes `line` (of a file) for a function line, the kind "@@" lines name:
// one starting with a letter, '_' or '$'.
bool isFunctionLine(const QString &line) {
    return !line.isEmpty() && (line[0].isLetter() || line[0] == QLatin1Char('_') || line[0] == QLatin1Char('$'));
}

// Whether `word` is an identifier: a letter or '_', then letters, digits and '_'.
bool isIdentifier(const QString &word) {
    if (word.isEmpty() || !(word[0].isLetter() || word[0] == QLatin1Char('_'))) return false;
    for (QChar c : word)
        if (!c.isLetterOrNumber() && c != QLatin1Char('_')) return false;
    return true;
}

// What a hunk's "@@" line names after its ranges: the function line above the hunk.
QString hunkContext(const QString &line) {
    int marks = 0;
    while (marks < line.size() && line[marks] == QLatin1Char('@')) ++marks;
    if (marks < 2) return {};
    const int end = int(line.indexOf(QLatin1Char(' ') + QString(marks, QLatin1Char('@')), marks));
    return end < 0 ? QString() : line.mid(end + 1 + marks).simplified();
}

// The lines of the old version `old` that git diff -W shows for hunk `hunk` of a diff's `lines`:
// from `*start` up to before `*end` (1-based). They run from the function line the hunk's first
// change is under (and the comment lines right above it; the file's start if none) to the line
// before the next function line after its last change, blank lines left out (the end if none).
// Also gives the old lines the hunk covers. False if there is no such hunk.
bool functionBounds(const QStringList &lines, int hunk, const QStringList &old, int *start, int *end, int *oldFirst,
                    int *oldCount) {
    int li = -1;
    for (int i = 0, k = -1; i < lines.size(); ++i)
        if (lines[i].startsWith(QLatin1String("@@")) && ++k == hunk) {
            li = i;
            break;
        }
    int newFirst = 0, newCount = 0;
    if (li < 0 || !parseHunk(lines[li], oldFirst, oldCount, &newFirst, &newCount)) return false;
    int o = *oldFirst, firstChange = -1, afterLast = -1;
    bool addsFunction = false;   // an added function line
    for (int i = li + 1; i < lines.size() && !lines[i].startsWith(QLatin1String("@@")); ++i) {
        const QString &line = lines[i];
        if (line.startsWith(QLatin1Char('\\'))) continue;
        const QChar kind = line.isEmpty() ? QLatin1Char(' ') : line[0];
        if (kind == QLatin1Char('-') || kind == QLatin1Char('+')) {
            if (firstChange < 0) firstChange = o;
            if (kind == QLatin1Char('+') && isFunctionLine(line.mid(1))) addsFunction = true;
        }
        if (kind != QLatin1Char('+')) ++o;
        if (kind == QLatin1Char('-') || kind == QLatin1Char('+')) afterLast = o;
    }
    if (firstChange < 0) return false;
    auto blank = [&](int l) { return old.value(l - 1).trimmed().isEmpty(); };
    auto function = [&](int l) { return isFunctionLine(old.value(l - 1)); };
    const int n = int(old.size());
    // Lines added after the end: no more above if they add a function, as git does.
    int fs = firstChange > n && addsFunction ? firstChange : qMin(firstChange, n);
    if (fs <= n) {
        while (fs >= 1 && !function(fs)) --fs;
        if (fs < 1) fs = 1;
        else
            while (fs > 1 && !blank(fs - 1) && !function(fs - 1)) --fs;
    }
    *start = fs;
    int fe = afterLast;
    while (fe <= n && !function(fe)) ++fe;
    if (fe <= n)
        while (fe > 1 && blank(fe - 1)) --fe;
    *end = qMax(fe, afterLast);
    return true;
}

// `map` (block number -> ...) with the rows from `from` on moved down by `k`.
template <typename Map> void shiftRows(Map &map, int from, int k) {
    Map out;
    for (auto it = map.cbegin(); it != map.cend(); ++it) out.insert(it.key() >= from ? it.key() + k : it.key(), it.value());
    map = out;
}

// `s` with its tabs turned into spaces up to the next tab stop.
QString expandTabs(const QString &s) {
    if (!s.contains(QLatin1Char('\t'))) return s;
    const int tab = qMax(1, Settings::instance().tabStop);
    QString out;
    for (QChar c : s) {
        if (c == QLatin1Char('\t')) out += QString(tab - out.size() % tab, QLatin1Char(' '));
        else out += c;
    }
    return out;
}

// The font of a file header bar's chips: the UI font, a little smaller.
QFont chipFont() {
    QFont f = Settings::instance().uiFont;
    if (f.pointSizeF() > 0) f.setPointSizeF(f.pointSizeF() * 0.88);
    else f.setPixelSize(qMax(6, int(f.pixelSize() * 0.88)));
    return f;
}

// An extended header line of a two-way diff that the file's header bar shows instead: as its
// title (renames, copies), its status badge (new / deleted file) or a chip (see chipsOf()).
bool shownOnHeaderBar(const QString &line) {
    static const QStringList prefixes = {
        QStringLiteral("old mode "),      QStringLiteral("new mode "),         QStringLiteral("new file mode "),
        QStringLiteral("deleted file mode "), QStringLiteral("similarity index "), QStringLiteral("rename from "),
        QStringLiteral("rename to "),     QStringLiteral("copy from "),        QStringLiteral("copy to "),
    };
    for (const QString &prefix : prefixes)
        if (line.startsWith(prefix)) return true;
    return false;
}

// What stands for a carriage return in the text shown: QTextCursor::insertText() would take it
// for a line break.
constexpr QChar kCarriageReturn(0x240d);   // ␍

// `s` with its carriage returns shown (as kCarriageReturn; the length stays the same).
QString visibleControls(const QString &s) {
    if (!s.contains(QLatin1Char('\r'))) return s;
    QString out = s;
    out.replace(QLatin1Char('\r'), kCarriageReturn);
    return out;
}

} // namespace

namespace {

enum ObjectKind { SpacerObject = 1, PillObject, IdChipObject, ImageObject, PictureObject };
constexpr int kObjectType = QTextFormat::UserObject + 1;
constexpr int kKindProp = QTextFormat::UserProperty + 1;
constexpr int kIndexProp = QTextFormat::UserProperty + 2;

// Initials of a name: first letters of the first and last words.
QString initials(const QString &name) {
    const QStringList words = name.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (words.isEmpty()) return QStringLiteral("?");
    QString s = words.first().left(1);
    if (words.size() > 1) s += words.last().left(1);
    return s.toUpper();
}

// A stable, pleasant colour per person.
QColor avatarColor(const QString &key) {
    const uint h = qHash(key.toLower());
    return QColor::fromHsl(int(h % 360), 120 + int((h >> 9) % 60), Settings::darkTheme() ? 95 : 110);
}

// Plain-text document layout whose inline objects are centred on the text line instead of standing
// on the baseline.
class CenteredObjectLayout : public QPlainTextDocumentLayout {
public:
    using QPlainTextDocumentLayout::QPlainTextDocumentLayout;

protected:
    void resizeInlineObject(QTextInlineObject item, int posInDocument, const QTextFormat &format) override {
        QPlainTextDocumentLayout::resizeInlineObject(item, posInDocument, format);
        const QFontMetricsF fm(format.toCharFormat().font());
        const qreal h = item.height();
        const qreal ascent = (h + fm.ascent() - fm.descent()) / 2;
        item.setAscent(ascent);
        item.setDescent(h - ascent);
    }
};

} // namespace

// Draws the card's inline objects: the indent past the avatar, ref labels and the id chip.
class HeaderObjects : public QObject, public QTextObjectInterface {
    Q_OBJECT
    Q_INTERFACES(QTextObjectInterface)
public:
    explicit HeaderObjects(DiffView *view) : QObject(view), m_view(view) {}

    // Fonts are measured on the viewport they are painted on (their own DPI can differ from it).
    static int indent(const QFont &font, const QPaintDevice *device) {
        return int(QFontMetrics(font, device).height() * 2.6) + 18;
    }

    QSizeF intrinsicSize(QTextDocument *, int, const QTextFormat &format) override {
        const QFont font = format.toCharFormat().font();
        const QFontMetrics fm(font);
        const int h = fm.height() + 4;
        switch (format.intProperty(kKindProp)) {
        case SpacerObject: return QSizeF(indent(Settings::instance().uiFont, m_view->viewport()), 1);
        case PillObject: {
            const int i = format.intProperty(kIndexProp);
            if (i < 0 || i >= m_view->m_cardPills.size()) return {};
            return QSizeF(RefPillPainter(font, h).width(m_view->m_cardPills[i]) + 4, h);
        }
        case IdChipObject: return QSizeF(chipWidth(font), h);
        case ImageObject: return QSizeF(1, m_view->imageBlockHeight(format.intProperty(kIndexProp)));   // painted by the view
        case PictureObject: {
            const int i = format.intProperty(kIndexProp);
            return i >= 0 && i < m_view->m_pictures.size() ? QSizeF(m_view->m_pictures[i].size) : QSizeF();
        }
        }
        return {};
    }

    void drawObject(QPainter *p, const QRectF &rect, QTextDocument *, int, const QTextFormat &format) override {
        const QFont font = format.toCharFormat().font();
        const int h = int(rect.height());
        switch (format.intProperty(kKindProp)) {
        case PillObject: {
            const int i = format.intProperty(kIndexProp);
            if (i >= 0 && i < m_view->m_cardPills.size())
                RefPillPainter(font, h).paint(p, m_view->m_cardPills[i], int(rect.left()), int(rect.top()));
            break;
        }
        case IdChipObject: {
            const Settings &st = Settings::instance();
            const QColor fg = st.fgColor, bg = Settings::mix(st.bgColor, st.fgColor, 0.08);
            p->save();
            p->setRenderHint(QPainter::Antialiasing, true);
            const QRectF box = rect.adjusted(0.5, 0.5, -0.5, -0.5);
            p->setPen(QPen(Settings::mix(bg, fg, 0.25), 1));
            p->setBrush(bg);
            p->drawRoundedRect(box, h * 0.3, h * 0.3);
            const QFont mono = chipFont(font);
            const int pad = h / 3;
            p->setFont(mono);
            p->setPen(fg);
            const QString id = m_view->m_cardId.left(10);
            const int tw = QFontMetrics(mono, m_view->viewport()).horizontalAdvance(id);
            p->drawText(QRectF(rect.left() + pad, rect.top(), tw + 1, h), Qt::AlignVCenter | Qt::AlignLeft, id);
            const double icon = h * 0.6;
            drawGlyph(p, Glyph::Copy, QRectF(rect.left() + pad + tw + pad * 0.7, rect.top() + (h - icon) / 2, icon, icon),
                      Settings::mix(fg, bg, 0.35));
            p->restore();
            break;
        }
        case PictureObject: {
            const int i = format.intProperty(kIndexProp);
            if (i < 0 || i >= m_view->m_pictures.size()) break;
            DiffView::Picture &pic = m_view->m_pictures[i];
            m_view->decodePicture(pic);
            p->save();
            if (!pic.image.isNull()) {
                p->setRenderHint(QPainter::SmoothPixmapTransform, true);
                p->drawImage(rect, pic.image);
            } else {
                // Not readable: an empty frame with a cross.
                const Settings &st = Settings::instance();
                p->setRenderHint(QPainter::Antialiasing, true);
                p->setPen(QPen(Settings::mix(st.bgColor, st.fgColor, 0.35), 1));
                p->setBrush(Settings::mix(st.bgColor, st.fgColor, 0.05));
                const QRectF box = rect.adjusted(0.5, 0.5, -0.5, -0.5);
                p->drawRoundedRect(box, 3, 3);
                p->drawLine(box.topLeft() + QPointF(4, 4), box.bottomRight() - QPointF(4, 4));
                p->drawLine(box.topRight() + QPointF(-4, 4), box.bottomLeft() + QPointF(4, -4));
            }
            p->restore();
            break;
        }
        default: break;
        }
    }

private:
    QFont chipFont(const QFont &font) const {
        QFont mono = Settings::instance().textFont;
        mono.setPointSizeF(font.pointSizeF() > 0 ? font.pointSizeF() * 0.95 : mono.pointSizeF());
        return mono;
    }
    int chipWidth(const QFont &font) const {
        const int h = QFontMetrics(font).height() + 4;
        const int pad = h / 3;
        const int tw = QFontMetrics(chipFont(font), m_view->viewport()).horizontalAdvance(m_view->m_cardId.left(10));
        return pad + tw + int(pad * 0.7) + int(h * 0.6) + pad;
    }

    DiffView *m_view;
};

// The line numbers left of the diff; painted by the view, which knows the blocks.
class LineGutter : public QWidget {
public:
    explicit LineGutter(DiffView *view) : QWidget(view), m_view(view) {}

protected:
    void paintEvent(QPaintEvent *e) override { m_view->paintGutter(e); }
    void contextMenuEvent(QContextMenuEvent *e) override {
        emit m_view->diffContextMenu(m_view->lineInfoAt(QPoint(0, e->pos().y())), e->globalPos());
    }
    void mousePressEvent(QMouseEvent *e) override {
        // Select the line, like clicking at the start of it would.
        if (e->button() != Qt::LeftButton) return;
        QTextCursor c = m_view->cursorForPosition(QPoint(0, e->pos().y()));
        c.movePosition(QTextCursor::StartOfBlock);
        c.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
        m_view->setTextCursor(c);
    }

private:
    DiffView *m_view;
};

// The vertical scroll bar, with marks showing where the changes, files and search hits are.
class MarkerScrollBar : public QScrollBar {
public:
    explicit MarkerScrollBar(DiffView *view) : QScrollBar(Qt::Vertical, view), m_view(view) {}

protected:
    void paintEvent(QPaintEvent *e) override {
        QScrollBar::paintEvent(e);
        if (m_view->m_markers.isEmpty()) return;
        QStyleOptionSlider opt;
        initStyleOption(&opt);
        QRect groove = style()->subControlRect(QStyle::CC_ScrollBar, &opt, QStyle::SC_ScrollBarGroove, this);
        if (groove.height() <= 0) groove = rect();
        QPainter p(this);
        // A strip along the right edge, so the slider stays visible beside it.
        const double h = groove.height();
        const double strip = qMax(3.0, groove.width() * 0.4);
        const double x = groove.right() + 1 - strip - 1;
        for (const DiffView::Marker &m : std::as_const(m_view->m_markers)) {
            const double y1 = groove.top() + m.from * h, y2 = qMax(y1 + 2, groove.top() + m.to * h);
            p.fillRect(QRectF(x, y1, strip, y2 - y1), m.color);
        }
    }

private:
    DiffView *m_view;
};

// Colours body lines from the per-block styles recorded while rendering.
class DiffHighlighter : public QSyntaxHighlighter {
public:
    explicit DiffHighlighter(DiffView *view) : QSyntaxHighlighter(view->document()), m_view(view) {}

protected:
    void highlightBlock(const QString &text) override {
        const int n = currentBlock().blockNumber();
        if (n < 0 || n >= m_view->m_style.size()) return;
        const quint8 style = m_view->m_style[n];
        if (style == DiffView::HeaderStyle) return;
        const Settings &st = Settings::instance();
        auto fg = [](const QColor &c) {
            QTextCharFormat f;
            f.setForeground(c);
            return f;
        };
        if (style == DiffView::SplitStyle) {
            highlightSplit(n, text);
            return;
        }
        if (auto md = m_view->m_mdRows.constFind(n); md != m_view->m_mdRows.cend()) {
            highlightMarkdown(n, text, style, m_view->m_mdRowInfo[*md]);
            return;
        }
        const int marks = n < m_view->m_markLen.size() ? m_view->m_markLen[n] : 0;
        highlightSyntax(n, text, style, marks);
        switch (style) {
        case DiffView::OldStyle:
        case DiffView::NewStyle: {
            // The text keeps its colour on the tinted line; the +/- marks take the line's colour.
            const bool old = style == DiffView::OldStyle;
            const bool moved = (old ? m_view->m_movedOld : m_view->m_movedNew).contains(n);
            QTextCharFormat mark = fg(moved ? DiffView::movedColor(old) : old ? st.diffOldColor : st.diffNewColor);
            mark.setFontWeight(QFont::Bold);
            setFormat(0, qMin(marks, int(text.size())), mark);
            break;
        }
        case DiffView::RenameStyle: {
            QTextCharFormat mark = fg(DiffView::renameColor());
            mark.setFontWeight(QFont::Bold);
            setFormat(0, qMin(marks, int(text.size())), mark);
            break;
        }
        case DiffView::BannerStyle: setFormat(0, int(text.size()), fg(st.fgColor)); break;
        case DiffView::HunkStyle: setFormat(0, int(text.size()), fg(st.diffHunkColor)); break;
        case DiffView::MetaStyle: setFormat(0, int(text.size()), fg(Settings::mix(st.fgColor, st.bgColor, 0.5))); break;
        case DiffView::FoldStyle: setFormat(0, int(text.size()), fg(Settings::mix(st.fgColor, st.bgColor, 0.35))); break;
        case DiffView::SectionStyle: {
            // A heading: the section's title in bold, what it holds after it dimmed.
            QTextCharFormat f = fg(st.fgColor);
            QFont font = st.uiFont;
            font.setBold(true);
            if (font.pointSizeF() > 0) font.setPointSizeF(font.pointSizeF() * 1.15);
            f.setFont(font);
            const int dot = int(text.indexOf(QStringLiteral(" · ")));
            setFormat(0, int(text.size()), f);
            if (dot >= 0) {
                font.setBold(false);
                f.setFont(font);
                f.setForeground(Settings::mix(st.fgColor, st.bgColor, 0.4));
                setFormat(dot, int(text.size()) - dot, f);
            }
            break;
        }
        case DiffView::ErrorStyle: setFormat(0, int(text.size()), fg(Qt::red)); break;
        case DiffView::FileSepStyle: {
            // Taller line for the header bar painted over it.
            QTextCharFormat f;
            QFont font = st.uiFont;
            font.setBold(true);
            if (font.pointSizeF() > 0) font.setPointSizeF(font.pointSizeF() * 1.35);
            f.setFont(font);
            f.setForeground(Qt::transparent);
            setFormat(0, int(text.size()), f);
            return;
        }
        default: break;
        }
        highlightWords(n, text);
        markWhitespaceErrors(n, text);
    }

private:
    void highlightWords(int n, const QString &text) {
        auto it = m_view->m_wordRanges.constFind(n);
        if (it == m_view->m_wordRanges.cend()) return;
        const Settings &st = Settings::instance();
        const bool colorWords = m_view->m_wordMode == DiffView::ColorWords;
        if (m_view->m_wordMode == DiffView::LineDiff) {
            // Changed words of a changed line: a stronger tint of the line's background, keeping
            // the syntax colours.
            for (const auto &r : *it) {
                if (r.kind == DiffView::ErrorStyle) continue;
                const QColor bg = r.kind == DiffView::RenameStyle ? DiffView::renameWordBg()
                                                                  : DiffView::wordBg(r.kind == DiffView::OldStyle);
                for (int i = r.start; i < r.start + r.len && i < text.size(); ++i) {
                    QTextCharFormat f = format(i);
                    f.setBackground(bg);
                    setFormat(i, 1, f);
                }
            }
            return;
        }
        for (const auto &r : *it) {
            if (r.kind == DiffView::ErrorStyle) continue;
            QTextCharFormat f;
            f.setForeground(r.kind == DiffView::OldStyle ? st.diffOldColor : st.diffNewColor);
            if (colorWords) f.setBackground(r.kind == DiffView::OldStyle ? st.diffOldBg : st.diffNewBg);
            setFormat(r.start, r.len, f);
        }
    }

    // White space errors of an added line (DiffView::addWhitespaceErrors()), over everything else.
    void markWhitespaceErrors(int n, const QString &text) {
        if (!m_view->m_whitespaceErrors) return;
        const QColor bg = DiffView::whitespaceErrorBg();
        for (const auto &r : m_view->m_wordRanges.value(n)) {
            if (r.kind != DiffView::ErrorStyle) continue;
            for (int i = r.start; i < r.start + r.len && i < text.size(); ++i) {
                QTextCharFormat f = format(i);
                f.setBackground(bg);
                setFormat(i, 1, f);
            }
        }
    }

    // Syntax colours of a code line. The block state follows constructs spanning lines (block
    // comments, triple-quoted strings) separately for the old and new sides: removed lines continue
    // the old side's state, added lines the new side's, context lines both.
    void highlightSyntax(int n, const QString &text, quint8 style, int marks) {
        setCurrentBlockState(0);
        if (n >= m_view->m_meta.size() || m_view->m_wordMode != DiffView::LineDiff ||
            !Settings::instance().syntaxHighlighting)
            return;
        const DiffLineInfo &meta = m_view->m_meta[n];
        if (meta.kind.isNull() || (style != DiffView::OldStyle && style != DiffView::NewStyle &&
                                   style != DiffView::PlainStyle && style != DiffView::RenameStyle))
            return;
        auto it = m_languages.constFind(meta.path);
        if (it == m_languages.cend()) it = m_languages.insert(meta.path, Syntax::languageFor(meta.path));
        if (!*it) return;
        int prev = previousBlockState();
        if (prev < 0) prev = 0;
        int oldState = prev & 0xf, newState = (prev >> 4) & 0xf;
        QList<Syntax::Span> spans;
        if (meta.kind == QLatin1Char('-')) {
            oldState = Syntax::highlightLine(**it, text, marks, oldState, &spans);
        } else if (meta.kind == QLatin1Char('+')) {
            newState = Syntax::highlightLine(**it, text, marks, newState, &spans);
        } else {
            oldState = newState = Syntax::highlightLine(**it, text, marks, newState, &spans);
        }
        setCurrentBlockState(oldState | (newState << 4));
        QTextCharFormat colors[Syntax::TokenCount];
        for (int t = 0; t < Syntax::TokenCount; ++t) colors[t].setForeground(Syntax::color(Syntax::Token(t)));
        colors[Syntax::Comment].setFontItalic(true);
        for (const Syntax::Span &s : std::as_const(spans)) setFormat(s.start, s.len, colors[s.token]);
    }

    const Syntax::Language *language(const QString &path) {
        auto it = m_languages.constFind(path);
        if (it == m_languages.cend()) it = m_languages.insert(path, Syntax::languageFor(path));
        return *it;
    }

    // A row of rendered Markdown: the mark and the prefix (indentation, bullets, quote bars) in the
    // monospace font, the text in the UI font (headings bigger and bold), the spans' formats,
    // code in the fence's language, then the changed words' tint.
    void highlightMarkdown(int n, const QString &text, quint8 style, const DiffView::MdRow &row) {
        using namespace Markdown;
        const Settings &st = Settings::instance();
        const Line &l = row.line;
        const int len = int(text.size());
        QList<QTextCharFormat> f(len);
        auto apply = [&](int start, int count, const auto &change) {
            for (int i = qMax(0, start); i < qMin(len, start + count); ++i) change(f[i]);
        };
        const int content = qMin(len, row.offset + l.prefix);
        // The text's font.
        const double scale = l.block == Block::Heading ? std::array{1.6, 1.4, 1.2, 1.05, 1.0, 0.95}[qBound(1, l.heading, 6) - 1] : 1.0;
        QFont ui = st.uiFont;
        if (scale != 1.0) {
            if (ui.pointSizeF() > 0) ui.setPointSizeF(ui.pointSizeF() * scale);
            else ui.setPixelSize(qMax(6, int(ui.pixelSize() * scale)));
        }
        if (l.block == Block::Heading) ui.setBold(true);
        const bool mono = isMonospace(l.block);
        if (!mono) apply(content, len, [&](QTextCharFormat &c) { c.setFont(ui, QTextCharFormat::FontPropertiesAll); });
        // Inline code: the monospace font, a little smaller than the text around it.
        QFont code = m_view->font();
        if (!mono) {
            const double size = (ui.pointSizeF() > 0 ? ui.pointSizeF() : ui.pixelSize() * 0.75) * 0.92;
            if (size > 0) code.setPointSizeF(size);
            code.setBold(ui.bold());
        }
        const QColor fg = st.fgColor, bg = st.bgColor;
        QColor tint = fg;
        tint.setAlphaF(Settings::darkTheme() ? 0.13 : 0.08);
        const QColor dim = Settings::mix(fg, bg, 0.45);
        for (const Span &s : l.spans) {
            const int at = row.offset + s.start;
            switch (s.kind) {
            case Bold: apply(at, s.len, [](QTextCharFormat &c) { c.setFontWeight(QFont::Bold); }); break;
            case Italic: apply(at, s.len, [](QTextCharFormat &c) { c.setFontItalic(true); }); break;
            case Strike: apply(at, s.len, [](QTextCharFormat &c) { c.setFontStrikeOut(true); }); break;
            case Code:
                apply(at, s.len, [&](QTextCharFormat &c) {
                    if (!mono) c.setFont(code, QTextCharFormat::FontPropertiesAll);
                    c.setBackground(tint);
                });
                break;
            case Link:
                apply(at, s.len, [&](QTextCharFormat &c) {
                    c.setForeground(st.linkColor);
                    c.setFontUnderline(true);
                });
                break;
            case Picture:
                if (s.missing)
                    apply(at, s.len, [&](QTextCharFormat &c) {
                        c.setForeground(dim);
                        c.setFontItalic(true);
                        c.setBackground(tint);
                    });
                break;
            case Marker:
            case Label:
                apply(at, s.len, [&](QTextCharFormat &c) {
                    c.setForeground(st.diffHunkColor);
                    c.setFontWeight(QFont::Bold);
                });
                break;
            case Dim: apply(at, s.len, [&](QTextCharFormat &c) { c.setForeground(dim); }); break;
            case Border: apply(at, s.len, [&](QTextCharFormat &c) { c.setForeground(Settings::mix(fg, bg, 0.6)); }); break;
            }
        }
        // Code in the fence's language; the block state follows it as for source lines.
        int prev = previousBlockState();
        if (prev < 0) prev = 0;
        int oldState = prev & 0xf, newState = (prev >> 4) & 0xf;
        const Syntax::Language *lang = l.block == Block::Code && st.syntaxHighlighting ? fenceLanguage(l.language) : nullptr;
        if (lang && n < m_view->m_meta.size()) {
            const QChar kind = m_view->m_meta[n].kind;
            QList<Syntax::Span> spans;
            if (kind == QLatin1Char('-')) oldState = Syntax::highlightLine(*lang, text, content, oldState, &spans);
            else if (kind == QLatin1Char('+')) newState = Syntax::highlightLine(*lang, text, content, newState, &spans);
            else oldState = newState = Syntax::highlightLine(*lang, text, content, newState, &spans);
            for (const Syntax::Span &sp : std::as_const(spans))
                apply(sp.start, sp.len, [&](QTextCharFormat &c) {
                    c.setForeground(Syntax::color(sp.token));
                    if (sp.token == Syntax::Comment) c.setFontItalic(true);
                });
        } else {
            oldState = newState = 0;
        }
        setCurrentBlockState(oldState | (newState << 4));
        // The +/- mark in the line's colour.
        const int marks = n < m_view->m_markLen.size() ? m_view->m_markLen[n] : 0;
        if (style == DiffView::OldStyle || style == DiffView::NewStyle) {
            const bool old = style == DiffView::OldStyle;
            const bool moved = (old ? m_view->m_movedOld : m_view->m_movedNew).contains(n);
            const QColor c = moved ? DiffView::movedColor(old) : old ? st.diffOldColor : st.diffNewColor;
            apply(0, marks, [&](QTextCharFormat &m) {
                m.setForeground(c);
                m.setFontWeight(QFont::Bold);
            });
        }
        for (const auto &r : m_view->m_wordRanges.value(n)) {
            if (r.kind == DiffView::ErrorStyle) continue;
            const QColor wbg = DiffView::wordBg(r.kind == DiffView::OldStyle);
            apply(r.start, r.len, [&](QTextCharFormat &c) { c.setBackground(wbg); });
        }
        // Runs of the same format; pictures keep theirs.
        for (int i = 0; i < len;) {
            if (text[i] == QChar::ObjectReplacementCharacter) {
                ++i;
                continue;
            }
            int j = i + 1;
            while (j < len && text[j] != QChar::ObjectReplacementCharacter && f[j] == f[i]) ++j;
            if (f[i].propertyCount() > 0) setFormat(i, j - i, f[i]);
            i = j;
        }
    }

    // The language of a code fence ("cpp", "python", "sh", ...); null if unknown.
    const Syntax::Language *fenceLanguage(const QString &info) {
        if (info.isEmpty()) return nullptr;
        auto it = m_fenceLanguages.constFind(info);
        if (it != m_fenceLanguages.cend()) return *it;
        static const QHash<QString, QString> files = {
            {"c++", "x.cpp"}, {"javascript", "x.js"}, {"typescript", "x.ts"}, {"python", "x.py"}, {"python3", "x.py"},
            {"shell", "x.sh"}, {"console", "x.sh"}, {"shellsession", "x.sh"}, {"sh-session", "x.sh"}, {"rust", "x.rs"},
            {"golang", "x.go"}, {"ruby", "x.rb"}, {"perl", "x.pl"}, {"kotlin", "x.kt"}, {"csharp", "x.cs"}, {"c#", "x.cs"},
            {"objective-c", "x.m"}, {"objc", "x.m"}, {"yaml", "x.yaml"}, {"dockerfile", "Dockerfile"},
            {"docker", "Dockerfile"}, {"make", "Makefile"}, {"makefile", "Makefile"}, {"cmake", "CMakeLists.txt"},
            {"haskell", "x.hs"}, {"protobuf", "x.proto"}, {"jsonc", "x.jsonc"}, {"zsh", "x.zsh"}, {"bash", "x.bash"},
        };
        const QString key = info.toLower();
        const Syntax::Language *lang = Syntax::languageFor(files.value(key, QStringLiteral("x.") + key));
        m_fenceLanguages.insert(info, lang);
        return lang;
    }

    // A side-by-side row: each side highlighted on its own (following that side's state), then
    // the changed words' tint.
    void highlightSplit(int n, const QString &text) {
        const DiffView::SplitRow row = m_view->m_splitRows.value(n);
        const int w = m_view->m_splitWidth, right = w + DiffView::kSplitMiddle;
        int prev = previousBlockState();
        if (prev < 0) prev = 0;
        int oldState = prev & 0xf, newState = (prev >> 4) & 0xf;
        const Syntax::Language *lang = Settings::instance().syntaxHighlighting ? language(m_view->m_meta[n].path) : nullptr;
        if (lang) {
            QTextCharFormat colors[Syntax::TokenCount];
            for (int t = 0; t < Syntax::TokenCount; ++t) colors[t].setForeground(Syntax::color(Syntax::Token(t)));
            colors[Syntax::Comment].setFontItalic(true);
            auto side = [&](const QString &part, int shift, int state) {
                QList<Syntax::Span> spans;
                const int s = Syntax::highlightLine(*lang, part, 0, state, &spans);
                for (const Syntax::Span &sp : std::as_const(spans)) setFormat(sp.start + shift, sp.len, colors[sp.token]);
                return s;
            };
            if (!row.left.isNull()) oldState = side(text.left(w), 0, oldState);
            if (!row.right.isNull()) newState = side(text.mid(right), right, newState);
        }
        setCurrentBlockState(oldState | (newState << 4));
        for (const auto &r : m_view->m_wordRanges.value(n)) {
            if (r.kind == DiffView::ErrorStyle) continue;
            const QColor bg = r.kind == DiffView::RenameStyle ? DiffView::renameWordBg()
                                                              : DiffView::wordBg(r.kind == DiffView::OldStyle);
            for (int i = r.start; i < r.start + r.len && i < text.size(); ++i) {
                QTextCharFormat f = format(i);
                f.setBackground(bg);
                setFormat(i, 1, f);
            }
        }
        markWhitespaceErrors(n, text);
    }

    DiffView *m_view;
    QHash<QString, const Syntax::Language *> m_languages;
    QHash<QString, const Syntax::Language *> m_fenceLanguages;
};

DiffView::DiffView(QWidget *parent) : QPlainTextEdit(parent) {
    document()->setDocumentLayout(new CenteredObjectLayout(document()));
    document()->documentLayout()->registerHandler(kObjectType, new HeaderObjects(this));
    m_highlighter = new DiffHighlighter(this);
    connect(document(), &QTextDocument::contentsChange, this, [this] { m_functionCacheBlock = -1; });
    m_whitespaceErrors = Settings::instance().whitespaceErrors;
    setVerticalScrollBar(new MarkerScrollBar(this));
    m_gutter = new LineGutter(this);
    m_resplitTimer = new QTimer(this);
    m_resplitTimer->setSingleShot(true);
    m_resplitTimer->setInterval(150);
    connect(m_resplitTimer, &QTimer::timeout, this, [this] {
        if (m_splitWidth > 0 && splitColumns() != m_splitWidth) rerenderBody();
    });
    connect(this, &QPlainTextEdit::updateRequest, m_gutter, [this] { m_gutter->update(); });
    setReadOnly(true);
    setUndoRedoEnabled(false);
    setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    setMouseTracking(true);
    connect(verticalScrollBar(), &QScrollBar::valueChanged, this, &DiffView::onScroll);
    m_imageMode = qBound(0, Settings::instance().imageDiffMode, 2);
    applyFonts();
}

void DiffView::applyFonts() {
    const Settings &st = Settings::instance();
    setFont(st.textFont);
    setTabStopDistance(charWidth() * qMax(1, st.tabStop));   // also when only the tab stop changed
    // Side-by-side rows are wrapped by the view itself, to the column width.
    setLineWrapMode(st.wrapDiff && !m_sideBySide ? WidgetWidth : NoWrap);
    QPalette pal = palette();
    pal.setColor(QPalette::Base, st.bgColor);
    pal.setColor(QPalette::Text, st.fgColor);
    setPalette(pal);
}

void DiffView::clearAll() {
    QScopedValueRollback quiet(m_quietScroll, true);   // emptied: no file on top to report
    clear();
    m_meta.clear();
    m_style.clear();
    m_markLen.clear();
    m_wordRanges.clear();
    m_pending.clear();
    m_fileStarts.clear();
    m_hunkActions.clear();
    m_gapRows.clear();
    m_foldRows.clear();
    m_sectionRows.clear();
    m_functionRows.clear();
    m_renameRows.clear();
    m_bannerBlock = -1;
    m_pressedButton.reset();
    m_hoverButton = {};
    m_busyHunkFile.clear();   // its hunks are numbered anew
    m_busyHunk = -1;
    m_headerEnd = 0;
    m_cardEnd = 0;
    m_avatarText.clear();
    m_cardPills.clear();
    m_cardId.clear();
    m_singleNumberColumn = false;
    m_splitRows.clear();
    m_splitWidth = 0;
    m_hasResult = false;
    m_moves.clear();
    m_moveRows.clear();
    m_movedAt.clear();
    m_movedOld.clear();
    m_movedNew.clear();
    m_editedOld.clear();
    m_editedNew.clear();
    m_images.clear();
    m_imageBlocks.clear();
    m_dragImage = -1;
    m_mdRows.clear();
    m_mdRowInfo.clear();
    m_pictures.clear();
    m_contents.reset();
    m_markers.clear();
    m_nearbyBlock = -1;
    m_lastTopFile.clear();
    m_currentSearchHit = QTextCursor();
    setExtraSelections({});
    updateGutter();
}

void DiffView::appendLine(const QString &text, const QTextCharFormat &fmt, const DiffLineInfo &meta,
                          const QTextBlockFormat &bfmt) {
    QTextCursor cur(document());
    cur.movePosition(QTextCursor::End);
    if (m_meta.isEmpty()) cur.setBlockFormat(bfmt);
    else cur.insertBlock(bfmt);
    cur.insertText(text, fmt);
    m_meta.append(meta);
    m_style.append(HeaderStyle);
    m_markLen.append(0);
}

void DiffView::appendLink(QTextCursor &cur, const QString &label, const Oid &id) {
    appendLinkTo(cur, label, QStringLiteral("commit:") + id.hex());
}

void DiffView::appendLinkTo(QTextCursor &cur, const QString &label, const QString &href) {
    QTextCharFormat f;
    f.setForeground(Settings::instance().linkColor);
    f.setFontUnderline(true);
    f.setAnchor(true);
    f.setAnchorHref(href);
    cur.insertText(label, f);
}

QTextCharFormat DiffView::cardFormat(double scale, bool bold, bool dim) const {
    const Settings &st = Settings::instance();
    QTextCharFormat f;
    QFont font = st.uiFont;
    if (scale != 1.0) {
        if (font.pointSizeF() > 0) font.setPointSizeF(font.pointSizeF() * scale);
        else font.setPixelSize(int(font.pixelSize() * scale));
    }
    font.setBold(bold);
    f.setFont(font);
    f.setForeground(dim ? Settings::mix(st.fgColor, st.bgColor, 0.4) : st.fgColor);
    return f;
}

void DiffView::insertObject(QTextCursor &cur, int kind, int index, const QString &href) {
    QTextCharFormat f = cardFormat();
    f.setObjectType(kObjectType);
    f.setProperty(kKindProp, kind);
    f.setProperty(kIndexProp, index);
    if (!href.isEmpty()) {
        f.setAnchor(true);
        f.setAnchorHref(href);
    }
    cur.insertText(QString(QChar::ObjectReplacementCharacter), f);
}

QTextCursor DiffView::appendCardLine(const QTextCharFormat &fmt, bool indent) {
    appendLine(QString(), fmt);
    QTextCursor cur(document());
    cur.movePosition(QTextCursor::End);
    cur.setBlockCharFormat(fmt);
    if (indent && !m_avatarText.isEmpty()) insertObject(cur, SpacerObject, 0);
    cur.setCharFormat(fmt);
    return cur;
}

void DiffView::showHeader(const CommitInfo &c, const QList<RefInfo> &refs, const QString &headBranch,
                          const QList<Link> &parents, const QList<Link> &children, const QString &dateFormat) {
    clearAll();
    const QTextCharFormat plain = plainFormat(), text = cardFormat(), dim = cardFormat(1.0, false, true);
    auto date = [&](const Person &p) {
        const QString abs = QDateTime::fromSecsSinceEpoch(p.time).toString(dateFormat);
        const QString rel = CommitModel::relativeTime(p.time, QDateTime::currentSecsSinceEpoch());
        return rel.isEmpty() ? abs : QStringLiteral("%1 (%2)").arg(rel, abs);
    };

    if (!c.id.isPseudo()) {
        m_avatarText = initials(c.author.name);
        m_avatarColor = avatarColor(c.author.email.isEmpty() ? c.author.name : c.author.email);
        m_cardId = c.id.hex();
    }
    // A thin first line pads the top of the card.
    QTextCharFormat pad = cardFormat(0.45);
    appendCardLine(pad, false);

    QTextCursor cur = appendCardLine(cardFormat(1.3, true));
    cur.insertText(c.subject);
    if (!c.id.isPseudo()) {
        cur = appendCardLine(text);
        cur.insertText(c.author.name, text);
        if (!c.author.email.isEmpty()) cur.insertText(QStringLiteral(" <%1>").arg(c.author.email), dim);
        cur.insertText(QStringLiteral("  ·  ") + date(c.author), dim);
        const bool sameCommitter = c.committer.name == c.author.name && c.committer.email == c.author.email;
        if (!sameCommitter || qAbs(c.committer.time - c.author.time) > 60) {
            cur = appendCardLine(dim);
            cur.insertText(tr("Committed by "), dim);
            cur.insertText(sameCommitter ? tr("the author") : c.committer.nameEmail(), text);
            cur.insertText(QStringLiteral("  ·  ") + date(c.committer), dim);
        }

        // Commit id chip (click to copy) and ref labels.
        cur = appendCardLine(text);
        insertObject(cur, IdChipObject, 0, QStringLiteral("copy:") + c.id.hex());
        m_cardPills = groupRefPills(refs, headBranch);
        for (int i = 0; i < m_cardPills.size(); ++i) {
            cur.insertText(QStringLiteral(" "), text);
            insertObject(cur, PillObject, i);
        }
    }

    auto linkLines = [&](const QString &label, const QList<Link> &links) {
        for (const Link &l : links) {
            QTextCursor lc = appendCardLine(text);
            lc.insertText(label, dim);
            QTextCharFormat linkFmt = text;
            linkFmt.setForeground(Settings::instance().linkColor);
            linkFmt.setFontUnderline(true);
            linkFmt.setAnchor(true);
            linkFmt.setAnchorHref(QStringLiteral("commit:") + l.first.hex());
            lc.insertText(l.first.isPseudo() ? (l.first.isWorkdir() ? tr("Local uncommitted changes")
                                                                    : tr("Local changes in index"))
                                             : l.first.shortHex(10),
                          linkFmt);
            if (!l.second.isEmpty()) lc.insertText(QStringLiteral("  ") + l.second, text);
        }
    };
    linkLines(tr("Parent: "), parents);
    linkLines(tr("Child: "), children);
    m_nearbyBlock = int(m_meta.size());
    appendCardLine(pad, false);
    m_cardEnd = int(m_meta.size());

    // The message after the subject line, indented like git log does.
    if (!c.id.isPseudo() && m_showMessage) {
        QStringList body = c.message().split(QLatin1Char('\n'));
        body.removeFirst();
        while (!body.isEmpty() && body.first().trimmed().isEmpty()) body.removeFirst();
        while (!body.isEmpty() && body.last().trimmed().isEmpty()) body.removeLast();
        if (!body.isEmpty()) {
            appendLine(QString(), plain);
            for (const QString &line : body) appendLine(QStringLiteral("    ") + line, plain);
        }
    }
    appendLine(QString(), plain);
    m_headerEnd = int(m_meta.size());
    updateExtraSelections();
    scrollToTop();
}

void DiffView::showRangeHeader(const QString &text) {
    clearAll();
    const QTextCharFormat pad = cardFormat(0.45), fmt = plainFormat();
    appendCardLine(pad, false);
    for (const QString &line : text.split(QLatin1Char('\n'))) appendCardLine(fmt, false).insertText(line, fmt);
    appendCardLine(pad, false);
    m_cardEnd = int(m_meta.size());
    appendLine(QString(), plainFormat());
    m_headerEnd = int(m_meta.size());
}

void DiffView::showNearby(const NearbyRefs &n, int maxRefs) {
    if (m_nearbyBlock < 0) return;
    QList<QPair<QString, QString>> lines;
    auto fmt = [&](const QString &label, const QStringList &names) {
        if (names.isEmpty()) return;
        QStringList shown = names.mid(0, maxRefs);
        QString s = shown.join(QStringLiteral(", "));
        if (names.size() > maxRefs) s += QStringLiteral(", ...");
        lines.append({label, s});
    };
    fmt(tr("Branches: "), n.branches);
    fmt(tr("Follows: "), n.follows);
    fmt(tr("Precedes: "), n.precedes);
    if (lines.isEmpty()) return;

    const int at = m_nearbyBlock;
    QTextBlock block = document()->findBlockByNumber(at - 1);
    if (!block.isValid()) return;
    QTextCursor cur(block);
    cur.movePosition(QTextCursor::EndOfBlock);
    const int keep = verticalScrollBar()->value();
    const QTextCharFormat text = cardFormat(), dim = cardFormat(1.0, false, true);
    for (const auto &l : lines) {
        cur.insertBlock(QTextBlockFormat(), text);
        if (!m_avatarText.isEmpty()) insertObject(cur, SpacerObject, 0);
        cur.insertText(l.first, dim);
        cur.insertText(l.second, text);
    }
    const int k = int(lines.size());
    for (int i = 0; i < k; ++i) {
        m_meta.insert(at, DiffLineInfo());
        m_style.insert(at, HeaderStyle);
        m_markLen.insert(at, 0);
    }
    shiftBlocks(at, k);   // the diff may be shown already
    m_headerEnd += k;
    m_cardEnd += k;
    m_nearbyBlock = -1;
    verticalScrollBar()->setValue(keep);
    updateExtraSelections();
}

QColor DiffView::wordBg(bool old) {
    const Settings &st = Settings::instance();
    return old ? Settings::mix(st.diffOldBg, st.diffOldColor, 0.22) : Settings::mix(st.diffNewBg, st.diffNewColor, 0.22);
}

QColor DiffView::whitespaceErrorBg() {
    // git's "red background", softened so that a tab or a long run doesn't shout.
    QColor c = Settings::instance().diffOldColor;
    c.setAlphaF(Settings::darkTheme() ? 0.7 : 0.55);
    return c;
}

QList<QPair<int, int>> DiffView::whitespaceErrorRanges(const QString &line) {
    auto blank = [](QChar c) {
        return c == QLatin1Char(' ') || c == QLatin1Char('\t') || c == QLatin1Char('\r') || c == kCarriageReturn;
    };
    QList<QPair<int, int>> out;
    // Spaces just before a tab in the indent.
    int indent = 0;
    while (indent < line.size() && (line[indent] == QLatin1Char(' ') || line[indent] == QLatin1Char('\t'))) ++indent;
    for (int i = 0; i < indent;) {
        if (line[i] != QLatin1Char(' ')) {
            ++i;
            continue;
        }
        int j = i;
        while (j < indent && line[j] == QLatin1Char(' ')) ++j;
        if (j < indent) out.append({i, j - i});   // a tab follows
        i = j;
    }
    // White space at the end (all of a blank line's).
    int end = int(line.size());
    while (end > 0 && blank(line[end - 1])) --end;
    if (end < line.size()) {
        out.removeIf([end](const QPair<int, int> &r) { return r.first + r.second > end; });   // in the trailing run
        out.append({end, int(line.size()) - end});
    }
    return out;
}

void DiffView::addWhitespaceErrors(const QString &text, int from, int shift, QList<WordRange> *ranges) {
    for (const auto &[start, len] : whitespaceErrorRanges(text.mid(from)))
        ranges->append({start + from + shift, len, ErrorStyle});
}

void DiffView::setWhitespaceErrors(bool on) {
    if (on == m_whitespaceErrors) return;
    m_whitespaceErrors = on;
    m_highlighter->rehighlight();
}

QString DiffView::whitespaceErrorAt(const QPoint &at) const {
    if (!m_whitespaceErrors) return {};
    const QTextCursor c = cursorForPosition(at);
    const QTextBlock block = c.block();
    const int n = block.blockNumber(), pos = c.positionInBlock();
    // The character under the pointer (cursorForPosition() gives the nearest boundary).
    const QRectF r = cursorRect(c);
    const int ch = at.x() >= r.left() ? pos : pos - 1;
    const QString text = block.text();
    if (ch < 0 || ch >= text.size()) return {};
    for (const WordRange &w : m_wordRanges.value(n)) {
        if (w.kind != ErrorStyle || ch < w.start || ch >= w.start + w.len) continue;
        if (text[ch] == kCarriageReturn) return tr("Carriage return: the line ends with CRLF");
        if (w.start + w.len < text.size() && text[w.start + w.len] == QLatin1Char('\t'))
            return tr("Space before a tab in the indent");
        return tr("Trailing white space");
    }
    return {};
}

int DiffView::gutterWidth() const {
    if (m_gutterDigits == 0) return 0;
    const int digit = QFontMetrics(font()).horizontalAdvance(QLatin1Char('9'));
    const int column = m_gutterDigits * digit + 10;
    return (m_singleNumberColumn || m_splitWidth > 0 ? column : 2 * column) + 6;
}

void DiffView::updateGutter() {
    int maxLine = 0;
    for (const DiffLineInfo &m : std::as_const(m_meta)) maxLine = qMax(maxLine, qMax(m.oldLine, m.newLine));
    m_gutterDigits = maxLine > 0 && m_lineNumbers ? qMax(3, int(QString::number(maxLine).size())) : 0;
    setViewportMargins(gutterWidth(), 0, 0, 0);
    const QRect cr = contentsRect();
    m_gutter->setGeometry(cr.left(), cr.top(), gutterWidth(), cr.height());
    m_gutter->setVisible(m_gutterDigits > 0);
    m_gutter->update();
}

void DiffView::resizeEvent(QResizeEvent *e) {
    QPlainTextEdit::resizeEvent(e);
    if (m_splitWidth > 0) m_resplitTimer->start();
    const QRect cr = contentsRect();
    m_gutter->setGeometry(cr.left(), cr.top(), gutterWidth(), cr.height());
}

void DiffView::changeEvent(QEvent *e) {
    QPlainTextEdit::changeEvent(e);
    if (e->type() != QEvent::FontChange) return;
    // The text's font changed (applyFonts(), zooming, a screen with another DPI): what is measured
    // in it follows.
    setTabStopDistance(charWidth() * qMax(1, Settings::instance().tabStop));
    updateGutter();
    if (m_splitWidth > 0) m_resplitTimer->start();
}

void DiffView::paintGutter(QPaintEvent *e) {
    const Settings &st = Settings::instance();
    QPainter p(m_gutter);
    const int w = m_gutter->width();
    const QColor gutterBg = Settings::mix(st.bgColor, st.fgColor, Settings::darkTheme() ? 0.04 : 0.025);
    p.fillRect(e->rect(), gutterBg);
    // The separator from the text; the card and header bars, painted next, run across it.
    p.setPen(Settings::mix(gutterBg, st.fgColor, 0.12));
    p.drawLine(QPointF(w - 0.5, e->rect().top()), QPointF(w - 0.5, e->rect().bottom() + 1));
    const QColor cardBg = Settings::mix(st.bgColor, st.fgColor, Settings::darkTheme() ? 0.06 : 0.035);
    const QColor number = Settings::mix(st.fgColor, st.bgColor, 0.55);
    // The numbers in the diff text's font (see charWidth()).
    const QFontMetrics fm(font());
    p.setFont(font());
    const int digit = fm.horizontalAdvance(QLatin1Char('9'));
    const int column = m_gutterDigits * digit + 10;
    const int lineH = fm.height();
    const QPointF offset = contentOffset();
    auto headerBar = [&](const QRectF &r) {
        p.fillRect(r, st.fileSepBgColor);
        p.setPen(Settings::mix(st.fileSepBgColor, st.fgColor, 0.18));
        p.drawLine(QPointF(0, r.top() + 0.5), QPointF(w, r.top() + 0.5));
        p.drawLine(QPointF(0, r.bottom() - 0.5), QPointF(w, r.bottom() - 0.5));
    };
    for (QTextBlock b = firstVisibleBlock(); b.isValid(); b = b.next()) {
        const QRectF r = blockBoundingGeometry(b).translated(offset);
        if (r.top() > e->rect().bottom()) break;
        const QRectF row(0, r.top(), w, r.height());
        const int n = b.blockNumber();
        if (n < m_cardEnd) {
            p.fillRect(row, cardBg);
            if (n == m_cardEnd - 1) {
                p.setPen(Settings::mix(cardBg, st.fgColor, 0.15));
                p.drawLine(QPointF(0, r.bottom() - 0.5), QPointF(w, r.bottom() - 0.5));
            }
            continue;
        }
        if (m_fileStarts.contains(n)) {
            headerBar(row);
            continue;
        }
        if (n < m_style.size() && (m_style[n] == OldStyle || m_style[n] == NewStyle)) {
            const bool old = m_style[n] == OldStyle;
            const bool moved = (old ? m_movedOld : m_movedNew).contains(n);
            p.fillRect(QRectF(0, r.top(), w - 1, r.height()),
                       moved ? Settings::mix(movedBg(old), movedColor(old), 0.15) : wordBg(old));
        }
        if (n < m_style.size() && m_style[n] == RenameStyle)
            p.fillRect(QRectF(0, r.top(), w - 1, r.height()), Settings::mix(renameBg(), renameColor(), 0.12));
        if (auto split = m_splitRows.constFind(n); split != m_splitRows.cend()) {
            // Side by side: the old side's numbers here, the new side's between the columns.
            if (split->left == QLatin1Char('-'))
                p.fillRect(QRectF(0, r.top(), w - 1, r.height()),
                           m_movedOld.contains(n) ? Settings::mix(movedBg(true), movedColor(true), 0.15) : wordBg(true));
            else if (split->left == QLatin1Char('~'))
                p.fillRect(QRectF(0, r.top(), w - 1, r.height()), Settings::mix(renameBg(), renameColor(), 0.12));
            if (m_meta[n].oldLine > 0) {
                p.setPen(number);
                p.drawText(QRectF(0, r.top(), column - 4, lineH), Qt::AlignRight | Qt::AlignVCenter,
                           QString::number(m_meta[n].oldLine));
            }
            continue;
        }
        if (n >= m_meta.size() || m_meta[n].kind.isNull()) continue;
        const DiffLineInfo &m = m_meta[n];
        p.setPen(number);
        // Rendered Markdown: centred on the row's first line, which can be taller (a heading, a picture).
        const double firstH = m_mdRows.contains(n) && b.layout() && b.layout()->lineCount() > 0
                                  ? qMax(double(lineH), b.layout()->lineAt(0).height())
                                  : lineH;
        const QRectF first(0, r.top(), column - 4, firstH);
        if (m_singleNumberColumn) {
            p.drawText(first, Qt::AlignRight | Qt::AlignVCenter, QString::number(m.newLine));
        } else if (m_splitWidth > 0) {
            // A unified row among side-by-side ones (rendered Markdown): one number.
            p.drawText(first, Qt::AlignRight | Qt::AlignVCenter, QString::number(m.newLine > 0 ? m.newLine : m.oldLine));
        } else {
            if (m.oldLine > 0) p.drawText(first, Qt::AlignRight | Qt::AlignVCenter, QString::number(m.oldLine));
            if (m.newLine > 0)
                p.drawText(QRectF(column, r.top(), column - 4, firstH), Qt::AlignRight | Qt::AlignVCenter,
                           QString::number(m.newLine));
        }
    }
    FileHeader h;
    const QRectF sticky = stickyHeader(&h);
    if (!sticky.isNull()) headerBar(QRectF(0, sticky.top(), w, sticky.height()));
}

void DiffView::paintEvent(QPaintEvent *e) {
    const Settings &st = Settings::instance();
    {
        // The header card's background, under the text.
        QPainter p(viewport());
        const QPointF offset = contentOffset();
        const QColor cardBg = Settings::mix(st.bgColor, st.fgColor, Settings::darkTheme() ? 0.06 : 0.035);
        for (QTextBlock b = firstVisibleBlock(); b.isValid() && b.blockNumber() < m_cardEnd; b = b.next()) {
            const QRectF r = blockBoundingGeometry(b).translated(offset);
            if (r.top() > e->rect().bottom()) break;
            p.fillRect(QRectF(0, r.top(), viewport()->width(), r.height()), cardBg);
            if (b.blockNumber() == m_cardEnd - 1) {
                p.setPen(Settings::mix(cardBg, st.fgColor, 0.15));
                p.drawLine(QPointF(0, r.bottom() - 0.5), QPointF(viewport()->width(), r.bottom() - 0.5));
            }
        }
    }
    {
        // Tinted backgrounds of removed, added and hunk header lines.
        QPainter p(viewport());
        const QPointF offset = contentOffset();
        const QColor hunkBg = Settings::mix(st.bgColor, st.diffHunkColor, Settings::darkTheme() ? 0.12 : 0.06);
        for (QTextBlock b = firstVisibleBlock(); b.isValid(); b = b.next()) {
            const QRectF r = blockBoundingGeometry(b).translated(offset);
            if (r.top() > e->rect().bottom()) break;
            const int n = b.blockNumber();
            if (n >= m_style.size()) break;
            const quint8 style = m_style[n];
            if (style == SplitStyle) {
                const SplitRow row = m_splitRows.value(n);
                const double mid = splitRightX();
                const double leftEnd = mid - (kSplitMiddle - 1) * charWidth();
                const QBrush filler(Settings::mix(st.bgColor, st.fgColor, 0.12), Qt::BDiagPattern);
                auto side = [&](QChar kind, double x1, double x2, bool old) {
                    const QRectF rr(x1, r.top(), x2 - x1, r.height());
                    const bool moved = (old ? m_movedOld : m_movedNew).contains(n);
                    if (kind.isNull()) p.fillRect(rr, filler);
                    else if (moved) p.fillRect(rr, movedBg(old));
                    else if (kind == QLatin1Char('~')) p.fillRect(rr, renameBg());
                    else if (kind != QLatin1Char(' ')) p.fillRect(rr, old ? st.diffOldBg : st.diffNewBg);
                };
                side(row.left, 0, leftEnd, true);
                side(row.right, mid, viewport()->width(), false);
                if (row.right == QLatin1Char('+'))
                    p.fillRect(QRectF(leftEnd, r.top(), mid - leftEnd, r.height()),
                               m_movedNew.contains(n) ? Settings::mix(movedBg(false), movedColor(false), 0.15) : wordBg(false));
                else if (row.right == QLatin1Char('~'))
                    p.fillRect(QRectF(leftEnd, r.top(), mid - leftEnd, r.height()), Settings::mix(renameBg(), renameColor(), 0.12));
                continue;
            }
            const bool moved = (style == OldStyle && m_movedOld.contains(n)) || (style == NewStyle && m_movedNew.contains(n));
            const QColor bg = moved ? movedBg(style == OldStyle)
                              : style == OldStyle ? st.diffOldBg
                              : style == NewStyle ? st.diffNewBg
                              : style == HunkStyle || style == GapStyle || style == FoldStyle ? hunkBg
                              : style == RenameStyle ? renameBg()
                              : style == BannerStyle ? Settings::mix(st.bgColor, renameColor(), Settings::darkTheme() ? 0.16 : 0.1)
                              : style == SectionStyle ? sectionBg()
                                                     : QColor();
            if (bg.isValid()) p.fillRect(QRectF(0, r.top(), viewport()->width(), r.height()), bg);
            if (auto md = m_mdRows.constFind(n); md != m_mdRows.cend()) paintMarkdownRow(&p, r, m_mdRowInfo[*md]);
        }
    }
    QPlainTextEdit::paintEvent(e);
    if (!m_imageBlocks.isEmpty()) {
        QPainter p(viewport());
        const QPointF offset = contentOffset();
        for (QTextBlock b = firstVisibleBlock(); b.isValid(); b = b.next()) {
            const QRectF r = blockBoundingGeometry(b).translated(offset);
            if (r.top() > e->rect().bottom()) break;
            if (auto it = m_imageBlocks.constFind(b.blockNumber()); it != m_imageBlocks.cend()) {
                decodeImages(m_images[it.value()]);
                paintImageDiff(&p, r, m_images[it.value()]);
            }
        }
    }
    if (!m_hunkActions.isEmpty()) {
        // Buttons at the right end of hunk lines, over a patch of the line's background.
        QPainter p(viewport());
        const QPointF offset = contentOffset();
        const QColor hunkBg = Settings::mix(st.bgColor, st.diffHunkColor, Settings::darkTheme() ? 0.12 : 0.06);
        for (QTextBlock b = firstVisibleBlock(); b.isValid(); b = b.next()) {
            const QRectF r = blockBoundingGeometry(b).translated(offset);
            if (r.top() > e->rect().bottom()) break;
            const int n = b.blockNumber();
            auto it = m_hunkActions.constFind(n);
            if (it == m_hunkActions.cend()) continue;
            const QList<Button> buttons = hunkButtons(r, m_meta[n].path, m_meta[n].hunk, it.value());
            if (buttons.isEmpty()) continue;
            p.fillRect(QRectF(buttons.last().rect.left() - 8, r.top(), r.right() - buttons.last().rect.left() + 8, r.height()), hunkBg);
            for (const Button &bt : buttons)
                if (!hiddenWhileBusy(bt)) paintButton(&p, bt, hunkBg);
        }
    }
    if (!m_gapRows.isEmpty() || !m_functionRows.isEmpty() || !m_foldRows.isEmpty()) {
        // The buttons showing unchanged lines (and folded files), on gap rows and hunk lines, over a patch of the
        // line's background (a long hunk line's text runs under them).
        QPainter p(viewport());
        const QPointF offset = contentOffset();
        const QColor hunkBg = Settings::mix(st.bgColor, st.diffHunkColor, Settings::darkTheme() ? 0.12 : 0.06);
        for (QTextBlock b = firstVisibleBlock(); b.isValid(); b = b.next()) {
            const QRectF r = blockBoundingGeometry(b).translated(offset);
            if (r.top() > e->rect().bottom()) break;
            const QList<Button> buttons = gapButtons(r, b.blockNumber());
            if (buttons.isEmpty()) continue;
            const QRectF first = buttons.first().rect, last = buttons.last().rect;
            p.fillRect(QRectF(first.left() - 6, first.top() - 1, last.right() - first.left() + 12, first.height() + 2), hunkBg);
            for (const Button &bt : buttons) paintButton(&p, bt, hunkBg);
        }
    }
    if (const auto banner = bannerButton()) {
        // The renames banner's button, over a patch of its background (long text runs under it).
        QPainter p(viewport());
        const QColor bg = Settings::mix(st.bgColor, renameColor(), Settings::darkTheme() ? 0.16 : 0.1);
        p.fillRect(QRectF(banner->rect.left() - 8, banner->rect.top() - 1, viewport()->width() - banner->rect.left() + 8,
                          banner->rect.height() + 2),
                   bg);
        paintButton(&p, *banner, bg);
    }
    if (!m_moves.isEmpty()) {
        // Moved runs: a bar along the left edge of each end (each run its own, a gap between
        // runs that follow each other), and the link to the other end on its first line.
        QPainter p(viewport());
        const QPointF offset = contentOffset();
        const double leftEnd = m_splitWidth > 0 ? splitRightX() - (kSplitMiddle - 1) * charWidth() : 0;
        for (QTextBlock b = firstVisibleBlock(); b.isValid(); b = b.next()) {
            const QRectF r = blockBoundingGeometry(b).translated(offset);
            if (r.top() > e->rect().bottom()) break;
            const int n = b.blockNumber();
            auto bar = [&](bool old, double x) {
                const int move = blockMove(n, old);
                if (move < 0) return;
                const MoveRows &rows = m_moveRows[move];
                const double top = r.top() + (n == (old ? rows.oldFirst : rows.newFirst) ? 2 : 0);
                p.fillRect(QRectF(x, top, 3, r.bottom() - top), movedColor(old));
            };
            bar(true, 0);
            bar(false, m_splitWidth > 0 ? leftEnd + 1 : 0);
            for (const Button &bt : moveLinks(n, r)) {
                const bool old = bt.action == MoveToLink || bt.action == MoveCompareOld;
                const QColor base = movedBg(old);
                p.fillRect(QRectF(bt.rect.left() - 6, r.top(), bt.rect.width() + 12, r.height()), base);
                paintButton(&p, bt, base);
            }
        }
    }
    if (m_splitWidth > 0 && !m_splitRows.isEmpty()) {
        // Side by side: the divider and the new side's line numbers between the columns.
        QPainter p(viewport());
        const QPointF offset = contentOffset();
        const double cw = charWidth();
        const double mid = splitRightX(), leftEnd = mid - (kSplitMiddle - 1) * cw;
        p.setFont(font());
        const QColor number = Settings::mix(st.fgColor, st.bgColor, 0.55);
        const QColor divider = Settings::mix(st.bgColor, st.fgColor, 0.15);
        for (QTextBlock b = firstVisibleBlock(); b.isValid(); b = b.next()) {
            const QRectF r = blockBoundingGeometry(b).translated(offset);
            if (r.top() > e->rect().bottom()) break;
            const int n = b.blockNumber();
            if (!m_splitRows.contains(n)) continue;
            p.setPen(divider);
            p.drawLine(QPointF(leftEnd + 0.5, r.top()), QPointF(leftEnd + 0.5, r.bottom() + 1));
            if (m_meta[n].newLine > 0 && m_lineNumbers) {
                p.setPen(number);
                p.drawText(QRectF(leftEnd, r.top(), mid - leftEnd - cw, r.height()), Qt::AlignRight | Qt::AlignVCenter,
                           QString::number(m_meta[n].newLine));
            }
        }
    }
    {
        // File header bars over their (transparent) text, and the sticky one at the top.
        QPainter p(viewport());
        const QPointF offset = contentOffset();
        const int first = firstVisibleBlock().blockNumber();
        for (auto it = m_fileStarts.lowerBound(first); it != m_fileStarts.cend(); ++it) {
            const QTextBlock b = document()->findBlockByNumber(it.key());
            if (!b.isValid()) break;
            const QRectF r = blockBoundingGeometry(b).translated(offset);
            if (r.top() > viewport()->height()) break;
            paintFileHeader(&p, QRectF(0, r.top(), viewport()->width(), r.height()), it.value());
        }
        FileHeader h;
        const QRectF sticky = stickyHeader(&h);
        if (!sticky.isNull()) {
            paintFileHeader(&p, sticky, h);
            QLinearGradient shadow(0, sticky.bottom(), 0, sticky.bottom() + 4);
            shadow.setColorAt(0, QColor(0, 0, 0, Settings::darkTheme() ? 90 : 40));
            shadow.setColorAt(1, QColor(0, 0, 0, 0));
            p.fillRect(QRectF(0, sticky.bottom(), viewport()->width(), 4), shadow);
        }
    }
    if (m_avatarText.isEmpty() || m_cardEnd < 3) return;
    // The avatar: the author's initials in a circle beside the subject and author lines.
    const QTextBlock subject = document()->findBlockByNumber(1), author = document()->findBlockByNumber(2);
    if (!subject.isValid() || !author.isValid()) return;
    const QPointF offset = contentOffset();
    const QRectF r1 = blockBoundingGeometry(subject).translated(offset), r2 = blockBoundingGeometry(author).translated(offset);
    const double top = r1.top(), bottom = r2.bottom();
    const double d = qMin(bottom - top, HeaderObjects::indent(st.uiFont, viewport()) - 18.0);
    const QRectF circle(document()->documentMargin() + 8, (top + bottom - d) / 2, d, d);
    if (circle.bottom() < 0) return;
    QPainter p(viewport());
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(Qt::NoPen);
    p.setBrush(m_avatarColor);
    p.drawEllipse(circle);
    QFont f = st.uiFont;
    f.setBold(true);
    f.setPixelSize(qMax(8, int(d * 0.4)));
    p.setFont(f);
    p.setPen(Qt::white);
    p.drawText(circle, Qt::AlignCenter, m_avatarText);
}

QRectF DiffView::stickyHeader(FileHeader *out) const {
    const QTextBlock top = firstVisibleBlock();
    if (!top.isValid() || m_fileStarts.isEmpty()) return {};
    const QPointF offset = contentOffset();
    // The header of the file the top line belongs to, unless that header is itself fully visible.
    auto it = m_fileStarts.upperBound(top.blockNumber());
    if (it == m_fileStarts.cbegin()) return {};
    auto cur = std::prev(it);
    const QTextBlock hb = document()->findBlockByNumber(cur.key());
    if (!hb.isValid()) return {};
    const QRectF hr = blockBoundingGeometry(hb).translated(offset);
    if (hr.top() >= 0) return {};
    double y = 0;
    if (it != m_fileStarts.cend()) {   // pushed up by the next file's header
        const QTextBlock nb = document()->findBlockByNumber(it.key());
        if (nb.isValid()) y = qMin(0.0, blockBoundingGeometry(nb).translated(offset).top() - hr.height());
    }
    const QRectF sticky(0, y, viewport()->width(), hr.height());
    if (out) {
        *out = cur.value();
        out->function = functionAt(blockBelow(sticky));
    }
    return sticky;
}

DiffView::HeaderLayout DiffView::headerLayout(const QRectF &r, const FileHeader &h) const {
    const QFont font = Settings::instance().uiFont;
    const QFontMetricsF fm(font, viewport());   // measured where it is painted (see charWidth())
    HeaderLayout l;
    double x = r.left() + 8 + document()->documentMargin();
    const double cy = r.center().y();
    const double s = qMin(r.height() - 6, fm.height() + 2);   // the badge's and copy button's size
    if (h.foldable && !h.path.isEmpty()) {
        l.fold = QRectF(x - 4, cy - s / 2, s, s);
        x += s + 2;
    }
    if (!h.status.isNull()) {
        l.badge = QRectF(x, cy - s / 2, s, s);
        x += s + 8;
    }
    l.pathX = x;

    // The path, directory dimmed and file name in bold, then the copy button.
    constexpr double gap = 4;
    const double rightParts = headerRightParts(nullptr, r, h);
    double avail = rightParts - x - gap - s;
    if (avail <= 10) return l;
    QFont bold = font;
    bold.setBold(true);
    const QFontMetricsF bm(bold, viewport());
    const int slash = int(h.title.lastIndexOf(QLatin1Char('/')));
    QString dir = h.plainTitle || h.title.contains(QStringLiteral(" → ")) || slash < 0 ? QString() : h.title.left(slash + 1);
    QString name = dir.isEmpty() ? h.title : h.title.mid(slash + 1);
    double nw = bm.horizontalAdvance(name);
    // The chips after the copy button: if there is room for them all and the name (or some of it).
    QList<double> chipWidths;
    if (!h.chips.isEmpty() && !h.plainTitle) {
        const QFontMetricsF cm(chipFont(), viewport());
        double chipsWidth = 6;
        for (const FileHeader::Chip &c : h.chips) {
            chipWidths << cm.horizontalAdvance(c.text) + 14;
            chipsWidth += chipWidths.last() + 5;
        }
        if (avail - chipsWidth >= qMin(nw, 80.0)) avail -= chipsWidth;
        else chipWidths.clear();
    }
    // The function after them (the sticky header's): the room left, at least some of it while the
    // name keeps some.
    const QFontMetricsF fnm(this->font(), viewport());
    if (!h.function.isEmpty() && !h.plainTitle) {
        const double reserve = qMin(fnm.horizontalAdvance(h.function) + 30, avail * 0.45);
        if (avail - reserve >= qMin(nw, 80.0)) avail -= reserve;
    }
    if (nw >= avail) {
        name = bm.elidedText(name, Qt::ElideLeft, avail);
        dir.clear();
    } else {
        dir = fm.elidedText(dir, Qt::ElideLeft, avail - nw);
    }
    l.dir = dir;
    l.name = name;
    l.dirWidth = fm.horizontalAdvance(dir);
    l.copy = QRectF(x + l.dirWidth + bm.horizontalAdvance(name) + gap, cy - s / 2, s, s);
    const double ch = qMax(10.0, s - 3);
    double cx = l.copy.right() + 6;
    for (double w : std::as_const(chipWidths)) {
        l.chips << QRectF(cx, cy - ch / 2, w, ch);
        cx += w + 5;
    }
    if (!h.function.isEmpty() && !h.plainTitle) {
        const double fx = (l.chips.isEmpty() ? l.copy.right() : l.chips.last().right()) + 8;
        const double room = rightParts - 12 - fx;
        const double sep = fm.horizontalAdvance(QStringLiteral("›")) + 8;   // "›" before it
        if (room - sep >= 40) {
            l.function = QRectF(fx, r.top(), room, r.height());
            l.functionText = fnm.elidedText(h.function, Qt::ElideRight, room - sep);
        }
    }
    return l;
}

double DiffView::headerRightParts(QPainter *p, const QRectF &r, const FileHeader &h) const {
    const Settings &st = Settings::instance();
    const QColor bg = st.fileSepBgColor;
    const QColor dim = Settings::mix(st.fgColor, bg, 0.45);
    const QFontMetricsF fm(st.uiFont, viewport());
    double right = r.right() - 10;
    for (const Button &b : headerButtons(r, h)) {
        if (p && !hiddenWhileBusy(b)) paintButton(p, b, bg);
        right = qMin(right, b.rect.left() - 14);
    }
    if (p) p->setFont(st.uiFont);
    // `t` ending at `right`, which moves to its left edge.
    auto text = [&](const QString &t, const QColor &color) {
        const double w = fm.horizontalAdvance(t);
        right -= w;
        if (!p) return;
        p->setPen(color);
        p->drawText(QRectF(right, r.top(), w + 1, r.height()), Qt::AlignVCenter, t);
    };
    // Line counts and a five-block bar, or "binary".
    if (h.binary) {
        text(tr("binary"), dim);
        right -= 10;
    } else if (h.added || h.removed) {
        if (h.submodule) {
            text(tr("%1 commits").arg(h.added + h.removed), dim);
        } else {
            right = drawChangeBar(p, right, r.center().y(), qMax(5.0, fm.height() * 0.5), h.added, h.removed) - 8;
            text(QStringLiteral("−%1").arg(h.removed), removedColor());
            right -= 6;
            text(QStringLiteral("+%1").arg(h.added), addedColor());
        }
        right -= 12;
    }
    if (h.submodule) {
        text(tr("submodule"), dim);
        right -= 12;
    }
    return right;
}

void DiffView::paintFileHeader(QPainter *p, const QRectF &r, const FileHeader &h) const {
    const Settings &st = Settings::instance();
    const QColor bg = st.fileSepBgColor, fg = st.fgColor;
    p->save();
    p->setRenderHint(QPainter::Antialiasing, true);
    p->fillRect(r, bg);
    p->setPen(Settings::mix(bg, fg, 0.18));
    p->drawLine(QPointF(r.left(), r.top() + 0.5), QPointF(r.right(), r.top() + 0.5));
    p->drawLine(QPointF(r.left(), r.bottom() - 0.5), QPointF(r.right(), r.bottom() - 0.5));

    const HeaderLayout l = headerLayout(r, h);
    QFont font = st.uiFont;
    p->setFont(font);
    if (auto b = foldButtonOf(r, h)) paintButton(p, *b, bg);
    if (!l.badge.isNull()) drawStatusBadge(p, l.badge, h.status);
    headerRightParts(p, r, h);
    if (!l.copy.isNull()) {
        p->setFont(font);
        p->setPen(Settings::mix(fg, bg, 0.45));
        p->drawText(QRectF(l.pathX, r.top(), l.dirWidth + 1, r.height()), Qt::AlignVCenter, l.dir);
        font.setBold(true);
        p->setFont(font);
        p->setPen(fg);
        const double nameX = l.pathX + l.dirWidth;
        p->drawText(QRectF(nameX, r.top(), l.copy.left() - nameX, r.height()), Qt::AlignVCenter, l.name);
        if (auto b = copyButton(r, h)) paintButton(p, *b, bg);
        p->setFont(chipFont());
        for (int i = 0; i < l.chips.size() && i < h.chips.size(); ++i) {
            const QRectF c = l.chips[i];
            p->setPen(Settings::mix(fg, bg, 0.3));
            p->setBrush(Settings::mix(bg, fg, 0.06));
            p->drawRoundedRect(c.adjusted(0.5, 0.5, -0.5, -0.5), c.height() / 2, c.height() / 2);
            p->setPen(Settings::mix(fg, bg, 0.15));
            p->drawText(c, Qt::AlignCenter, h.chips[i].text);
        }
        if (!l.function.isNull()) {   // "› function"
            const QString sep = QStringLiteral("›");
            p->setFont(st.uiFont);
            p->setPen(Settings::mix(fg, bg, 0.55));
            const double sw = QFontMetricsF(st.uiFont, viewport()).horizontalAdvance(sep) + 8;
            p->drawText(QRectF(l.function.left(), r.top(), sw, r.height()), Qt::AlignVCenter, sep);
            p->setFont(this->font());
            p->setPen(Settings::mix(fg, bg, 0.2));
            p->drawText(l.function.adjusted(sw, 0, 0, 0), Qt::AlignVCenter, l.functionText);
        }
    }
    p->restore();
}

void DiffView::mousePressEvent(QMouseEvent *e) {
    if (e->button() == Qt::LeftButton) {
        if (auto b = buttonAt(e->position())) {
            m_pressedButton = b;
            e->accept();
            return;
        }
        // An image comparison's slider or swipe divider.
        for (int i = 0; i < m_images.size(); ++i) {
            const QRectF r = imageBlockRect(i);
            if (r.isNull() || !r.contains(e->position())) continue;
            const ImageLayout l = imageLayout(r, m_images[i]);
            const bool onion = !l.slider.isNull() && l.slider.adjusted(-8, -10, 8, 10).contains(e->position());
            const bool swipe = m_imageMode == ImageSwipe && !l.modes[0].isNull() && l.area.contains(e->position());
            if (onion || swipe) {
                m_dragImage = i;
                dragImage(e->position());
                e->accept();
                return;
            }
        }
    }
    // A click on the sticky header goes to the top of its file.
    FileHeader h;
    const QRectF sticky = stickyHeader(&h);
    if (e->button() == Qt::LeftButton && !sticky.isNull() && sticky.contains(e->position())) {
        scrollToFile(h.path);
        e->accept();
        return;
    }
    QPlainTextEdit::mousePressEvent(e);
}

bool DiffView::viewportEvent(QEvent *e) {
    if (e->type() == QEvent::ToolTip) {
        auto *he = static_cast<QHelpEvent *>(e);
        const QString href = anchorAt(he->pos());
        if (href.startsWith(QLatin1String("copy:"))) {
            QToolTip::showText(he->globalPos(), tr("Copy the commit ID %1").arg(href.mid(5)), viewport());
            return true;
        }
        if (href.startsWith(QLatin1String("commit:"))) {
            QToolTip::showText(he->globalPos(), href.mid(7), viewport());
            return true;
        }
        if (auto b = buttonAt(he->pos())) {
            QString tip;
            switch (b->action) {
            case StageAction: tip = b->hunk >= 0 ? tr("Add this hunk to the index") : tr("Add the file's changes to the index"); break;
            case UnstageAction: tip = b->hunk >= 0 ? tr("Take this hunk out of the index") : tr("Take the file's changes out of the index"); break;
            case DiscardAction: tip = b->hunk >= 0 ? tr("Revert this hunk in the work tree") : tr("Revert the file in the work tree to the index"); break;
            case DeleteAction: tip = tr("Delete this untracked file"); break;
            case CopyPathButton: tip = tr("Copy the path %1").arg(FileDiff::pathOfId(b->path)); break;
            case ViewedButton:
                tip = m_viewed.value(b->path) == Viewed ? tr("You have viewed this file: click to mark it unviewed")
                      : m_viewed.value(b->path) == ChangedSinceViewed
                          ? tr("Changed since you viewed it: click to mark it viewed again")
                          : tr("Mark this file viewed once you have read its changes");
                break;
            case ImageModeButton:
                tip = b->hunk == ImageSideBySide ? tr("The old and the new version side by side")
                      : b->hunk == ImageOnionSkin ? tr("The new version over the old one: drag the slider to fade from one to the other")
                                                  : tr("Drag across the image: the old version left of the divider, the new one right of it");
                break;
            case MarkdownModeButton:
                tip = b->hunk == 1 ? tr("Show Markdown files rendered: formatted, with their pictures (one row per line, "
                                        "hunks as in the source)")
                                   : tr("Show the Markdown source");
                break;
            case ExpandUpButton: tip = tr("Show %1 more lines above this hunk").arg(kExpandStep); break;
            case FunctionButton: tip = tr("Show the whole function this hunk is in, as git diff -W does"); break;
            case FoldRenamesButton:
                tip = foldRenames() ? tr("Show the lines where only a rename changed as removed and added lines")
                                    : tr("Show each line where only a rename changed as one row, the renamed words marked");
                break;
            case ExpandDownButton: tip = tr("Show %1 more lines below the hunk above").arg(kExpandStep); break;
            case ExpandAllButton: {
                int hidden = -1;
                for (auto it = m_gapRows.cbegin(); it != m_gapRows.cend(); ++it)
                    if (it->gap == b->hunk && it.key() < m_meta.size() && m_meta[it.key()].path == b->path) hidden = it->hidden;
                tip = hidden < 0    ? tr("Show the rest of the file")
                      : hidden == 1 ? tr("Show the unchanged line hidden here")
                                    : tr("Show the %1 unchanged lines hidden here").arg(hidden);
                break;
            }
            case MoveFromLink:
            case MoveToLink: {
                const MovedBlock &mb = m_moves[b->hunk];
                const FileDiff &other = m_lastResult.files[b->action == MoveToLink ? mb.newFile : mb.oldFile];
                tip = (b->action == MoveToLink ? tr("Go to where these lines were added: %1") : tr("Go to where these lines were removed: %1"))
                          .arg(other.path());
                break;
            }
            case MoveCompareOld:
            case MoveCompareNew:
                tip = tr("Show how these lines changed as they moved");
                break;
            case FoldFileButton: tip = b->hunk == 1 ? tr("Show this file's changes") : tr("Fold this file's changes away"); break;
            case UnfoldButton: tip = tr("Show this file's changes"); break;
            }
            QToolTip::showText(he->globalPos(), tip, viewport());
            return true;
        }
        if (const QString tip = markdownTip(he->pos()); !tip.isEmpty()) {
            QToolTip::showText(he->globalPos(), tip, viewport());
            return true;
        }
        if (const QString tip = chipTipAt(he->pos()); !tip.isEmpty()) {
            QToolTip::showText(he->globalPos(), tip, viewport());
            return true;
        }
        if (const QString tip = whitespaceErrorAt(he->pos()); !tip.isEmpty()) {
            QToolTip::showText(he->globalPos(), tip, viewport());
            return true;
        }
        if (!m_renameRows.isEmpty()) {
            // A folded rename (side by side, a wrapped one's first row): the line it was.
            int b = cursorForPosition(he->pos()).blockNumber();
            for (int up = 0; b >= 0 && up < 64 && !m_renameRows.contains(b) && m_splitRows.value(b).left == QLatin1Char('~'); ++up)
                --b;
            if (const auto it = m_renameRows.constFind(b); it != m_renameRows.cend()) {
                QToolTip::showText(he->globalPos(),
                                   tr("Only a rename changed this line. It was:\n%1").arg(it.value().trimmed()), viewport());
                return true;
            }
        }
        bool old = false;
        if (const int move = moveAt(he->pos(), &old); move >= 0) {
            const MovedBlock &mb = m_moves[move];
            const FileDiff &other = m_lastResult.files[old ? mb.newFile : mb.oldFile];
            QString tip = old ? tr("Moved to %1").arg(other.path()) : tr("Moved from %1").arg(other.path());
            if (mb.reindented) tip += tr(", indented differently");
            const int b = cursorForPosition(he->pos()).blockNumber();
            if ((old ? m_editedOld : m_editedNew).contains(b))
                tip += old ? tr("\nThis line was changed or left out as the lines moved.")
                           : tr("\nThis line was changed or added as the lines moved.");
            else if (mb.edited)
                tip += tr("\nSome of the lines changed as they moved.");
            QToolTip::showText(he->globalPos(), tip, viewport());
            return true;
        }
        QToolTip::hideText();
    }
    return QPlainTextEdit::viewportEvent(e);
}

void DiffView::setSideBySide(bool on) {
    m_sideBySide = on;
    applyFonts();
}

double DiffView::charWidth() const { return QFontMetricsF(font()).horizontalAdvance(QLatin1Char(' ')); }

int DiffView::splitColumns() const {
    const double cw = charWidth();
    const double avail = viewport()->width() - 2 * document()->documentMargin() - 4;
    const int total = int(avail / qMax(1.0, cw)) - 1;
    return qMax(16, (total - kSplitMiddle) / 2);
}

double DiffView::splitRightX() const {
    const double cw = charWidth();
    return contentOffset().x() + document()->documentMargin() + (m_splitWidth + kSplitMiddle) * cw - cw / 2;
}

void DiffView::rerenderBody() {
    if (!m_hasResult) return;
    // Rendered again where it was: not a scroll to report.
    QScopedValueRollback quiet(m_quietScroll, true);
    const int keep = verticalScrollBar()->value();
    QTextCursor c(document());
    if (m_headerEnd > 0) {
        c.setPosition(document()->findBlockByNumber(m_headerEnd - 1).position());
        c.movePosition(QTextCursor::EndOfBlock);
    }
    c.movePosition(QTextCursor::End, QTextCursor::KeepAnchor);
    c.removeSelectedText();
    m_meta.resize(m_headerEnd);
    m_style.resize(m_headerEnd);
    m_markLen.resize(m_headerEnd);
    for (auto it = m_wordRanges.begin(); it != m_wordRanges.end();) it = it.key() >= m_headerEnd ? m_wordRanges.erase(it) : std::next(it);
    m_fileStarts.erase(m_fileStarts.lowerBound(m_headerEnd), m_fileStarts.end());
    for (auto it = m_hunkActions.begin(); it != m_hunkActions.end();) it = it.key() >= m_headerEnd ? m_hunkActions.erase(it) : std::next(it);
    m_gapRows.clear();   // all in the body
    m_foldRows.clear();
    m_sectionRows.clear();
    m_functionRows.clear();
    m_renameRows.clear();
    m_bannerBlock = -1;
    m_splitRows.clear();
    m_movedOld.clear();
    m_movedNew.clear();
    m_editedOld.clear();
    m_editedNew.clear();
    m_images.clear();   // all in the body
    m_imageBlocks.clear();
    m_dragImage = -1;
    m_mdRows.clear();   // likewise
    m_mdRowInfo.clear();
    m_pictures.clear();
    const DiffResult diff = m_lastResult;
    appendDiff(diff);
    verticalScrollBar()->setValue(keep);
}

void DiffView::replaceDiff(const DiffResult &diff) {
    if (!m_hasResult) return;
    m_lastResult = diff;
    rerenderBody();
}

void DiffView::appendDiff(const DiffResult &diff) {
    const int keep = verticalScrollBar()->value();
    m_lastResult = diff;
    m_hasResult = true;
    m_splitWidth = m_sideBySide && m_mode == ShowDiff ? splitColumns() : 0;
    m_moves.clear();
    m_moveRows.clear();
    m_movedAt.clear();
    // The unchanged lines shown of a file stay while its diff is the same; those of files not in
    // this diff are kept for a while (another file selected, then this one again).
    for (const FileDiff &f : diff.files)
        if (auto it = m_expansions.find(f.id()); it != m_expansions.end() && it->diffLines != f.lines) m_expansions.erase(it);
    if (m_expansions.size() > 64) {
        QSet<QString> paths;
        for (const FileDiff &f : diff.files) paths.insert(f.id());
        m_expansions.removeIf([&paths](const auto &it) { return !paths.contains(it.key()); });
    }
    // Likewise folds.
    for (const FileDiff &f : diff.files)
        if (auto it = m_folds.find(f.id()); it != m_folds.end() && it->diffLines != f.lines) m_folds.erase(it);
    if (m_folds.size() > 256) {
        QSet<QString> paths;
        for (const FileDiff &f : diff.files) paths.insert(f.id());
        m_folds.removeIf([&paths](const auto &it) { return !paths.contains(it.key()); });
    }
    if (m_markMoved && m_mode == ShowDiff && m_wordMode == LineDiff) {
        m_moves = MovedLines::find(diff);
        m_moveRows.resize(m_moves.size());
        auto key = [](int file, int line) { return (quint64(quint32(file)) << 32) | quint32(line); };
        for (int k = 0; k < m_moves.size(); ++k) {
            const MovedBlock &mb = m_moves[k];
            QList<bool> sameOld(mb.oldLength, !mb.edited), sameNew(mb.newLength, !mb.edited);
            for (const auto &[o, n] : mb.same) sameOld[o] = sameNew[n] = true;
            for (int j = 0; j < mb.oldLength; ++j) m_movedAt.insert(key(mb.oldFile, mb.oldLine + j), {k, true, !sameOld[j]});
            for (int j = 0; j < mb.newLength; ++j) m_movedAt.insert(key(mb.newFile, mb.newLine + j), {k, false, !sameNew[j]});
        }
    }
    if (!diff.error.isEmpty()) addBodyLine(diff.error, ErrorStyle, {});
    findRenames(diff);
    if (!m_renames.isEmpty()) {
        m_bannerBlock = int(m_meta.size());
        addBodyLine(bannerText(), BannerStyle, {});
    }
    // A diff in sections: each one's heading before its first file (an empty one's, saying so,
    // before the next one's).
    int headed = -1;   // the last section whose heading is in
    auto headings = [&](int upTo) {
        for (int k = headed + 1; k <= upTo && k < diff.sections.size(); ++k) {
            m_sectionRows.insert(int(m_meta.size()), k);
            addBodyLine(sectionText(diff, k), SectionStyle, {});
        }
        headed = qMax(headed, upTo);
    };
    for (int fi = 0; fi < diff.files.size(); ++fi) {
        const FileDiff &f = diff.files[fi];
        m_curFile = fi;
        if (!diff.sections.isEmpty() && f.section > headed) headings(f.section);
        if (f.submodule >= 0 && f.submodule < diff.submodules.size() && diff.submodules[f.submodule].detailed) {
            const int start = int(m_meta.size());
            renderSubmodule(diff.submodules[f.submodule]);
            if (m_fileStarts.contains(start)) {
                m_fileStarts[start].path = f.id();
                m_fileStarts[start].actions = fileActionsFor(f);
                m_fileStarts[start].chips += sectionChips(f);
            }
        } else
            renderFile(f);
    }
    if (!diff.sections.isEmpty()) headings(int(diff.sections.size()) - 1);
    m_curFile = -1;
    m_movedAt.clear();
    flushBody();
    updateGutter();
    // The gutter's width may have changed the room for the columns.
    if (m_splitWidth > 0 && !m_splitRows.isEmpty() && splitColumns() != m_splitWidth) {
        rerenderBody();
        return;
    }
    if (m_splitRows.isEmpty()) m_splitWidth = 0;
    verticalScrollBar()->setValue(keep);
    updateExtraSelections();
    onScroll();
}

void DiffView::addBodyLine(const QString &text, quint8 style, const DiffLineInfo &meta, const QList<WordRange> &words,
                           int markLen) {
    const int block = int(m_meta.size());
    QList<WordRange> ranges = words;
    // Added lines' white space errors; not in rendered Markdown, where trailing spaces break lines.
    if (style == NewStyle && !m_mdRows.contains(block)) addWhitespaceErrors(text, markLen, 0, &ranges);
    if (!ranges.isEmpty()) m_wordRanges.insert(block, ranges);
    if (style == HunkStyle && m_curHunkActions) m_hunkActions.insert(block, m_curHunkActions);
    m_pending << visibleControls(text);
    m_meta.append(meta);
    if (m_curHunk >= 0 && m_meta.last().hunk < 0) m_meta.last().hunk = m_curHunk;
    m_style.append(style);
    m_markLen.append(quint8(markLen));
}

void DiffView::flushBody() {
    if (m_pending.isEmpty()) return;
    QTextCursor cur(document());
    cur.movePosition(QTextCursor::End);
    const bool empty = m_meta.size() == m_pending.size();   // nothing but the pending lines
    if (!empty) cur.insertBlock();
    cur.insertText(m_pending.join(QLatin1Char('\n')), plainFormat());
    m_pending.clear();
}

QList<QPair<int, int>> DiffView::pairSimilarLines(const QStringList &olds, const QStringList &news) {
    // Each old line goes with the most similar new line after the previous pair's (looking a few
    // lines ahead), if they are similar enough.
    QList<QPair<int, int>> pairs;
    int from = 0;
    for (int i = 0; i < olds.size() && from < news.size(); ++i) {
        double best = 0;
        int bestAt = -1;
        for (int k = from; k < qMin(int(news.size()), from + 8); ++k) {
            QList<WordRange> o, n;
            const double sim = changedWords(olds[i], news[k], 0, &o, &n);
            if (sim > best) {
                best = sim;
                bestAt = k;
            }
        }
        if (bestAt < 0 || best < 0.4) continue;
        pairs.append({i, bestAt});
        from = bestAt + 1;
    }
    return pairs;
}

double DiffView::changedWords(const QString &oldText, const QString &newText, int offset, QList<WordRange> *oldRanges,
                              QList<WordRange> *newRanges) {
    if (oldText.size() > 1000 || newText.size() > 1000) return 0;
    const QList<WordSeg> segs = DiffEngine::wordDiff(oldText, newText);
    int same = 0, op = offset, np = offset;
    QList<WordRange> o, nw;
    for (const WordSeg &s : segs) {
        const int len = int(s.text.size());
        switch (s.kind) {
        case WordSeg::Same:
            same += int(s.text.trimmed().size());
            op += len;
            np += len;
            break;
        case WordSeg::Removed:
            o.append({op, len, OldStyle});
            op += len;
            break;
        case WordSeg::Added:
            nw.append({np, len, NewStyle});
            np += len;
            break;
        }
    }
    const int total = int(oldText.trimmed().size() + newText.trimmed().size());
    if (total == 0) return 0;
    *oldRanges = o;
    *newRanges = nw;
    return 2.0 * same / total;
}

QList<QPair<QString, QString>> DiffView::wordSwaps(const QString &oldText, const QString &newText, int offset,
                                                   QList<WordRange> *oldRanges, QList<WordRange> *newRanges) {
    if (oldText.size() > 1000 || newText.size() > 1000 || oldText == newText) return {};
    const QList<WordSeg> segs = DiffEngine::wordDiff(oldText, newText);
    QList<QPair<QString, QString>> out;
    QList<WordRange> o, nw;
    int op = offset, np = offset;
    for (int i = 0; i < segs.size(); ++i) {
        const WordSeg &s = segs[i];
        if (s.kind == WordSeg::Same) {
            op += int(s.text.size());
            np += int(s.text.size());
            continue;
        }
        // A word replaced: removed and added next to each other, both identifiers.
        if (i + 1 >= segs.size() || segs[i + 1].kind == WordSeg::Same) return {};
        const QString &from = s.kind == WordSeg::Removed ? s.text : segs[i + 1].text;
        const QString &to = s.kind == WordSeg::Removed ? segs[i + 1].text : s.text;
        if (!isIdentifier(from) || !isIdentifier(to)) return {};
        o.append({op, int(from.size()), RenameStyle});
        nw.append({np, int(to.size()), RenameStyle});
        op += int(from.size());
        np += int(to.size());
        out.append({from, to});
        ++i;
    }
    if (oldRanges) *oldRanges = o;
    if (newRanges) *newRanges = nw;
    return out;
}

// ---- Symbol renames ---------------------------------------------------------------------------

namespace {
quint64 foldKey(int file, int line) { return (quint64(quint32(file)) << 32) | quint32(line); }
QFont buttonFont();   // below
} // namespace

bool DiffView::foldRenames() const { return Settings::instance().foldRenames; }

void DiffView::setFoldRenames(bool on) {
    if (Settings::instance().foldRenames == on) return;
    Settings::instance().foldRenames = on;
    rerenderBody();
}

void DiffView::findRenames(const DiffResult &diff) {
    m_renames.clear();
    m_renameFolds.clear();
    if (m_mode != ShowDiff || m_wordMode != LineDiff) return;
    struct Pair {
        int file, del, add;   // indices in FileDiff::lines
        QList<QPair<QString, QString>> swaps;
    };
    QList<Pair> pairs;
    QHash<QPair<QString, QString>, int> counts;   // swap -> pairs it is in
    for (int fi = 0; fi < diff.files.size(); ++fi) {
        const FileDiff &f = diff.files[fi];
        // Symbols are code's: a word swapped in text (or a file of no known language) is a change.
        if (f.numParents > 1 || f.binary || f.submodule >= 0 || !f.title.isEmpty() || (f.markdown && markdownRendered()) ||
            !Syntax::languageFor(f.path()))
            continue;
        QScopedValueRollback file(m_curFile, fi);   // for movedLine()
        QList<int> dels, adds;   // a run of removed lines and the added ones after them
        auto flush = [&] {
            // Moved lines are not renamed ones. A run of as many added lines as removed ones is
            // paired in order, others as their similar lines are.
            QStringList olds, news;
            for (int i : std::as_const(dels)) olds << (movedLine(i) >= 0 ? QString() : f.lines[i].mid(1));
            for (int i : std::as_const(adds)) news << (movedLine(i) >= 0 ? QString() : f.lines[i].mid(1));
            QList<QPair<int, int>> paired;
            if (dels.size() == adds.size())
                for (int i = 0; i < dels.size(); ++i) paired.append({i, i});
            else if (!dels.isEmpty() && !adds.isEmpty())
                paired = pairSimilarLines(olds, news);
            for (const auto &[i, k] : std::as_const(paired)) {
                const QList<QPair<QString, QString>> swaps = wordSwaps(olds[i], news[k]);
                if (swaps.isEmpty()) continue;
                QSet<QPair<QString, QString>> seen;
                for (const auto &sw : swaps)
                    if (!seen.contains(sw)) {
                        seen.insert(sw);
                        ++counts[sw];
                    }
                pairs.append({fi, dels[i], adds[k], swaps});
            }
            dels.clear();
            adds.clear();
        };
        bool inHunks = false;
        for (int li = 0; li < f.lines.size(); ++li) {
            const QString &line = f.lines[li];
            if (line.startsWith(QLatin1String("@@"))) {
                flush();
                inHunks = true;
                continue;
            }
            if (!inHunks) continue;
            const QChar kind = line.isEmpty() ? QLatin1Char(' ') : line[0];
            if (kind == QLatin1Char('-')) {
                if (!adds.isEmpty()) flush();
                dels << li;
            } else if (kind == QLatin1Char('+')) {
                adds << li;
            } else {
                flush();
            }
        }
        flush();
    }
    // The swaps on enough lines; then only the pairs all of whose swaps are among them count, which
    // may leave some swaps on too few lines.
    QSet<QPair<QString, QString>> accepted;
    for (auto it = counts.cbegin(); it != counts.cend(); ++it)
        if (it.value() >= kMinRenameLines) accepted.insert(it.key());
    QHash<QPair<QString, QString>, int> folded;
    for (;;) {
        folded.clear();
        for (const Pair &p : std::as_const(pairs)) {
            bool all = true;
            for (const auto &sw : p.swaps) all = all && accepted.contains(sw);
            if (!all) continue;
            QSet<QPair<QString, QString>> seen;
            for (const auto &sw : p.swaps)
                if (!seen.contains(sw)) {
                    seen.insert(sw);
                    ++folded[sw];
                }
        }
        QSet<QPair<QString, QString>> next;
        for (const auto &sw : std::as_const(accepted))
            if (folded.value(sw) >= kMinRenameLines) next.insert(sw);
        if (next == accepted) break;
        accepted = next;
    }
    if (accepted.isEmpty()) return;
    for (const Pair &p : std::as_const(pairs)) {
        bool all = true;
        for (const auto &sw : p.swaps) all = all && accepted.contains(sw);
        if (all) m_renameFolds.insert(foldKey(p.file, p.add), p.del);
    }
    for (const auto &sw : std::as_const(accepted)) m_renames.append({sw.first, sw.second, folded.value(sw)});
    std::sort(m_renames.begin(), m_renames.end(), [](const Rename &a, const Rename &b) {
        return a.lines != b.lines ? a.lines > b.lines : a.from < b.from;
    });
}

QList<QPair<int, int>> DiffView::foldsIn(const QList<int> &dels, const QList<int> &adds) const {
    QList<QPair<int, int>> out;
    if (m_renameFolds.isEmpty() || !foldRenames() || dels.isEmpty() || adds.isEmpty()) return out;
    int from = 0;   // in dels: after the last fold's
    for (int k = 0; k < adds.size(); ++k) {
        const auto it = m_renameFolds.constFind(foldKey(m_curFile, adds[k]));
        if (it == m_renameFolds.cend()) continue;
        for (int i = from; i < dels.size(); ++i)
            if (dels[i] == it.value()) {
                out.append({i, k});
                from = i + 1;
                break;
            }
    }
    return out;
}

void DiffView::addRenameRow(const QString &oldText, const QString &newText, const DiffLineInfo &meta) {
    QList<WordRange> words;
    wordSwaps(oldText, newText, 1, nullptr, &words);
    m_renameRows.insert(int(m_meta.size()), oldText);
    addBodyLine(QLatin1Char('~') + newText, RenameStyle, meta, words, 1);
}

QList<QPair<QString, int>> DiffView::renames() const {
    QList<QPair<QString, int>> out;
    for (const Rename &r : m_renames) out.append({QStringLiteral("%1 → %2").arg(r.from, r.to), r.lines});
    return out;
}

QString DiffView::bannerText() const {
    QStringList parts;
    constexpr int kShown = 3;
    for (int i = 0; i < m_renames.size() && i < kShown; ++i)
        parts << tr("%1 → %2 on %n lines", nullptr, m_renames[i].lines).arg(m_renames[i].from, m_renames[i].to);
    if (m_renames.size() > kShown) parts << tr("%n more", nullptr, int(m_renames.size()) - kShown);
    const QString list = parts.join(QStringLiteral(" · "));
    return foldRenames() ? tr("Renamed: %1, folded").arg(list) : tr("Renamed: %1").arg(list);
}

std::optional<DiffView::Button> DiffView::bannerButton() const {
    if (m_bannerBlock < 0) return std::nullopt;
    const QTextBlock b = document()->findBlockByNumber(m_bannerBlock);
    if (!b.isValid() || !b.isVisible()) return std::nullopt;
    const QRectF r = blockBoundingGeometry(b).translated(contentOffset());
    if (r.bottom() < 0 || r.top() > viewport()->height()) return std::nullopt;
    const QString label = foldRenames() ? tr("Show as changes") : tr("Fold renames");
    const QFontMetricsF fm(buttonFont(), viewport());
    const double w = fm.horizontalAdvance(label) + 16, h = qMin(r.height() - 2, fm.height() + 6);
    const double right = viewport()->width() - 10;
    return Button{QRectF(right - w, r.center().y() - h / 2, w, h), QString(), -1, FoldRenamesButton, label};
}

QRectF DiffView::foldRenamesButton() const {
    const auto b = bannerButton();
    return b ? b->rect : QRectF();
}

QColor DiffView::renameColor() {
    // Amber: apart from the removed red, the added green and the moved purple and teal.
    return Settings::darkTheme() ? QColor(0xe3, 0xb3, 0x41) : QColor(0xa0, 0x62, 0x00);
}

QColor DiffView::renameBg() {
    return Settings::mix(Settings::instance().bgColor, renameColor(), Settings::darkTheme() ? 0.1 : 0.07);
}

QColor DiffView::renameWordBg() {
    return Settings::mix(Settings::instance().bgColor, renameColor(), Settings::darkTheme() ? 0.3 : 0.24);
}

QList<DiffView::FileHeader::Chip> DiffView::chipsOf(const FileDiff &f) {
    if (f.numParents > 1 || !f.title.isEmpty()) return {};
    QString oldMode, newMode, newFileMode, similarity;
    for (const QString &l : f.lines) {
        if (l.startsWith(QLatin1String("@@"))) break;
        if (l.startsWith(QLatin1String("old mode "))) oldMode = l.mid(9);
        else if (l.startsWith(QLatin1String("new mode "))) newMode = l.mid(9);
        else if (l.startsWith(QLatin1String("new file mode "))) newFileMode = l.mid(14);
        else if (l.startsWith(QLatin1String("similarity index "))) similarity = l.mid(17);
    }
    auto kind = [](const QString &mode) {
        return mode == QLatin1String("100755")   ? tr("executable")
               : mode == QLatin1String("120000") ? tr("symlink")
               : mode == QLatin1String("160000") ? tr("submodule")
               : mode == QLatin1String("100644") ? tr("file")
                                                 : mode;
    };
    QList<FileHeader::Chip> chips;
    if (!similarity.isEmpty() && (f.status == QLatin1Char('R') || f.status == QLatin1Char('C'))) {
        const bool renamed = f.status == QLatin1Char('R');
        const bool same = similarity == QLatin1String("100%");
        QString tip = renamed ? (same ? tr("Renamed from %1, unchanged") : tr("Renamed from %1, %2 similar"))
                              : (same ? tr("A copy of %1, unchanged") : tr("A copy of %1, %2 similar"));
        tip = same ? tip.arg(f.oldPath) : tip.arg(f.oldPath, similarity);
        chips.append({(renamed ? tr("renamed %1") : tr("copied %1")).arg(similarity), tip});
    }
    if (!oldMode.isEmpty() && !newMode.isEmpty()) {
        const QString modes = QStringLiteral("%1 → %2").arg(oldMode, newMode);
        if (oldMode == QLatin1String("100644") && newMode == QLatin1String("100755"))
            chips.append({QStringLiteral("+x"), tr("Made executable (mode %1)").arg(modes)});
        else if (oldMode == QLatin1String("100755") && newMode == QLatin1String("100644"))
            chips.append({QStringLiteral("−x"), tr("No longer executable (mode %1)").arg(modes)});
        else
            chips.append({QStringLiteral("%1 → %2").arg(kind(oldMode), kind(newMode)), tr("Mode %1").arg(modes)});
    }
    if (newFileMode == QLatin1String("100755") || newFileMode == QLatin1String("120000"))
        chips.append({kind(newFileMode), tr("A new file, mode %1").arg(newFileMode)});
    return chips;
}

void DiffView::addFileMetaLines(const FileDiff &f, const DiffLineInfo &fileMeta) {
    const bool twoWay = f.numParents <= 1 && f.title.isEmpty();
    bool shown = false, hunks = false;
    for (const QString &line : f.lines) {
        if (line.startsWith(QLatin1String("@@"))) {
            hunks = true;
            break;
        }
        if (line.startsWith(QLatin1String("diff --")) || line.startsWith(QLatin1String("--- ")) ||
            line.startsWith(QLatin1String("+++ ")))
            continue;
        if (f.image && line.startsWith(QLatin1String("Binary files "))) continue;   // the images show it
        if (twoWay && shownOnHeaderBar(line)) continue;
        addBodyLine(line, MetaStyle, fileMeta);
        shown = true;
    }
    // A rename or a mode change only.
    if (!hunks && !shown && !f.image && twoWay && !chipsOf(f).isEmpty())
        addBodyLine(tr("No changes to the content"), MetaStyle, fileMeta);
}

QString DiffView::chipTipAt(const QPointF &pos) const {
    auto tipIn = [&](const QRectF &bar, const FileHeader &h) {
        const HeaderLayout l = headerLayout(bar, h);
        for (int i = 0; i < l.chips.size() && i < h.chips.size(); ++i)
            if (l.chips[i].contains(pos)) return h.chips[i].tip;
        if (l.function.contains(pos)) return h.function;
        return QString();
    };
    FileHeader sh;
    const QRectF sticky = stickyHeader(&sh);
    if (!sticky.isNull() && sticky.contains(pos)) return tipIn(sticky, sh);
    const QPointF offset = contentOffset();
    for (QTextBlock b = firstVisibleBlock(); b.isValid(); b = b.next()) {
        const QRectF r = blockBoundingGeometry(b).translated(offset);
        if (r.top() > viewport()->height()) break;
        if (auto fs = m_fileStarts.constFind(b.blockNumber()); fs != m_fileStarts.cend()) {
            const QRectF bar(0, r.top(), viewport()->width(), r.height());
            if (bar.contains(pos)) return tipIn(bar, fs.value());
        }
    }
    return {};
}

QStringList DiffView::headerChips(const QString &path) const {
    QStringList out;
    for (const FileHeader &h : m_fileStarts)
        if (h.path == path)
            for (const FileHeader::Chip &c : h.chips) out << c.text;
    return out;
}

QRectF DiffView::headerChip(const QString &path, int i) const {
    FileHeader sh;
    const QRectF sticky = stickyHeader(&sh);
    if (!sticky.isNull() && sh.path == path) return headerLayout(sticky, sh).chips.value(i);
    const QPointF offset = contentOffset();
    for (QTextBlock b = firstVisibleBlock(); b.isValid(); b = b.next()) {
        const QRectF r = blockBoundingGeometry(b).translated(offset);
        if (r.top() > viewport()->height()) break;
        if (auto fs = m_fileStarts.constFind(b.blockNumber()); fs != m_fileStarts.cend() && fs->path == path)
            return headerLayout(QRectF(0, r.top(), viewport()->width(), r.height()), fs.value()).chips.value(i);
    }
    return {};
}

void DiffView::renderSplitFile(const FileDiff &f, const DiffLineInfo &fileMeta) {
    const QString path = f.id();
    const QList<Gap> gaps = gapsOf(f, expansionFor(f));
    bool inHunks = false;
    int oldNo = 0, newNo = 0;
    QList<SideLine> dels, adds;
    // A change: similar lines side by side; the lines between them side by side as they come.
    // Removed lines [d0, d1) and added lines [a0, a1) of a run.
    auto emitRows = [&](int d0, int d1, int a0, int a1) {
        // Moved lines are not paired with the lines around them.
        QStringList olds, news;
        for (int i = d0; i < d1; ++i) olds << (movedLine(dels[i].index) >= 0 ? QString() : dels[i].text);
        for (int k = a0; k < a1; ++k) news << (movedLine(adds[k].index) >= 0 ? QString() : adds[k].text);
        QList<QPair<int, int>> pairs = pairSimilarLines(olds, news);
        pairs.append({d1 - d0, a1 - a0});   // the end
        int di = d0, ai = a0;
        for (const auto &[pi, pk] : std::as_const(pairs)) {
            const int i = pi + d0, k = pk + a0;
            while (di < i || ai < k) {
                addSplitRows(path, di < i ? dels[di] : SideLine(), ai < k ? adds[ai] : SideLine());
                if (di < i) ++di;
                if (ai < k) ++ai;
            }
            if (i < d1 && k < a1) addSplitRows(path, dels[i], adds[k]);
            di = i + 1;
            ai = k + 1;
        }
    };
    auto flush = [&] {
        // Folded renames: a row of their own, tinted as one, the lines between them around it.
        QList<int> delIndex, addIndex;
        for (const SideLine &l : std::as_const(dels)) delIndex << l.index;
        for (const SideLine &l : std::as_const(adds)) addIndex << l.index;
        int di = 0, ai = 0;
        for (const auto &[i, k] : foldsIn(delIndex, addIndex)) {
            emitRows(di, i, ai, k);
            SideLine left = dels[i], right = adds[k];
            left.kind = right.kind = QLatin1Char('~');
            addSplitRows(path, left, right);
            di = i + 1;
            ai = k + 1;
        }
        emitRows(di, int(dels.size()), ai, int(adds.size()));
        dels.clear();
        adds.clear();
    };
    bool imagePending = f.image;
    auto placeImage = [&] {
        if (imagePending) addImageBlock(f, fileMeta);
        imagePending = false;
    };
    addFileMetaLines(f, fileMeta);
    for (int li = 0; li < f.lines.size(); ++li) {
        const QString &line = f.lines[li];
        if (!inHunks) {
            if (!line.startsWith(QLatin1String("@@"))) continue;   // addFileMetaLines()
            placeImage();
            inHunks = true;
        }
        if (line.startsWith(QLatin1String("@@"))) {
            flush();
            ++m_curHunk;
            auto m = hunkRe().match(line);
            if (m.hasMatch()) {
                oldNo = m.captured(1).toInt();
                newNo = m.captured(2).toInt();
            }
            const auto onHunk = renderGap(f, gaps, m_curHunk, fileMeta);
            addBodyLine(line, HunkStyle, fileMeta);
            if (onHunk) m_gapRows.insert(int(m_meta.size()) - 1, *onHunk);
            if (offersWholeFunction(f, gaps, m_curHunk, li)) m_functionRows.insert(int(m_meta.size()) - 1, m_curHunk);
            continue;
        }
        if (line.startsWith(QLatin1Char('\\'))) {
            flush();
            addBodyLine(line, MetaStyle, fileMeta);
            continue;
        }
        const QChar kind = line.isEmpty() ? QLatin1Char(' ') : line[0];
        const QString text = expandTabs(line.mid(1));
        if (kind == QLatin1Char('-')) {
            if (!adds.isEmpty()) flush();
            dels.append({kind, text, oldNo++, li});
        } else if (kind == QLatin1Char('+')) {
            adds.append({kind, text, newNo++, li});
        } else {
            flush();
            addSplitRows(path, {kind, text, oldNo++, li}, {kind, text, newNo++, li});
        }
    }
    flush();
    renderGap(f, gaps, int(gaps.size()) - 1, fileMeta);   // after the last hunk
    placeImage();
}

void DiffView::addSplitRows(const QString &path, const SideLine &left, const SideLine &right) {
    const int w = m_splitWidth;
    const bool leftMoved = left.kind == QLatin1Char('-') && movedLine(left.index) >= 0;
    const bool rightMoved = right.kind == QLatin1Char('+') && movedLine(right.index) >= 0;
    QList<WordRange> lw, rw;
    if (left.kind == QLatin1Char('-') && right.kind == QLatin1Char('+') && !leftMoved && !rightMoved &&
        changedWords(left.text, right.text, 0, &lw, &rw) < 0.4) {
        lw.clear();
        rw.clear();
    }
    const bool rename = left.kind == QLatin1Char('~') && right.kind == QLatin1Char('~');
    if (rename) {
        wordSwaps(left.text, right.text, 0, &lw, &rw);
        m_renameRows.insert(int(m_meta.size()), left.text);
    }
    QList<WordRange> rightErrors;
    if (right.kind == QLatin1Char('+')) addWhitespaceErrors(right.text, 0, 0, &rightErrors);
    auto chunks = [w](const SideLine &l) {
        QStringList out;
        if (!l.kind.isNull())
            for (int i = 0; i < l.text.size(); i += w) out << l.text.mid(i, w);
        if (out.isEmpty()) out << QString();
        return out;
    };
    const QStringList lc = chunks(left), rc = chunks(right);
    const int rows = int(qMax(lc.size(), rc.size()));
    for (int r = 0; r < rows; ++r) {
        const QString text = lc.value(r).leftJustified(w, QLatin1Char(' ')) + QString(kSplitMiddle, QLatin1Char(' ')) + rc.value(r);
        // Word ranges of this piece of each side.
        QList<WordRange> ranges;
        auto clip = [&](const QList<WordRange> &list, int shift, quint8 kind) {
            for (const WordRange &wr : list) {
                const int s = qMax(wr.start, r * w), e = qMin(wr.start + wr.len, (r + 1) * w);
                if (e > s) ranges.append({s - r * w + shift, e - s, kind});
            }
        };
        clip(lw, 0, rename ? RenameStyle : OldStyle);
        clip(rw, w + kSplitMiddle, rename ? RenameStyle : NewStyle);
        clip(rightErrors, w + kSplitMiddle, ErrorStyle);
        DiffLineInfo meta;
        meta.path = path;
        meta.kind = left.kind == QLatin1Char('-') ? QLatin1Char('-') : right.kind == QLatin1Char('+') ? QLatin1Char('+') : QLatin1Char(' ');
        if (r == 0) {
            meta.oldLine = left.kind.isNull() ? 0 : left.line;
            meta.newLine = right.kind.isNull() ? 0 : right.line;
        }
        m_splitRows.insert(int(m_meta.size()), {left.kind, right.kind});
        if (leftMoved) noteMoved(left.index, int(m_meta.size()));
        if (rightMoved) noteMoved(right.index, int(m_meta.size()));
        addBodyLine(text, SplitStyle, meta, ranges, 0);
    }
}

void DiffView::renderFile(const FileDiff &f) {
    const int n = qMax(1, f.numParents);
    FileHeader header;
    header.path = f.id();
    header.title = f.status == QLatin1Char('R') || f.status == QLatin1Char('C')
                       ? QStringLiteral("%1 → %2").arg(f.oldPath, f.newPath)
                       : f.path();
    if (!f.title.isEmpty()) {
        header.title = f.title;
        header.plainTitle = true;
    }
    header.status = f.status;
    header.binary = f.binary;
    header.markdown = f.markdown && n == 1;
    header.actions = fileActionsFor(f);
    header.chips = chipsOf(f) + sectionChips(f);
    f.countChanges(&header.added, &header.removed);
    header.foldable = foldable(f);
    header.folded = header.foldable && foldedNow(f);
    m_fileStarts.insert(int(m_meta.size()), header);
    DiffLineInfo fileMeta;
    fileMeta.path = f.id();
    addBodyLine(header.title, FileSepStyle, fileMeta);
    if (header.folded) {
        m_foldRows.insert(int(m_meta.size()), f.id());
        addBodyLine(foldRowText(f), FoldStyle, fileMeta);
        return;
    }
    // Body lines are tagged with their hunk (counted from 0 at the first "@@").
    m_curHunk = -1;
    m_curHunkActions = hunkActionsFor(f);
    struct EndFile {
        DiffView *v;
        ~EndFile() {
            v->m_curHunk = -1;
            v->m_curHunkActions = 0;
        }
    } endFile{this};
    // Rendered Markdown is shown unified, also among side-by-side files.
    if (header.markdown && markdownRendered() && renderMarkdownFile(f, fileMeta)) return;
    if (m_splitWidth > 0 && n == 1) {
        renderSplitFile(f, fileMeta);
        return;
    }

    addFileMetaLines(f, fileMeta);
    bool inHunks = false;
    int oldNo = 0, newNo = 0;
    QStringList dels, adds;
    const QList<Gap> gaps = gapsOf(f, expansionFor(f));   // none for combined diffs
    const bool words = m_wordMode != LineDiff && n == 1 && m_mode == ShowDiff;
    // Line diff: a run of removed lines followed by added ones is emitted together, so that each
    // removed line and the added line paired with it can show which words changed.
    const bool pairLines = m_wordMode == LineDiff && n == 1 && m_mode == ShowDiff;
    struct RunLine {
        QString text;
        DiffLineInfo meta;
        int index;   // in f.lines
    };
    QList<RunLine> lineDels, lineAdds;
    // Removed lines [d0, d1) of the run, then added lines [a0, a1).
    auto emitLines = [&](int d0, int d1, int a0, int a1) {
        QList<QList<WordRange>> delWords(d1 - d0), addWords(a1 - a0);
        // Moved lines are not paired with the lines around them: they show no changed words.
        QStringList olds, news;
        for (int i = d0; i < d1; ++i) olds << (movedLine(lineDels[i].index) >= 0 ? QString() : lineDels[i].text.mid(1));
        for (int k = a0; k < a1; ++k) news << (movedLine(lineAdds[k].index) >= 0 ? QString() : lineAdds[k].text.mid(1));
        for (const auto &[i, k] : pairSimilarLines(olds, news))
            changedWords(olds[i], news[k], 1, &delWords[i], &addWords[k]);
        for (int i = d0; i < d1; ++i) {
            noteMoved(lineDels[i].index, int(m_meta.size()));
            addBodyLine(lineDels[i].text, OldStyle, lineDels[i].meta, delWords[i - d0], 1);
        }
        for (int k = a0; k < a1; ++k) {
            noteMoved(lineAdds[k].index, int(m_meta.size()));
            addBodyLine(lineAdds[k].text, NewStyle, lineAdds[k].meta, addWords[k - a0], 1);
        }
    };
    auto flushLines = [&] {
        // Folded renames: one row each where the added line is, the lines between them around it.
        QList<int> delIndex, addIndex;
        for (const RunLine &l : std::as_const(lineDels)) delIndex << l.index;
        for (const RunLine &l : std::as_const(lineAdds)) addIndex << l.index;
        int di = 0, ai = 0;
        for (const auto &[i, k] : foldsIn(delIndex, addIndex)) {
            emitLines(di, i, ai, k);
            DiffLineInfo meta = lineAdds[k].meta;
            meta.kind = QLatin1Char(' ');   // both lines'
            meta.oldLine = lineDels[i].meta.oldLine;
            addRenameRow(lineDels[i].text.mid(1), lineAdds[k].text.mid(1), meta);
            di = i + 1;
            ai = k + 1;
        }
        emitLines(di, int(lineDels.size()), ai, int(lineAdds.size()));
        lineDels.clear();
        lineAdds.clear();
    };
    auto flushRun = [&] {
        if (dels.isEmpty() && adds.isEmpty()) return;
        renderWordRun(dels, adds, f.id(), oldNo, newNo);
        dels.clear();
        adds.clear();
    };

    // An image comparison goes after the lines about the file ("index", modes), before its hunks.
    bool imagePending = f.image && n == 1;
    auto placeImage = [&] {
        if (imagePending) addImageBlock(f, fileMeta);
        imagePending = false;
    };
    for (int li = 0; li < f.lines.size(); ++li) {
        const QString &line = f.lines[li];
        if (!inHunks) {
            if (!line.startsWith(QLatin1String("@@"))) continue;   // addFileMetaLines()
            placeImage();
            inHunks = true;
        }
        if (line.startsWith(QLatin1String("@@"))) {
            flushRun();
            flushLines();
            ++m_curHunk;
            auto m = hunkRe().match(line);
            if (m.hasMatch()) {
                oldNo = m.captured(1).toInt();
                newNo = m.captured(2).toInt();
            } else if (n > 1) {   // combined: "@@@ -a,b -c,d +e,f @@@", only the result's lines count
                static const QRegularExpression plus(QStringLiteral(" \\+(\\d+)(?:,\\d+)? @@"));
                auto pm = plus.match(line);
                if (pm.hasMatch()) newNo = pm.captured(1).toInt();
            }
            const auto onHunk = renderGap(f, gaps, m_curHunk, fileMeta);
            addBodyLine(line, HunkStyle, fileMeta);
            if (onHunk) m_gapRows.insert(int(m_meta.size()) - 1, *onHunk);
            if (offersWholeFunction(f, gaps, m_curHunk, li)) m_functionRows.insert(int(m_meta.size()) - 1, m_curHunk);
            continue;
        }
        if (line.startsWith(QLatin1Char('\\'))) {
            flushLines();
            addBodyLine(line, MetaStyle, fileMeta);
            continue;
        }
        const QString marks = line.left(n);
        const bool isDel = marks.contains(QLatin1Char('-'));
        const bool isAdd = marks.contains(QLatin1Char('+'));
        if (words && (isDel || isAdd)) {
            if (isAdd && !isDel) adds << line.mid(1);
            else dels << line.mid(1);
            continue;
        }
        flushRun();
        DiffLineInfo meta;
        meta.path = f.id();
        meta.kind = isDel ? QLatin1Char('-') : isAdd ? QLatin1Char('+') : QLatin1Char(' ');
        if (n == 1) {
            if (!isAdd) meta.oldLine = oldNo++;
            if (!isDel) meta.newLine = newNo++;
        } else if (!isDel) {
            meta.newLine = newNo++;
        }
        if (m_mode == ShowOld && isAdd && !isDel) continue;
        if (m_mode == ShowNew && isDel) continue;
        if (pairLines && (isDel || isAdd)) {
            if (isDel && !lineAdds.isEmpty()) flushLines();
            (isDel ? lineDels : lineAdds).append({line, meta, li});
            continue;
        }
        flushLines();
        const bool diff = m_mode == ShowDiff;
        QString text = diff ? line : line.mid(n);
        addBodyLine(text, isDel ? OldStyle : isAdd ? NewStyle : PlainStyle, meta, {}, diff ? n : 0);
    }
    flushRun();
    flushLines();
    renderGap(f, gaps, int(gaps.size()) - 1, fileMeta);   // after the last hunk
    placeImage();
}

// A submodule entry: what it moved from and to, the commits in between (as links that open the
// submodule in a tab) and links to show its files and to open it.
void DiffView::renderSubmodule(const SubmoduleChange &s) {
    FileHeader header;
    header.path = header.title = s.path;
    header.status = s.status;
    header.submodule = true;
    header.added = int(s.added.size()) + s.moreAdded;
    header.removed = int(s.removed.size()) + s.moreRemoved;
    m_fileStarts.insert(int(m_meta.size()), header);
    DiffLineInfo meta;
    meta.path = s.path;
    addBodyLine(s.path, FileSepStyle, meta);
    flushBody();

    const QTextCharFormat plain = plainFormat();
    const QString path = QString::fromLatin1(QUrl::toPercentEncoding(s.path));
    const bool available = !s.repoPath.isEmpty();
    auto commitLink = [&](QTextCursor &cur, const Oid &id) {
        if (available) appendLinkTo(cur, id.shortHex(), QStringLiteral("subcommit:%1:%2").arg(id.hex(), path));
        else cur.insertText(id.shortHex(), plain);
    };
    auto line = [&] {
        appendLine(QString(), plain, meta);
        QTextCursor cur(document());
        cur.movePosition(QTextCursor::End);
        return cur;
    };

    QTextCursor cur = line();
    cur.insertText(tr("Submodule %1 ").arg(s.path), plain);
    if (s.oldId.isNull() && !s.newId.isNull()) {
        cur.insertText(tr("added at "), plain);
        commitLink(cur, s.newId);
    } else if (s.newId.isNull() && !s.oldId.isNull()) {
        cur.insertText(tr("removed (was at "), plain);
        commitLink(cur, s.oldId);
        cur.insertText(QStringLiteral(")"), plain);
    } else {
        commitLink(cur, s.oldId);
        cur.insertText(s.removed.isEmpty() ? QStringLiteral("..") : QStringLiteral("..."), plain);
        commitLink(cur, s.newId);
        if (s.newIsWorkdir) cur.insertText(tr(" + work tree"), plain);
        if (!s.removed.isEmpty()) cur.insertText(tr(" (rewind)"), plain);
    }
    if (available) {
        cur.insertText(QStringLiteral("   "), plain);
        appendLinkTo(cur, tr("[open in tab]"), QStringLiteral("subcommit::") + path);
    }

    auto commits = [&](const QList<CommitLink> &list, int more, const QString &mark) {
        for (const CommitLink &c : list) {
            QTextCursor l = line();
            l.insertText(QStringLiteral("  %1 ").arg(mark), plain);
            commitLink(l, c.first);
            l.insertText(QLatin1Char(' ') + c.second, plain);
        }
        if (more > 0) line().insertText(tr("  %1 ... and %n more", nullptr, more).arg(mark), plain);
    };
    commits(s.added, s.moreAdded, QStringLiteral(">"));
    commits(s.removed, s.moreRemoved, QStringLiteral("<"));
    for (const QString &note : s.notes) line().insertText(QStringLiteral("  (%1)").arg(note), plain);
}

void DiffView::renderWordRun(const QStringList &dels, const QStringList &adds, const QString &path, int &oldNo,
                             int &newNo) {
    const QList<WordSeg> segs = DiffEngine::wordDiff(dels.join(QLatin1Char('\n')), adds.join(QLatin1Char('\n')));
    QString text = QStringLiteral(" ");
    QList<WordRange> ranges;
    auto emitLine = [&] {
        DiffLineInfo meta;
        meta.path = path;
        if (adds.isEmpty()) {
            meta.kind = QLatin1Char('-');
            meta.oldLine = oldNo;
        } else {
            meta.kind = QLatin1Char('+');
            meta.newLine = newNo++;
        }
        addBodyLine(text, PlainStyle, meta, ranges);
        text = QStringLiteral(" ");
        ranges.clear();
    };
    auto append = [&](const QString &t, quint8 kind) {
        if (t.isEmpty()) return;
        if (kind != PlainStyle) ranges.append({int(text.size()), int(t.size()), kind});
        text += t;
    };
    bool pendingContent = false;
    for (const WordSeg &s : segs) {
        if (s.kind == WordSeg::Removed) {
            QString t = s.text;
            t.replace(QLatin1Char('\n'), QLatin1Char(' '));
            if (m_wordMode == MarkupWords) t = QStringLiteral("[-") + t + QStringLiteral("-]");
            append(t, OldStyle);
            pendingContent = true;
            continue;
        }
        const QStringList parts = s.text.split(QLatin1Char('\n'));
        for (int i = 0; i < parts.size(); ++i) {
            if (i > 0) {
                emitLine();
                pendingContent = false;
            }
            if (parts[i].isEmpty()) continue;
            QString t = parts[i];
            if (s.kind == WordSeg::Added && m_wordMode == MarkupWords) t = QStringLiteral("{+") + t + QStringLiteral("+}");
            append(t, s.kind == WordSeg::Added ? NewStyle : PlainStyle);
            pendingContent = true;
        }
    }
    if (pendingContent || !adds.isEmpty()) emitLine();
    oldNo += int(dels.size());
}

void DiffView::showFileContents(const QString &path, const QString &text, const QHash<QString, QByteArray> &pictures) {
    clearAll();
    m_contents = Contents{path, text, pictures};
    DiffLineInfo meta;
    meta.path = path;
    FileHeader header;
    header.path = header.title = path;
    header.markdown = DiffEngine::isMarkdownPath(path) && text.size() <= DiffEngine::kMaxMarkdownBytes;
    m_fileStarts.insert(0, header);
    addBodyLine(path, FileSepStyle, meta);
    QStringList lines = text.split(QLatin1Char('\n'));
    if (!lines.isEmpty() && lines.last().isEmpty()) lines.removeLast();
    const bool render = header.markdown && markdownRendered();
    const QList<Markdown::Line> rendered = render ? Markdown::render(lines, {}, [&](const QString &source) {
        const QString p = DiffEngine::resolveMarkdownLink(path, source);
        return !p.isEmpty() && pictures.contains(p);
    }) : QList<Markdown::Line>();
    int no = 1;
    for (int i = 0; i < lines.size(); ++i) {
        DiffLineInfo m;
        m.path = path;
        m.kind = QLatin1Char(' ');
        m.oldLine = m.newLine = no++;
        if (render) addMarkdownRow(QString(), rendered[i], false, path, PlainStyle, m, {}, pictures);
        else addBodyLine(lines[i], PlainStyle, m);
    }
    m_singleNumberColumn = true;
    flushBody();
    updateGutter();
    updateExtraSelections();
    scrollToTop();
}

// ---- Rendered Markdown ------------------------------------------------------------------------

namespace {

QStringList markdownLines(const QByteArray &data) {
    QStringList lines = QString::fromUtf8(data).split(QLatin1Char('\n'));
    if (!lines.isEmpty() && lines.last().isEmpty()) lines.removeLast();
    return lines;
}

const QRegularExpression &hunkRangeRe() {
    static const QRegularExpression re(QStringLiteral("^@@ -(\\d+)(?:,(\\d+))? \\+(\\d+)(?:,(\\d+))? @@"));
    return re;
}

// The text of the heading nearest above line `index` (0-based) of rendered lines, if any.
QString headingAbove(const QList<Markdown::Line> &lines, int index) {
    for (int i = qMin(index, int(lines.size()) - 1); i >= 0; --i) {
        const Markdown::Line &l = lines[i];
        if (l.block != Markdown::Block::Heading) continue;
        QString t = l.text.mid(l.prefix);
        t.remove(QChar::ObjectReplacementCharacter);
        t = t.simplified();
        if (!t.isEmpty()) return t.size() > 60 ? t.left(59) + QChar(0x2026) : t;
    }
    return {};
}

constexpr QSize kMaxPicture(640, 240);   // pictures in rendered Markdown are shown at most this big

} // namespace

bool DiffView::markdownRendered() const { return Settings::instance().renderMarkdown; }

void DiffView::setMarkdownRendered(bool on) {
    Settings &st = Settings::instance();
    if (st.renderMarkdown == on) return;
    st.renderMarkdown = on;
    st.save();
    rerenderMarkdown();
}

void DiffView::rerenderMarkdown() {
    if (m_contents) {
        const Contents c = *m_contents;
        const int keep = verticalScrollBar()->value();
        showFileContents(c.path, c.text, c.pictures);
        verticalScrollBar()->setValue(keep);
    } else if (m_hasResult) {
        rerenderBody();
    }
}

bool DiffView::isRendered(const QString &path) const {
    for (auto it = m_mdRows.cbegin(); it != m_mdRows.cend(); ++it)
        if (it.key() < m_meta.size() && m_meta[it.key()].path == path) return true;
    return false;
}

QStringList DiffView::pictures() const {
    QStringList out;
    for (const Picture &p : m_pictures)
        if (p.natural.isValid() && p.error.isEmpty() && !out.contains(p.path)) out << p.path;
    return out;
}

QRectF DiffView::markdownModeButton(const QString &path, bool rendered) const {
    FileHeader h;
    const QRectF sticky = stickyHeader(&h);
    auto find = [&](const QList<Button> &list) {
        for (const Button &b : list)
            if (b.action == MarkdownModeButton && b.path == path && b.hunk == int(rendered)) return b.rect;
        return QRectF();
    };
    if (!sticky.isNull() && h.path == path) return find(headerButtons(sticky, h));
    for (const Button &b : visibleButtons())
        if (b.action == MarkdownModeButton && b.path == path && b.hunk == int(rendered) &&
            (sticky.isNull() || !sticky.intersects(b.rect)))
            return b.rect;
    return {};
}

bool DiffView::renderMarkdownFile(const FileDiff &f, const DiffLineInfo &fileMeta) {
    const bool hasOld = f.status != QLatin1Char('A') && f.status != QLatin1Char('?');
    const bool hasNew = f.status != QLatin1Char('D');
    const QStringList olds = hasOld ? markdownLines(f.oldContents) : QStringList();
    const QStringList news = hasNew ? markdownLines(f.newContents) : QStringList();
    // The lines of the diff must be the texts' (the work tree may have changed since the diff was
    // made); the ones shown are rendered.
    QSet<int> oldWanted, newWanted;
    {
        bool inHunks = false;
        int o = 0, nw = 0;
        for (const QString &line : f.lines) {
            if (line.startsWith(QLatin1String("@@"))) {
                const auto m = hunkRangeRe().match(line);
                if (!m.hasMatch()) return false;
                o = m.captured(1).toInt();
                nw = m.captured(3).toInt();
                inHunks = true;
                continue;
            }
            if (!inHunks || line.startsWith(QLatin1Char('\\'))) continue;
            const QChar kind = line.isEmpty() ? QLatin1Char(' ') : line[0];
            const QString text = line.mid(1);
            const bool inOld = o >= 1 && o <= olds.size(), inNew = nw >= 1 && nw <= news.size();
            if (kind == QLatin1Char('-')) {
                if (!inOld || olds[o - 1] != text) return false;
                oldWanted.insert(o++ - 1);
            } else if (kind == QLatin1Char('+')) {
                if (!inNew || news[nw - 1] != text) return false;
                newWanted.insert(nw++ - 1);
            } else {
                // Ignoring white space, a context line can be either version's.
                if (!((inNew && news[nw - 1] == text) || (inOld && olds[o - 1] == text))) return false;
                if (m_mode == ShowOld) {
                    if (!inOld) return false;
                    oldWanted.insert(o - 1);
                } else {
                    if (!inNew) return false;
                    newWanted.insert(nw - 1);
                }
                ++o;
                ++nw;
            }
        }
        if (!inHunks) return false;
    }
    // Unchanged lines shown between the hunks are rendered too (the version the view shows).
    const Expansion *expansion = expansionFor(f);
    const QList<Gap> gaps = gapsOf(f, expansion);
    if (expansion && expansion->loaded) {
        const bool old = m_mode == ShowOld;
        QSet<int> &wanted = old ? oldWanted : newWanted;
        for (const Gap &g : gaps)
            for (int i = 0; i < g.size; ++i) wanted.insert((old ? g.oldStart : g.newStart) + i - 1);
    }
    const QString path = f.id();   // the rows'; the links are relative to the file's own paths
    const QString oldMd = f.oldPath.isEmpty() ? f.path() : f.oldPath, newMd = f.newPath.isEmpty() ? f.path() : f.newPath;
    auto canShow = [](const QHash<QString, QByteArray> &pictures, const QString &mdPath) {
        return [&pictures, mdPath](const QString &source) {
            const QString p = DiffEngine::resolveMarkdownLink(mdPath, source);
            return !p.isEmpty() && pictures.contains(p);
        };
    };
    const QList<Markdown::Line> oldR = oldWanted.isEmpty() ? QList<Markdown::Line>()
                                                           : Markdown::render(olds, oldWanted, canShow(f.oldPictures, oldMd));
    const QList<Markdown::Line> newR = newWanted.isEmpty() ? QList<Markdown::Line>()
                                                           : Markdown::render(news, newWanted, canShow(f.newPictures, newMd));

    const bool diff = m_mode == ShowDiff;
    auto row = [&](const Markdown::Line &l, bool old, quint8 style, const DiffLineInfo &meta, const QList<WordRange> &words) {
        const QString prefix = diff ? QString(meta.kind) + QLatin1Char(' ') : QString();
        addMarkdownRow(prefix, l, old, old ? oldMd : newMd, style, meta, words, old ? f.oldPictures : f.newPictures);
    };
    // An unchanged line shown between hunks (see renderGap()), rendered.
    auto gapLine = [&](int oldLine, int newLine) {
        DiffLineInfo meta;
        meta.path = path;
        meta.kind = QLatin1Char(' ');
        meta.oldLine = oldLine;
        meta.newLine = newLine;
        const bool old = m_mode == ShowOld;
        const QList<Markdown::Line> &rendered = old ? oldR : newR;
        const int i = (old ? oldLine : newLine) - 1;
        if (i >= 0 && i < rendered.size()) row(rendered[i], old, PlainStyle, meta, {});
        else addContextLine(path, *expansion, oldLine, newLine);   // the text read for the diff is shorter
    };
    // A run of removed lines followed by added ones is emitted together, so that each removed
    // line and the added line paired with it show which words changed (in the rendered text).
    struct RunLine {
        const Markdown::Line *line;
        DiffLineInfo meta;
        int index;   // in f.lines
    };
    QList<RunLine> dels, adds;
    constexpr int kOffset = 2;   // the mark and a space
    auto flushLines = [&] {
        QList<QList<WordRange>> delWords(dels.size()), addWords(adds.size());
        QStringList olds2, news2;
        auto content = [](const RunLine &r) { return r.line->text.mid(r.line->prefix); };
        for (const RunLine &l : std::as_const(dels)) olds2 << (movedLine(l.index) >= 0 ? QString() : content(l));
        for (const RunLine &l : std::as_const(adds)) news2 << (movedLine(l.index) >= 0 ? QString() : content(l));
        for (const auto &[i, k] : pairSimilarLines(olds2, news2)) {
            changedWords(olds2[i], news2[k], 0, &delWords[i], &addWords[k]);
            for (WordRange &w : delWords[i]) w.start += kOffset + dels[i].line->prefix;
            for (WordRange &w : addWords[k]) w.start += kOffset + adds[k].line->prefix;
        }
        for (int i = 0; i < dels.size(); ++i) {
            noteMoved(dels[i].index, int(m_meta.size()));
            row(*dels[i].line, true, OldStyle, dels[i].meta, delWords[i]);
        }
        for (int i = 0; i < adds.size(); ++i) {
            noteMoved(adds[i].index, int(m_meta.size()));
            row(*adds[i].line, false, NewStyle, adds[i].meta, addWords[i]);
        }
        dels.clear();
        adds.clear();
    };
    // A hunk's bar: the heading of the section its first change is in, and the lines it covers.
    auto hunkLabel = [&](int li, const QRegularExpressionMatch &m) {
        const int oldStart = m.captured(1).toInt(), newStart = m.captured(3).toInt();
        const int oldCount = m.capturedLength(2) ? m.captured(2).toInt() : 1;
        const int newCount = m.capturedLength(4) ? m.captured(4).toInt() : 1;
        QString heading;
        int o = oldStart, nw = newStart;
        for (int k = li + 1; k < f.lines.size() && !f.lines[k].startsWith(QLatin1String("@@")); ++k) {
            const QString &line = f.lines[k];
            if (line.startsWith(QLatin1Char('\\'))) continue;
            const QChar kind = line.isEmpty() ? QLatin1Char(' ') : line[0];
            if (kind == QLatin1Char('-') && (m_mode != ShowNew || newR.isEmpty())) {
                heading = headingAbove(oldR, o - 1);
                break;
            }
            if (kind == QLatin1Char('+') && (m_mode != ShowOld || oldR.isEmpty())) {
                heading = headingAbove(newR, nw - 1);
                break;
            }
            if (kind != QLatin1Char('+')) ++o;
            if (kind != QLatin1Char('-')) ++nw;
        }
        const bool useOld = m_mode == ShowOld || newCount == 0;
        const int start = useOld ? oldStart : newStart, count = useOld ? oldCount : newCount;
        QString range = count <= 1 ? tr("line %1").arg(start) : tr("lines %1–%2").arg(start).arg(start + count - 1);
        if (useOld && m_mode != ShowOld) range = tr("removed: %1").arg(range);
        return QStringLiteral("@@ ") + (heading.isEmpty() ? range : heading + QStringLiteral("  ·  ") + range);
    };

    addFileMetaLines(f, fileMeta);
    bool inHunks = false;
    int oldNo = 0, newNo = 0;
    for (int li = 0; li < f.lines.size(); ++li) {
        const QString &line = f.lines[li];
        if (!inHunks) {
            if (!line.startsWith(QLatin1String("@@"))) continue;   // addFileMetaLines()
            inHunks = true;
        }
        if (line.startsWith(QLatin1String("@@"))) {
            flushLines();
            ++m_curHunk;
            const auto m = hunkRangeRe().match(line);
            oldNo = m.captured(1).toInt();
            newNo = m.captured(3).toInt();
            const auto onHunk = renderGap(f, gaps, m_curHunk, fileMeta, gapLine);
            addBodyLine(hunkLabel(li, m), HunkStyle, fileMeta);
            if (onHunk) m_gapRows.insert(int(m_meta.size()) - 1, *onHunk);
            continue;
        }
        if (line.startsWith(QLatin1Char('\\'))) {
            flushLines();
            addBodyLine(line, MetaStyle, fileMeta);
            continue;
        }
        const QChar kind = line.isEmpty() ? QLatin1Char(' ') : line[0];
        const bool isDel = kind == QLatin1Char('-'), isAdd = kind == QLatin1Char('+');
        DiffLineInfo meta;
        meta.path = path;
        meta.kind = isDel ? QLatin1Char('-') : isAdd ? QLatin1Char('+') : QLatin1Char(' ');
        if (!isAdd) meta.oldLine = oldNo++;
        if (!isDel) meta.newLine = newNo++;
        if (m_mode == ShowOld && isAdd) continue;
        if (m_mode == ShowNew && isDel) continue;
        const bool old = isDel || (!isAdd && m_mode == ShowOld);
        const Markdown::Line &l = old ? oldR[meta.oldLine - 1] : newR[meta.newLine - 1];
        if (diff && (isDel || isAdd)) {
            if (isDel && !adds.isEmpty()) flushLines();
            (isDel ? dels : adds).append({&l, meta, li});
            continue;
        }
        flushLines();
        row(l, old, isDel ? OldStyle : isAdd ? NewStyle : PlainStyle, meta, {});
    }
    flushLines();
    renderGap(f, gaps, int(gaps.size()) - 1, fileMeta, gapLine);   // after the last hunk
    return true;
}

int DiffView::addPicture(const QString &mdPath, const Markdown::Span &span, const QHash<QString, QByteArray> &pictures) {
    Picture pic;
    pic.source = span.target;
    pic.alt = span.alt;
    pic.path = DiffEngine::resolveMarkdownLink(mdPath, span.target);
    pic.data = pictures.value(pic.path);
    // Only the size for now: the picture is decoded when first painted.
    QBuffer buf;
    buf.setData(pic.data);
    buf.open(QIODevice::ReadOnly);
    QImageReader reader(&buf);
    reader.setAutoTransform(true);
    if (reader.canRead()) {
        pic.natural = reader.size();
        if (pic.natural.isValid() && reader.transformation().testFlag(QImageIOHandler::TransformationRotate90))
            pic.natural.transpose();
        if (!pic.natural.isValid()) {   // a format that only tells its size once read
            pic.image = reader.read();
            pic.natural = pic.image.size();
            pic.decoded = true;
            if (pic.image.isNull()) pic.error = reader.errorString();
        }
    } else {
        pic.error = tr("not an image gitq can read");
    }
    // As big as it is, or as the width / height asked for, within kMaxPicture and the view.
    QSizeF size = pic.natural.isValid() ? QSizeF(pic.natural) : QSizeF(24, 24);
    const QSize asked = span.size;
    if (asked.width() > 0 && asked.height() > 0) size = asked;
    else if (asked.width() > 0) size = QSizeF(asked.width(), size.height() * asked.width() / qMax(1.0, size.width()));
    else if (asked.height() > 0) size = QSizeF(size.width() * asked.height() / qMax(1.0, size.height()), asked.height());
    if (!pic.error.isEmpty()) size = QSizeF(24, 24);
    const QSizeF limit(qMin(kMaxPicture.width(), qMax(120, viewport()->width() - 120)), kMaxPicture.height());
    if (size.width() > limit.width() || size.height() > limit.height()) size = size.scaled(limit, Qt::KeepAspectRatio);
    pic.size = QSize(qMax(1, qRound(size.width())), qMax(1, qRound(size.height())));
    m_pictures.append(pic);
    return int(m_pictures.size()) - 1;
}

void DiffView::decodePicture(Picture &pic) const {
    if (pic.decoded) {
        if (!pic.image.isNull() && pic.image.deviceIndependentSize().toSize() != pic.size) {
            // Read in addPicture() to learn its size: scaled to what is shown now.
            const double dpr = viewport()->devicePixelRatioF();
            pic.image = pic.image.scaled((QSizeF(pic.size) * dpr).toSize(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
            pic.image.setDevicePixelRatio(dpr);
        }
        return;
    }
    pic.decoded = true;
    if (pic.data.isEmpty() || !pic.error.isEmpty()) return;
    QBuffer buf(&pic.data);
    buf.open(QIODevice::ReadOnly);
    QImageReader reader(&buf);
    reader.setAutoTransform(true);
    const double dpr = viewport()->devicePixelRatioF();
    const QSize want = (QSizeF(pic.size) * dpr).toSize();
    const bool rotated = reader.transformation().testFlag(QImageIOHandler::TransformationRotate90);
    const QSize natural = reader.size();
    // Decoded at the size shown (drawings drawn sharp), unless turned on its side.
    if (!rotated && natural.isValid() && natural != want) reader.setScaledSize(want);
    pic.image = reader.read();
    buf.close();
    pic.data.clear();
    if (pic.image.isNull()) {
        pic.error = reader.errorString();
        return;
    }
    if (pic.image.size() != want) pic.image = pic.image.scaled(want, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    pic.image.setDevicePixelRatio(dpr);
}

void DiffView::addMarkdownRow(const QString &prefix, const Markdown::Line &line, bool old, const QString &mdPath,
                              quint8 style, const DiffLineInfo &meta, const QList<WordRange> &words,
                              const QHash<QString, QByteArray> &pictures) {
    const int block = int(m_meta.size());
    m_mdRows.insert(block, int(m_mdRowInfo.size()));
    m_mdRowInfo.append({line, int(prefix.size()), old, mdPath});
    const int markLen = prefix.isEmpty() ? 0 : 1;
    const QString text = prefix + line.text;
    QList<QPair<int, int>> objects;   // position in the row, picture
    for (const Markdown::Span &s : line.spans)
        if (s.kind == Markdown::Picture && !s.missing && s.len == 1 && s.start >= 0 && prefix.size() + s.start < text.size() &&
            text.at(prefix.size() + s.start) == QChar::ObjectReplacementCharacter)
            objects.append({int(prefix.size()) + s.start, addPicture(mdPath, s, pictures)});
    if (objects.isEmpty()) {
        addBodyLine(text, style, meta, words, markLen);
        return;
    }
    // Pictures: inserted with their object formats, like addImageBlock() does.
    flushBody();
    QTextCursor cur(document());
    cur.movePosition(QTextCursor::End);
    if (!m_meta.isEmpty()) cur.insertBlock();
    const QTextCharFormat plain = plainFormat();
    int at = 0;
    for (const auto &[pos, index] : std::as_const(objects)) {
        if (pos > at) cur.insertText(visibleControls(text.mid(at, pos - at)), plain);
        QTextCharFormat fmt = plain;
        fmt.setObjectType(kObjectType);
        fmt.setProperty(kKindProp, int(PictureObject));
        fmt.setProperty(kIndexProp, index);
        cur.insertText(QString(QChar::ObjectReplacementCharacter), fmt);
        at = pos + 1;
    }
    if (at < text.size()) cur.insertText(visibleControls(text.mid(at)), plain);
    if (!words.isEmpty()) m_wordRanges.insert(block, words);
    m_meta.append(meta);
    if (m_curHunk >= 0 && m_meta.last().hunk < 0) m_meta.last().hunk = m_curHunk;
    m_style.append(style);
    m_markLen.append(quint8(markLen));
}

void DiffView::paintMarkdownRow(QPainter *p, const QRectF &r, const MdRow &row) const {
    using Markdown::Block;
    const Settings &st = Settings::instance();
    const Markdown::Line &l = row.line;
    const double cw = charWidth();
    const double x0 = r.left() + document()->documentMargin();
    const double content = x0 + (row.offset + l.prefix) * cw;
    const double right = viewport()->width() - 10;
    QColor tint = st.fgColor;
    tint.setAlphaF(Settings::darkTheme() ? 0.07 : 0.045);
    if (l.block == Block::Code || l.block == Block::Fence || l.block == Block::FrontMatter)
        p->fillRect(QRectF(content - cw / 2, r.top(), qMax(0.0, right - content + cw / 2), r.height()), tint);
    for (int col : l.quoteBars)
        p->fillRect(QRectF(x0 + (row.offset + col) * cw + cw * 0.25, r.top(), qMax(2.0, cw * 0.3), r.height()),
                    Settings::mix(st.bgColor, st.fgColor, 0.28));
    if (l.block == Block::Rule) {
        p->fillRect(QRectF(content, r.center().y() - 1, qMax(0.0, right - content), 2), Settings::mix(st.bgColor, st.fgColor, 0.25));
    }
    if (l.underline) {
        p->fillRect(QRectF(content, r.bottom() - 2, qMax(0.0, right - content), 1), Settings::mix(st.bgColor, st.fgColor, 0.18));
    }
}

const DiffView::MdRow *DiffView::markdownRowAt(const QPoint &pos, const Markdown::Span **span) const {
    if (span) *span = nullptr;
    if (m_mdRows.isEmpty()) return nullptr;
    const QTextBlock b = cursorForPosition(pos).block();
    const auto it = m_mdRows.constFind(b.blockNumber());
    if (!b.isValid() || it == m_mdRows.cend() || !b.layout()) return nullptr;
    const MdRow &row = m_mdRowInfo[*it];
    if (!span) return &row;
    // The character under the position, if any.
    const QPointF at = QPointF(pos) - blockBoundingGeometry(b).translated(contentOffset()).topLeft();
    const QTextLayout *layout = b.layout();
    for (int i = 0; i < layout->lineCount(); ++i) {
        const QTextLine line = layout->lineAt(i);
        if (at.y() < line.y() || at.y() >= line.y() + line.height()) continue;
        if (at.x() < line.x() || at.x() >= line.x() + line.naturalTextWidth()) break;
        const int c = line.xToCursor(at.x(), QTextLine::CursorOnCharacter) - row.offset;
        for (const Markdown::Span &s : row.line.spans)
            if ((s.kind == Markdown::Link || s.kind == Markdown::Picture) && c >= s.start && c < s.start + s.len) *span = &s;
        break;
    }
    return &row;
}

QString DiffView::markdownTip(const QPoint &pos) const {
    const Markdown::Span *s = nullptr;
    const MdRow *row = markdownRowAt(pos, &s);
    if (!row || !s) return {};
    if (s->kind == Markdown::Link) return s->target;
    const QString path = DiffEngine::resolveMarkdownLink(row->mdPath, s->target);
    QString tip = s->alt.isEmpty() ? s->target : QStringLiteral("%1\n%2").arg(s->alt, s->target);
    if (path.isEmpty()) return tip + QLatin1Char('\n') + tr("Pictures from the web are not loaded");
    if (s->missing)
        return tip + QLatin1Char('\n') + (row->old ? tr("Not found in the old version, or too big") : tr("Not found in this version, or too big"));
    for (const Picture &p : m_pictures) {
        if (p.path != path || p.source != s->target) continue;
        if (!p.error.isEmpty()) return tip + QLatin1Char('\n') + p.error;
        if (p.natural.isValid()) return tip + QStringLiteral("\n%1 × %2").arg(p.natural.width()).arg(p.natural.height());
        break;
    }
    return tip;
}

void DiffView::scrollToTop() {
    verticalScrollBar()->setValue(0);
    QTextCursor c(document());
    c.movePosition(QTextCursor::Start);
    setTextCursor(c);
}

void DiffView::scrollToFile(const QString &path) {
    for (auto it = m_fileStarts.cbegin(); it != m_fileStarts.cend(); ++it) {
        if (it.value().path != path) continue;
        QTextBlock b = document()->findBlockByNumber(it.key());
        {
            // To the end first so that the file ends up at the top: not a file on top to report.
            QScopedValueRollback quiet(m_quietScroll, true);
            verticalScrollBar()->setValue(verticalScrollBar()->maximum());
            QTextCursor c(b);
            setTextCursor(c);
            ensureCursorVisible();
        }
        onScroll();
        return;
    }
}

bool DiffView::scrollToLine(const QString &path, int line, bool newSide) {
    if (isFolded(path)) setFolded(path, false);
    for (int i = 0; i < m_meta.size(); ++i) {
        const DiffLineInfo &m = m_meta[i];
        if (m.path == path && (newSide ? m.newLine : m.oldLine) == line) {
            QTextBlock b = document()->findBlockByNumber(i);
            QTextCursor c(b);
            c.select(QTextCursor::BlockUnderCursor);
            setTextCursor(c);
            centerCursor();
            return true;
        }
    }
    return false;
}

int DiffView::hunkBlock(const QString &path, int hunk) const {
    for (int i = 0; i < m_meta.size(); ++i)
        if (m_style[i] == HunkStyle && m_meta[i].hunk == hunk && m_meta[i].path == path) return i;
    return -1;
}

int DiffView::hunkCount(const QString &path) const {
    int n = 0;
    for (int i = 0; i < m_meta.size(); ++i)
        if (m_style[i] == HunkStyle && m_meta[i].path == path) n = qMax(n, m_meta[i].hunk + 1);
    return n;
}

std::optional<int> DiffView::hunkLineOffset(const QString &path, int hunk) const {
    const int b = hunkBlock(path, hunk);
    if (b < 0) return std::nullopt;
    return document()->findBlockByNumber(b).firstLineNumber() - verticalScrollBar()->value();
}

bool DiffView::scrollToHunk(const QString &path, int hunk, int lineOffset) {
    const int b = hunkBlock(path, hunk);
    if (b < 0) return false;
    const QTextBlock block = document()->findBlockByNumber(b);
    QTextCursor c(block);
    setTextCursor(c);
    verticalScrollBar()->setValue(block.firstLineNumber() - lineOffset);
    return true;
}

QStringList DiffView::files() const {
    QStringList out;
    for (const FileHeader &h : m_fileStarts) out << h.path;
    return out;
}

int DiffView::fileTopLine(const QString &path) const {
    for (auto it = m_fileStarts.cbegin(); it != m_fileStarts.cend(); ++it)
        if (it.value().path == path) return document()->findBlockByNumber(it.key()).firstLineNumber();
    return -1;
}

QString DiffView::fileAtTop() const {
    int top = firstVisibleBlock().blockNumber();
    auto it = m_fileStarts.upperBound(top);
    if (it == m_fileStarts.cbegin()) return {};
    --it;
    return it.value().path;
}

void DiffView::onScroll() {
    viewport()->update();   // the sticky header must not be scrolled along with the text
    if (m_quietScroll) return;
    QString f = fileAtTop();
    if (f != m_lastTopFile) {
        m_lastTopFile = f;
        emit fileAtTopChanged(f);
    }
}

DiffLineInfo DiffView::lineInfoAt(const QPoint &pos) const {
    int b = cursorForPosition(pos).blockNumber();
    if (b < 0 || b >= m_meta.size()) return {};
    DiffLineInfo info = m_meta[b];
    auto split = m_splitRows.constFind(b);
    if (split == m_splitRows.cend()) return info;
    // Side by side: the line on the side clicked.
    const bool right = pos.x() >= splitRightX() - charWidth() * kSplitMiddle / 2;
    info.kind = right ? split->right : split->left;
    if (info.kind.isNull()) return {};
    if (info.kind == QLatin1Char('~')) info.kind = right ? QLatin1Char('+') : QLatin1Char('-');   // a folded rename
    if (right && info.kind != QLatin1Char(' ')) info.oldLine = 0;
    if (!right && info.kind != QLatin1Char(' ')) info.newLine = 0;
    return info;
}

void DiffView::setSearchText(const QString &text) {
    m_searchText = text;
    m_currentSearchHit = QTextCursor();
    updateExtraSelections();
}

bool DiffView::searchNext(bool backward) {
    if (m_searchText.isEmpty()) return false;
    QTextDocument::FindFlags flags;
    if (backward) flags |= QTextDocument::FindBackward;
    QTextCursor from = m_currentSearchHit.isNull() ? textCursor() : m_currentSearchHit;
    if (m_currentSearchHit.isNull() && !backward) {
        from = cursorForPosition(QPoint(0, 0));
        from.movePosition(QTextCursor::StartOfBlock);
    }
    QTextCursor hit = document()->find(m_searchText, from, flags);
    if (hit.isNull()) {
        QTextCursor wrap(document());
        wrap.movePosition(backward ? QTextCursor::End : QTextCursor::Start);
        hit = document()->find(m_searchText, wrap, flags);
    }
    if (hit.isNull()) return false;
    m_currentSearchHit = hit;
    QTextCursor c = hit;
    c.clearSelection();
    setTextCursor(c);
    ensureCursorVisible();
    updateExtraSelections();
    return true;
}

void DiffView::setFindSpec(const FindSpec &spec) {
    m_findSpec = spec;
    updateExtraSelections();
}

namespace {
// Text colour for a highlight: the syntax colours can be unreadable on it (red on olive, say).
QColor textOn(const QColor &bg) {
    auto lin = [](double c) { return c <= 0.03928 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4); };
    const double l = 0.2126 * lin(bg.redF()) + 0.7152 * lin(bg.greenF()) + 0.0722 * lin(bg.blueF());
    return l > 0.18 ? QColor(Qt::black) : QColor(Qt::white);   // whichever contrasts more
}
} // namespace

void DiffView::updateExtraSelections() {
    const Settings &st = Settings::instance();
    QList<QTextEdit::ExtraSelection> sels;
    if (m_findSpec.type == FindSpec::Containing && !m_findSpec.text.isEmpty()) {
        QTextBlock b = document()->begin();
        for (int i = 0; b.isValid() && i < m_headerEnd; ++i, b = b.next()) {
            for (const auto &r : Search::matchRanges(b.text(), m_findSpec)) {
                QTextEdit::ExtraSelection s;
                s.cursor = QTextCursor(b);
                s.cursor.setPosition(b.position() + r.first);
                s.cursor.setPosition(b.position() + r.first + r.second, QTextCursor::KeepAnchor);
                s.format.setBackground(st.foundBgColor);
                s.format.setForeground(textOn(st.foundBgColor));
                sels << s;
            }
        }
    }
    // The marked word, under the search hits.
    QList<int> marked;
    m_markedCount = 0;
    if (!m_markedWord.isEmpty()) {
        const QRegularExpression re(QStringLiteral("(?<!\\w)%1(?!\\w)").arg(QRegularExpression::escape(m_markedWord)),
                                    QRegularExpression::UseUnicodePropertiesOption);
        const QColor bg = markedWordBg();
        QTextCursor c(document());
        while (m_markedCount < 5000) {
            c = document()->find(re, c, QTextDocument::FindCaseSensitively);
            if (c.isNull()) break;
            if (m_fileStarts.contains(c.blockNumber())) continue;   // a header bar: painted over
            ++m_markedCount;
            if (marked.isEmpty() || marked.last() != c.blockNumber()) marked << c.blockNumber();
            QTextEdit::ExtraSelection s;
            s.cursor = c;
            s.format.setBackground(bg);
            sels << s;
        }
    }
    QList<int> hits;
    if (!m_searchText.isEmpty()) {
        QTextCursor c(document());
        int count = 0;
        while (count++ < 2000) {
            c = document()->find(m_searchText, c);
            if (c.isNull()) break;
            hits << c.blockNumber();
            QTextEdit::ExtraSelection s;
            s.cursor = c;
            bool current = !m_currentSearchHit.isNull() && c.selectionStart() == m_currentSearchHit.selectionStart();
            const QColor bg = current ? st.currentSearchBgColor : st.foundBgColor;
            s.format.setBackground(bg);
            s.format.setForeground(textOn(bg));
            sels << s;
        }
    }
    setExtraSelections(sels);
    updateMarkers(hits, marked);
}

QColor DiffView::markedWordBg() {
    const Settings &st = Settings::instance();
    return Settings::mix(st.bgColor, st.linkColor, Settings::darkTheme() ? 0.45 : 0.3);
}

void DiffView::setMarkedWord(const QString &word) {
    if (word == m_markedWord) return;
    m_markedWord = word;
    updateExtraSelections();
    if (word.isEmpty()) emit statusMessage(QString(), 1);
    else if (m_markedCount == 1) emit statusMessage(tr("“%1” is in one place; Esc clears the mark").arg(word), 6000);
    else emit statusMessage(tr("“%1” is in %2 places; Esc clears the marks").arg(word).arg(m_markedCount), 6000);
}

QList<double> DiffView::markedWordMarks() const {
    QList<double> out;
    const QColor c = Settings::instance().linkColor;
    for (const Marker &m : m_markers)
        if (m.color == c) out << m.from;
    return out;
}

void DiffView::mouseDoubleClickEvent(QMouseEvent *e) {
    QPlainTextEdit::mouseDoubleClickEvent(e);   // selects the word
    if (e->button() != Qt::LeftButton || buttonAt(e->position())) return;
    const QTextCursor c = textCursor();
    if (m_fileStarts.contains(c.blockNumber())) return;   // a header bar
    static const QRegularExpression wordRe(QStringLiteral("^\\w+$"), QRegularExpression::UseUnicodePropertiesOption);
    const QString word = c.selectedText();
    if (!wordRe.match(word).hasMatch()) return;
    setMarkedWord(word == m_markedWord ? QString() : word);
}

void DiffView::keyPressEvent(QKeyEvent *e) {
    if (e->key() == Qt::Key_Escape && e->modifiers() == Qt::NoModifier && !m_markedWord.isEmpty()) {
        setMarkedWord(QString());
        e->accept();
        return;
    }
    QPlainTextEdit::keyPressEvent(e);
}

void DiffView::updateMarkers(const QList<int> &searchHits, const QList<int> &markedWords) {
    const Settings &st = Settings::instance();
    m_markers.clear();
    const double total = qMax(1, document()->blockCount());
    // Runs of changed lines, merged when close together.
    auto add = [&](int from, int to, const QColor &c) {
        if (!m_markers.isEmpty() && m_markers.last().color == c && from / total - m_markers.last().to < 0.004) {
            m_markers.last().to = to / total;
            return;
        }
        m_markers.append({from / total, to / total, c});
    };
    const QColor removed = st.diffOldColor, added = st.diffNewColor;
    const QColor movedFrom = movedColor(true), movedTo = movedColor(false);
    for (int n = m_headerEnd; n < m_style.size(); ++n) {
        QColor c;
        if (m_style[n] == OldStyle) c = m_movedOld.contains(n) ? movedFrom : removed;
        else if (m_style[n] == NewStyle) c = m_movedNew.contains(n) ? movedTo : added;
        else if (m_style[n] == SplitStyle) {
            const SplitRow row = m_splitRows.value(n);
            c = row.right == QLatin1Char('+')  ? (m_movedNew.contains(n) ? movedTo : added)
                : row.left == QLatin1Char('-') ? (m_movedOld.contains(n) ? movedFrom : removed)
                                               : QColor();
        }
        if (c.isValid()) add(n, n + 1, c);
    }
    const QColor file = Settings::mix(st.fgColor, st.bgColor, 0.55);
    for (auto it = m_fileStarts.cbegin(); it != m_fileStarts.cend(); ++it) m_markers.append({it.key() / total, it.key() / total, file});
    for (int b : markedWords) m_markers.append({b / total, (b + 1) / total, st.linkColor});
    for (int b : searchHits) m_markers.append({b / total, (b + 1) / total, st.currentSearchBgColor});
    verticalScrollBar()->update();
}

// ---- Action buttons ---------------------------------------------------------------------------

int DiffView::fileActionsFor(const FileDiff &f) const {
    if (m_actionSet == NoActions || !f.inSubmodule.isEmpty() || f.numParents > 1) return 0;
    if (m_actionSet == IndexActions) return UnstageAction;
    if (f.submodule >= 0 || f.status == QLatin1Char('U')) return StageAction;
    if (f.status == QLatin1Char('?')) return StageAction | DeleteAction;
    return StageAction | DiscardAction;
}

int DiffView::hunkActionsFor(const FileDiff &f) const {
    if (!m_hunkActionsOn || m_mode != ShowDiff || !fileActionsFor(f) || f.binary || f.submodule >= 0) return 0;
    const QChar s = f.status;
    if (s != QLatin1Char('M') && s != QLatin1Char('A') && s != QLatin1Char('D')) return 0;
    return m_actionSet == IndexActions ? int(UnstageAction) : StageAction | DiscardAction;
}

int DiffView::fileActions(const QString &path) const {
    for (const FileDiff &f : m_lastResult.files)
        if (f.id() == path && f.inSubmodule.isEmpty()) return fileActionsFor(f);
    return 0;
}

int DiffView::hunkActions(const QString &path) const {
    for (const FileDiff &f : m_lastResult.files)
        if (f.id() == path && f.inSubmodule.isEmpty()) return hunkActionsFor(f);
    return 0;
}

QString DiffView::actionLabel(int action, bool hunk) {
    switch (action) {
    case StageAction: return hunk ? tr("Stage hunk") : tr("Stage");
    case UnstageAction: return hunk ? tr("Unstage hunk") : tr("Unstage");
    case DiscardAction: return hunk ? tr("Discard hunk") : tr("Discard");
    case DeleteAction: return tr("Delete");
    }
    return {};
}

namespace {

// Puts `text` on the clipboard and, where there is one, the selection (middle-click paste).
void copyText(const QString &text) {
    QClipboard *cb = QApplication::clipboard();
    cb->setText(text);
    if (cb->supportsSelection()) cb->setText(text, QClipboard::Selection);
}

QFont buttonFont() {
    QFont f = Settings::instance().uiFont;
    if (f.pointSizeF() > 0) f.setPointSizeF(f.pointSizeF() * 0.9);
    else f.setPixelSize(qMax(8, int(f.pixelSize() * 0.9)));
    return f;
}

// Buttons laid out from the right edge `right` leftwards, the primary action (stage / unstage) last
// in the list and rightmost; returned right to left.
QList<QPair<int, QRectF>> layoutButtons(const QPaintDevice *device, int actions, bool hunk, double right, double cy,
                                        double maxH) {
    const QFontMetricsF fm(buttonFont(), device);
    const double h = qMin(maxH, fm.height() + 6);
    QList<QPair<int, QRectF>> out;
    for (int a : {int(DiffView::StageAction), int(DiffView::UnstageAction), int(DiffView::DiscardAction),
                  int(DiffView::DeleteAction)}) {
        if (!(actions & a)) continue;
        const QString label = DiffView::actionLabel(a, hunk);
        const double w = fm.horizontalAdvance(label) + 16;
        out.append({a, QRectF(right - w, cy - h / 2, w, h)});
        right -= w + 6;
    }
    return out;
}

} // namespace

// ---- Unchanged lines between hunks ------------------------------------------------------------

QList<DiffView::Gap> DiffView::gapsOf(const FileDiff &f, const Expansion *e) const {
    if (!m_versionsReader || !m_lineNumbers || f.numParents > 1 || f.binary || f.submodule >= 0 || !f.title.isEmpty() ||
        (e && e->failed))
        return {};
    QList<Gap> gaps;
    int oldNext = 1, newNext = 1;   // the first lines after the hunk above
    int trailingContext = 0;        // context lines ending the last hunk
    bool atEnd = false;             // the last hunk reaches the end of a side ("\ No newline")
    for (const QString &line : f.lines) {
        if (line.startsWith(QLatin1String("@@"))) {
            int oldFirst, oldCount, newFirst, newCount;
            if (!parseHunk(line, &oldFirst, &oldCount, &newFirst, &newCount)) return {};
            const int size = oldFirst - oldNext;
            gaps.append({oldNext, newNext, size > 0 && size == newFirst - newNext ? size : 0});
            oldNext = oldFirst + oldCount;
            newNext = newFirst + newCount;
            trailingContext = 0;
            atEnd = false;
        } else if (!gaps.isEmpty()) {
            if (line.startsWith(QLatin1Char('\\'))) atEnd = true;
            else if (line.isEmpty() || line.startsWith(QLatin1Char(' '))) ++trailingContext;
            else trailingContext = 0;
        }
    }
    if (gaps.isEmpty()) return {};
    // After the last hunk: lines unless the hunk got to the end of the file (it ends with fewer
    // context lines than asked for); how many only once the versions are read.
    Gap tail{oldNext, newNext, 0};
    if (e && e->loaded)
        tail.size = qMax(0, int(qMin(e->oldLines.size() - oldNext, e->newLines.size() - newNext)) + 1);
    else if (!atEnd && (m_lastResult.context < 0 || trailingContext >= m_lastResult.context))
        tail.size = -1;
    gaps.append(tail);
    return gaps;
}

const DiffView::Expansion *DiffView::expansionFor(const FileDiff &f) const {
    const auto it = m_expansions.constFind(f.id());
    return it != m_expansions.cend() && it->diffLines == f.lines ? &*it : nullptr;
}

const FileDiff *DiffView::shownFile(const QString &path) const {
    for (const FileDiff &f : m_lastResult.files)
        if (f.id() == path && f.numParents == 1) return &f;
    return nullptr;
}

DiffView::Expansion *DiffView::loadedExpansion(const FileDiff &f) {
    if (!m_versionsReader) return nullptr;
    Expansion &e = m_expansions[f.id()];
    if (e.diffLines != f.lines) {   // what was shown was for another diff of the file
        e = Expansion();
        e.diffLines = f.lines;
    }
    if (e.failed) return nullptr;
    if (e.loaded) return &e;
    bool ok = m_versionsReader(m_lastResult, f, &e.oldLines, &e.newLines);
    if (ok) {
        // The versions must have the lines the hunks say are between them.
        e.loaded = true;
        const QList<Gap> gaps = gapsOf(f, &e);
        for (int g = 0; ok && g + 1 < gaps.size(); ++g)
            ok = gaps[g].oldStart + gaps[g].size - 1 <= e.oldLines.size() &&
                 gaps[g].newStart + gaps[g].size - 1 <= e.newLines.size();
    }
    if (ok) return &e;
    e.loaded = false;
    e.failed = true;   // its buttons go
    e.oldLines.clear();
    e.newLines.clear();
    emit statusMessage(tr("Can't read the versions of %1 to show more of it").arg(f.path()), 5000);
    rerenderBody();
    return nullptr;
}

std::optional<DiffView::GapRow> DiffView::renderGap(const FileDiff &f, const QList<Gap> &gaps, int gap,
                                                    const DiffLineInfo &fileMeta, const GapLineAdder &addLine) {
    if (gap < 0 || gap >= gaps.size() || gaps[gap].size == 0) return std::nullopt;
    const Gap &g = gaps[gap];
    const bool trailing = gap == gaps.size() - 1;
    const Expansion *e = expansionFor(f);
    int top = 0, bottom = 0;
    if (e && e->loaded && g.size > 0) {
        const QPair<int, int> shown = e->shown.value(gap);
        top = qMin(shown.first, g.size);
        bottom = trailing ? 0 : qMin(shown.second, g.size - top);
    }
    const int hidden = g.size < 0 ? -1 : g.size - top - bottom;
    QScopedValueRollback outside(m_curHunk, -1);   // the lines belong to no hunk
    auto add = [&](int i) {
        if (addLine) addLine(g.oldStart + i, g.newStart + i);
        else addContextLine(f.id(), *e, g.oldStart + i, g.newStart + i);
    };
    for (int i = 0; i < top; ++i) add(i);
    std::optional<GapRow> onHunk;
    if (hidden != 0) {
        const GapRow row{gap, hidden, !trailing, gap > 0};
        if (bottom == 0 && !trailing) {
            onHunk = row;
        } else {
            m_gapRows.insert(int(m_meta.size()), row);
            addBodyLine(QString(), GapStyle, fileMeta);
        }
    }
    for (int i = g.size - bottom; i < g.size; ++i) add(i);
    return onHunk;
}

void DiffView::addContextLine(const QString &path, const Expansion &e, int oldNo, int newNo) {
    const QString oldText = e.oldLines.value(oldNo - 1), newText = e.newLines.value(newNo - 1);
    if (m_splitWidth > 0) {
        addSplitRows(path, {QLatin1Char(' '), expandTabs(oldText), oldNo, -1},
                     {QLatin1Char(' '), expandTabs(newText), newNo, -1});
        return;
    }
    DiffLineInfo meta;
    meta.path = path;
    meta.kind = QLatin1Char(' ');
    meta.oldLine = oldNo;
    meta.newLine = newNo;
    if (m_mode == ShowDiff) addBodyLine(QLatin1Char(' ') + newText, PlainStyle, meta, {}, 1);
    else addBodyLine(m_mode == ShowOld ? oldText : newText, PlainStyle, meta);
}

bool DiffView::expandGap(const QString &path, int gap, int how) {
    const FileDiff *f = shownFile(path);
    if (!f) return false;
    Expansion *e = loadedExpansion(*f);
    if (!e) return false;
    const QList<Gap> gaps = gapsOf(*f, e);
    if (gap < 0 || gap >= gaps.size() || gaps[gap].size <= 0) return false;
    const int size = gaps[gap].size;
    const bool trailing = gap == gaps.size() - 1;
    QPair<int, int> &shown = e->shown[gap];
    shown.first = qMin(shown.first, size);
    shown.second = trailing ? 0 : qMin(shown.second, size - shown.first);
    const int hidden = size - shown.first - shown.second;
    if (hidden <= 0) return false;
    if (how == ExpandAll || hidden <= kExpandStep) shown.first = size - shown.second;
    else if (how == ExpandUp && !trailing) shown.second += kExpandStep;
    else if (how == ExpandDown && gap > 0) shown.first += kExpandStep;
    else return false;
    rerenderBody();
    return true;
}

bool DiffView::canExpand(const QString &path) const {
    const FileDiff *f = shownFile(path);
    if (!f) return false;
    const Expansion *e = expansionFor(*f);
    const QList<Gap> gaps = gapsOf(*f, e);
    for (int g = 0; g < gaps.size(); ++g) {
        if (gaps[g].size < 0) return true;
        const QPair<int, int> shown = e && e->loaded ? e->shown.value(g) : QPair<int, int>();
        if (shown.first + shown.second < gaps[g].size) return true;
    }
    return false;
}

bool DiffView::hasExpanded(const QString &path) const {
    const FileDiff *f = shownFile(path);
    const Expansion *e = f ? expansionFor(*f) : nullptr;
    if (!e || !e->loaded) return false;
    for (const QPair<int, int> &s : e->shown)
        if (s.first > 0 || s.second > 0) return true;
    return false;
}

bool DiffView::expandWholeFile(const QString &path) {
    if (!canExpand(path)) return false;
    const FileDiff *f = shownFile(path);
    Expansion *e = loadedExpansion(*f);
    if (!e) return false;
    const QList<Gap> gaps = gapsOf(*f, e);
    for (int g = 0; g < gaps.size(); ++g) {
        QPair<int, int> &shown = e->shown[g];
        shown.second = qMin(shown.second, gaps[g].size);
        shown.first = gaps[g].size - shown.second;
    }
    rerenderBody();
    return true;
}

void DiffView::collapseExpanded(const QString &path) {
    if (!hasExpanded(path)) return;
    m_expansions[path].shown.clear();
    rerenderBody();
}

QList<DiffView::Button> DiffView::gapButtons(const QRectF &r, int block) const {
    QList<Button> out;
    if (block >= m_meta.size()) return out;
    const auto it = m_gapRows.constFind(block);
    const auto fn = m_functionRows.constFind(block);
    const auto fold = m_foldRows.constFind(block);
    if (it == m_gapRows.cend() && fn == m_functionRows.cend() && fold == m_foldRows.cend()) return out;
    struct Item {
        int action, hunk;   // Button::hunk: the gap, or the hunk for FunctionButton
        QString text;
    };
    QList<Item> buttons;   // left to right
    if (it != m_gapRows.cend()) {
        const GapRow &g = *it;
        if (g.hidden > 0 && g.hidden <= kExpandStep) {
            buttons.append({ExpandAllButton, g.gap, g.hidden == 1 ? tr("Show 1 line") : tr("Show %1 lines").arg(g.hidden)});
        } else {
            if (g.down) buttons.append({ExpandDownButton, g.gap, QStringLiteral("↓ ") + tr("%1 lines").arg(kExpandStep)});
            if (g.up) buttons.append({ExpandUpButton, g.gap, QStringLiteral("↑ ") + tr("%1 lines").arg(kExpandStep)});
            buttons.append({ExpandAllButton, g.gap, g.hidden < 0 ? tr("Show all") : tr("Show all %1").arg(g.hidden)});
        }
    }
    if (fn != m_functionRows.cend()) buttons.append({FunctionButton, fn.value(), tr("Whole function")});
    if (fold != m_foldRows.cend()) buttons.append({UnfoldButton, -1, tr("Show")});
    const QFontMetricsF fm(buttonFont(), viewport());
    double total = 0;
    QList<double> widths;
    for (const Item &b : std::as_const(buttons)) {
        widths << fm.horizontalAdvance(b.text) + 16;
        total += widths.last() + 6;
    }
    total -= 6;
    // On a gap row at the start of the text; on a hunk line after its text, or as far right as
    // they fit, left of its stage buttons.
    double x = r.left() + document()->documentMargin(), cy = r.center().y(), lineH = r.height();
    if (m_style[block] != GapStyle) {
        const QTextBlock b = document()->findBlockByNumber(block);
        const QTextLayout *layout = b.layout();
        if (layout && layout->lineCount() > 0) {
            const QTextLine last = layout->lineAt(layout->lineCount() - 1);
            x = r.left() + last.x() + last.naturalTextWidth() + 2 * charWidth();
            cy = r.top() + last.y() + last.height() / 2;
            lineH = last.height();
        }
        double limit = viewport()->width() - 10;
        if (auto ha = m_hunkActions.constFind(block); ha != m_hunkActions.cend()) {
            const QList<Button> stage = hunkButtons(r, m_meta[block].path, m_meta[block].hunk, ha.value());
            if (!stage.isEmpty()) limit = stage.last().rect.left() - 12;
        }
        if (x + total > limit) x = qMax(r.left() + document()->documentMargin(), limit - total);
    }
    const double h = qMin(lineH - 2, fm.height() + 4);
    for (int i = 0; i < buttons.size(); ++i) {
        out.append({QRectF(x, cy - h / 2, widths[i], h), m_meta[block].path, buttons[i].hunk, buttons[i].action,
                    buttons[i].text});
        x += widths[i] + 6;
    }
    return out;
}

QRectF DiffView::gapButton(const QString &path, int gap, int how) const {
    const int action = ExpandUpButton << how;
    for (const Button &b : visibleButtons())
        if (b.action == action && b.hunk == gap && b.path == path) return b.rect;
    return {};
}

// ---- The function a line is in ------------------------------------------------------------------

bool DiffView::offersWholeFunction(const FileDiff &f, const QList<Gap> &gaps, int hunk, int li) const {
    if (hunk < 0 || hunk + 1 >= gaps.size()) return false;
    const Expansion *e = expansionFor(f);
    if (!e || !e->loaded) {
        // Not read yet: if lines next to the hunk are hidden and it is in a function (or has one).
        if (gaps[hunk].size == 0 && gaps[hunk + 1].size == 0) return false;
        if (!hunkContext(f.lines[li]).isEmpty()) return true;
        for (int i = li + 1; i < f.lines.size() && !f.lines[i].startsWith(QLatin1String("@@")); ++i)
            if (!f.lines[i].startsWith(QLatin1Char('\\')) && isFunctionLine(f.lines[i].mid(1))) return true;
        return false;
    }
    int start, end, oldFirst, oldCount;
    if (!functionBounds(f.lines, hunk, e->oldLines, &start, &end, &oldFirst, &oldCount)) return false;
    // Whether lines [from, to) of gap `g` (0-based in it) are partly hidden.
    auto hidden = [&](int g, int from, int to) {
        const int size = gaps[g].size;
        if (size <= 0 || from >= to) return false;
        const QPair<int, int> shown = e->shown.value(g);
        const int top = qMin(shown.first, size);
        const int bottom = g == gaps.size() - 1 ? 0 : qMin(shown.second, size - top);
        return qMax(from, top) < qMin(to, size - bottom);
    };
    const int above = qBound(0, oldFirst - start, qMax(0, gaps[hunk].size));
    const int below = qBound(0, end - (oldFirst + oldCount), qMax(0, gaps[hunk + 1].size));
    return hidden(hunk, gaps[hunk].size - above, gaps[hunk].size) || hidden(hunk + 1, 0, below);
}

bool DiffView::expandFunction(const QString &path, int hunk) {
    const FileDiff *f = shownFile(path);
    if (!f) return false;
    Expansion *e = loadedExpansion(*f);
    if (!e) return false;
    const QList<Gap> gaps = gapsOf(*f, e);
    int start, end, oldFirst, oldCount;
    if (hunk < 0 || hunk + 1 >= gaps.size() || !functionBounds(f->lines, hunk, e->oldLines, &start, &end, &oldFirst, &oldCount))
        return false;
    bool more = false;
    // At least `n` lines shown at the bottom (above the hunk) / top (below it) of gap `g`.
    auto show = [&](int g, bool bottom, int n) {
        n = qMin(n, gaps[g].size);
        if (n <= 0) return;
        QPair<int, int> &shown = e->shown[g];
        int &v = bottom ? shown.second : shown.first;
        if (shown.first + shown.second >= gaps[g].size || v >= n) return;
        v = n;
        more = true;
    };
    show(hunk, true, oldFirst - start);
    show(hunk + 1, false, end - (oldFirst + oldCount));
    if (!more) {
        emit statusMessage(tr("The whole function is shown"), 3000);
        rerenderBody();   // the button goes
        return false;
    }
    rerenderBody();
    return true;
}

QRectF DiffView::functionButton(const QString &path, int hunk) const {
    for (const Button &b : visibleButtons())
        if (b.action == FunctionButton && b.hunk == hunk && b.path == path) return b.rect;
    return {};
}

int DiffView::blockBelow(const QRectF &sticky) const {
    const QPointF offset = contentOffset();
    QTextBlock b = firstVisibleBlock();
    while (b.isValid() && b.next().isValid() && blockBoundingGeometry(b).translated(offset).bottom() <= sticky.bottom() + 1)
        b = b.next();
    return b.isValid() ? b.blockNumber() : -1;
}

QString DiffView::stickyFunction() const {
    FileHeader h;
    return stickyHeader(&h).isNull() ? QString() : h.function;
}

QString DiffView::functionAt(int block) const {
    if (block < 0 || block >= m_meta.size()) return {};
    if (block == m_functionCacheBlock) return m_functionCache;
    const auto fs = m_fileStarts.upperBound(block);
    const int fileStart = fs == m_fileStarts.cbegin() ? -1 : std::prev(fs).key();
    // The side of the row: the old one for a removed line or the Old version.
    bool old = m_mode == ShowOld;
    if (const auto split = m_splitRows.constFind(block); split != m_splitRows.cend())
        old = split->right.isNull() && !split->left.isNull();
    else if (const auto md = m_mdRows.constFind(block); md != m_mdRows.cend())
        old = m_mdRowInfo[md.value()].old;
    else
        old = old || m_meta[block].kind == QLatin1Char('-');
    QString found;
    QTextBlock b = document()->findBlockByNumber(block);
    for (int n = block, steps = 0; b.isValid() && n > fileStart && steps < 20000; b = b.previous(), --n, ++steps) {
        const quint8 style = m_style.value(n);
        if (style == HunkStyle) {
            const QString text = b.text();
            if (text.startsWith(QLatin1String("@@ -")) || text.startsWith(QLatin1String("@@@"))) {
                found = hunkContext(text);
            } else {   // rendered Markdown: "@@ heading  ·  lines a–b"
                const int dot = int(text.lastIndexOf(QStringLiteral("  ·  ")));
                if (dot > 3) found = text.mid(3, dot - 3).simplified();
            }
            break;
        }
        if (const auto md = m_mdRows.constFind(n); md != m_mdRows.cend()) {
            const MdRow &row = m_mdRowInfo[md.value()];
            if (row.line.block != Markdown::Block::Heading || (row.old != old && m_meta[n].kind != QLatin1Char(' ')))
                continue;
            QString t = row.line.text.mid(row.line.prefix);
            t.remove(QChar::ObjectReplacementCharacter);
            found = t.simplified();
            if (!found.isEmpty()) break;
            continue;
        }
        QString text;
        if (const auto split = m_splitRows.constFind(n); split != m_splitRows.cend()) {
            // The first row of the line on the side wanted (a long one goes on below).
            if (old ? split->left.isNull() || m_meta[n].oldLine <= 0 : split->right.isNull() || m_meta[n].newLine <= 0)
                continue;
            const QString row = b.text();
            text = old ? row.left(m_splitWidth) : row.mid(m_splitWidth + kSplitMiddle);
        } else if (style == PlainStyle || style == OldStyle || style == NewStyle) {
            const QChar kind = m_meta[n].kind;
            if (kind.isNull() || (old && kind == QLatin1Char('+')) || (!old && kind == QLatin1Char('-'))) continue;
            text = b.text().mid(m_markLen.value(n));
        } else {
            continue;
        }
        if (isFunctionLine(text)) {
            found = text.simplified();
            break;
        }
    }
    m_functionCacheBlock = block;
    m_functionCache = found;
    return found;
}

void DiffView::shiftBlocks(int from, int k) {
    shiftRows(m_wordRanges, from, k);
    shiftRows(m_fileStarts, from, k);
    shiftRows(m_splitRows, from, k);
    shiftRows(m_hunkActions, from, k);
    shiftRows(m_gapRows, from, k);
    shiftRows(m_foldRows, from, k);
    shiftRows(m_functionRows, from, k);
    shiftRows(m_movedOld, from, k);
    shiftRows(m_movedNew, from, k);
    shiftRows(m_editedOld, from, k);
    shiftRows(m_editedNew, from, k);
    shiftRows(m_mdRows, from, k);
    shiftRows(m_imageBlocks, from, k);
    shiftRows(m_renameRows, from, k);
    if (m_bannerBlock >= from) m_bannerBlock += k;
    for (MoveRows &r : m_moveRows)
        for (int *row : {&r.oldFirst, &r.oldLast, &r.newFirst, &r.newLast})
            if (*row >= from) *row += k;
    m_functionCacheBlock = -1;
}

// ---- Moved code -------------------------------------------------------------------------------

QColor DiffView::movedColor(bool old) {
    // Hues of their own, apart from the removed red and added green (git's magenta and cyan).
    if (Settings::darkTheme()) return old ? QColor(0xd2, 0x99, 0xff) : QColor(0x4d, 0xd0, 0xe1);
    return old ? QColor(0x8e, 0x3f, 0xc9) : QColor(0x0a, 0x7c, 0x8c);
}

QColor DiffView::movedBg(bool old) {
    const Settings &st = Settings::instance();
    return Settings::mix(st.bgColor, movedColor(old), Settings::darkTheme() ? 0.16 : 0.09);
}

int DiffView::movedLine(int index, bool *old, bool *edited) const {
    if (index < 0 || m_curFile < 0 || m_movedAt.isEmpty()) return -1;
    const auto it = m_movedAt.constFind((quint64(quint32(m_curFile)) << 32) | quint32(index));
    if (it == m_movedAt.cend()) return -1;
    if (old) *old = it->old;
    if (edited) *edited = it->edited;
    return it->move;
}

int DiffView::blockMove(int block, bool old) const {
    const QHash<int, int> &moved = old ? m_movedOld : m_movedNew;
    if (const auto it = moved.constFind(block); it != moved.cend()) return *it;
    return (old ? m_editedOld : m_editedNew).value(block, -1);
}

void DiffView::noteMoved(int index, int block) {
    bool old = false, edited = false;
    const int move = movedLine(index, &old, &edited);
    if (move < 0) return;
    // Lines changed as they moved keep the removed / added look; they are part of the run.
    (edited ? (old ? m_editedOld : m_editedNew) : (old ? m_movedOld : m_movedNew)).insert(block, move);
    MoveRows &rows = m_moveRows[move];
    int &first = old ? rows.oldFirst : rows.newFirst, &last = old ? rows.oldLast : rows.newLast;
    if (first < 0 || block < first) first = block;
    last = qMax(last, block);
}

namespace {

// The number in its file of line `index` of a two-way diff (`old`: of the old version); 0 if unknown.
int lineNumberAt(const FileDiff &f, int index, bool old) {
    int at = index;
    while (at >= 0 && !f.lines[at].startsWith(QLatin1String("@@"))) --at;
    int oldFirst = 0, oldCount = 0, newFirst = 0, newCount = 0;
    if (at < 0 || !parseHunk(f.lines[at], &oldFirst, &oldCount, &newFirst, &newCount)) return 0;
    int n = old ? oldFirst : newFirst;
    const QChar skip = old ? QLatin1Char('+') : QLatin1Char('-');
    for (int i = at + 1; i < index; ++i)
        if (!f.lines[i].startsWith(skip) && !f.lines[i].startsWith(QLatin1Char('\\'))) ++n;
    return n;
}

} // namespace

QString DiffView::moveLinkText(int move, bool fromOld) const {
    if (move < 0 || move >= m_moves.size()) return {};
    const MovedBlock &mb = m_moves[move];
    const MoveRows &rows = m_moveRows[move];
    const int here = fromOld ? rows.oldFirst : rows.newFirst, there = fromOld ? rows.newFirst : rows.oldFirst;
    // The other end not shown (its file folded): where it is, from the diff.
    const bool shown = there >= 0 && there < m_meta.size();
    const int line = shown ? (fromOld ? m_meta[there].newLine : m_meta[there].oldLine)
                           : lineNumberAt(m_lastResult.files[fromOld ? mb.newFile : mb.oldFile], fromOld ? mb.newLine : mb.oldLine, !fromOld);
    const bool up = shown ? there < here
                    : mb.oldFile != mb.newFile ? (fromOld ? mb.newFile < mb.oldFile : mb.oldFile < mb.newFile)
                                               : (fromOld ? mb.newLine < mb.oldLine : mb.oldLine < mb.newLine);
    QString where;
    if (mb.oldFile == mb.newFile) {
        where = tr("line %1").arg(line);
    } else {
        const QString path = m_lastResult.files[fromOld ? mb.newFile : mb.oldFile].path();
        where = QStringLiteral("%1:%2").arg(path.mid(path.lastIndexOf(QLatin1Char('/')) + 1)).arg(line);
    }
    const QString arrow = up ? QStringLiteral(" \u2191") : QStringLiteral(" \u2193");
    if (mb.edited) return (fromOld ? tr("moved to %1, edited") : tr("moved from %1, edited")).arg(where) + arrow;
    return (fromOld ? tr("moved to %1") : tr("moved from %1")).arg(where) + arrow;
}

QList<DiffView::Button> DiffView::moveLinks(int block, const QRectF &r) const {
    QList<Button> out;
    if (m_moves.isEmpty() || block >= m_meta.size()) return out;
    const QFontMetricsF fm(buttonFont(), viewport());
    const double h = qMin(r.height(), fm.height() + 2);
    auto link = [&](bool old, double right) {
        const int move = blockMove(block, old);
        if (move < 0) return;
        const MoveRows &rows = m_moveRows[move];
        if ((old ? rows.oldFirst : rows.newFirst) != block) return;
        // An edited move: "compare" at the end, after the link.
        if (m_moves[move].edited) {
            const QString text = tr("compare");
            const double w = fm.horizontalAdvance(text) + 8;
            out.append({QRectF(right - w, r.center().y() - h / 2, w, h), m_meta[block].path, move,
                        old ? MoveCompareOld : MoveCompareNew, text});
            right -= w + 2;
        }
        const double w = fm.horizontalAdvance(moveLinkText(move, old)) + 8;
        out.append({QRectF(right - w, r.center().y() - h / 2, w, h), m_meta[block].path, move, old ? MoveToLink : MoveFromLink});
    };
    if (m_splitWidth > 0 && m_splitRows.contains(block)) {
        link(true, splitRightX() - kSplitMiddle * charWidth() - 4);
        link(false, viewport()->width() - 10);
    } else {
        link(true, viewport()->width() - 10);
        link(false, viewport()->width() - 10);
    }
    return out;
}

int DiffView::moveAt(const QPoint &pos, bool *old) const {
    const int b = cursorForPosition(pos).blockNumber();
    auto at = [&](bool isOld) {
        const int move = blockMove(b, isOld);
        if (move >= 0 && old) *old = isOld;
        return move;
    };
    if (m_splitRows.contains(b)) {
        const bool right = pos.x() >= splitRightX() - charWidth() * kSplitMiddle / 2;
        return at(!right);
    }
    const int o = at(true);
    return o >= 0 ? o : at(false);
}

QRectF DiffView::moveLink(int move, bool old) const {
    for (const Button &b : visibleButtons())
        if (b.hunk == move && b.action == (old ? MoveToLink : MoveFromLink)) return b.rect;
    return {};
}

QRectF DiffView::moveCompareLink(int move, bool old) const {
    for (const Button &b : visibleButtons())
        if (b.hunk == move && b.action == (old ? MoveCompareOld : MoveCompareNew)) return b.rect;
    return {};
}


DiffResult DiffView::moveDiff(int move) const {
    DiffResult out;
    if (move < 0 || move >= m_moves.size()) return out;
    const MovedBlock &mb = m_moves[move];
    const FileDiff &of = m_lastResult.files[mb.oldFile], &nf = m_lastResult.files[mb.newFile];
    const int oldNo = lineNumberAt(of, mb.oldLine, true), newNo = lineNumberAt(nf, mb.newLine, false);
    FileDiff f;
    f.oldPath = of.path();
    f.newPath = nf.path();
    auto place = [&](const FileDiff &file, int line) {
        return mb.oldFile == mb.newFile ? tr("line %1").arg(line) : QStringLiteral("%1:%2").arg(file.path()).arg(line);
    };
    f.title = tr("Moved from %1 to %2").arg(place(of, oldNo), place(nf, newNo));
    f.lines << QStringLiteral("@@ -%1,%2 +%3,%4 @@").arg(oldNo).arg(mb.oldLength).arg(newNo).arg(mb.newLength);
    int o = 0, n = 0;
    auto removed = [&](int to) {
        for (; o < to; ++o) f.lines << QLatin1Char('-') + of.lines[mb.oldLine + o].mid(1);
    };
    auto added = [&](int to) {
        for (; n < to; ++n) f.lines << QLatin1Char('+') + nf.lines[mb.newLine + n].mid(1);
    };
    // The lines between those the same in both places as removed and added ones.
    QList<QPair<int, int>> same = mb.same;
    if (!mb.edited && same.isEmpty())
        for (int k = 0; k < qMin(mb.oldLength, mb.newLength); ++k) same.append({k, k});
    for (const auto &[so, sn] : std::as_const(same)) {
        removed(so);
        added(sn);
        f.lines << QLatin1Char(' ') + nf.lines[mb.newLine + sn].mid(1);   // the same, but for the indentation
        o = so + 1;
        n = sn + 1;
    }
    removed(mb.oldLength);
    added(mb.newLength);
    out.files << f;
    return out;
}

bool DiffView::showMoveDiff(int move, bool old) {
    if (move < 0 || move >= m_moves.size()) return false;
    if (!m_moveDiff) {
        m_moveDiff = new QFrame(this, Qt::Popup);
        m_moveDiff->setObjectName(QStringLiteral("moveDiff"));
        m_moveDiff->setFrameShape(QFrame::StyledPanel);
        auto *l = new QVBoxLayout(m_moveDiff);
        l->setContentsMargins(1, 1, 1, 1);
        m_moveDiffView = new DiffView;
        m_moveDiffView->setObjectName(QStringLiteral("moveDiffView"));
        m_moveDiffView->setMarkMoved(false);
        l->addWidget(m_moveDiffView);
    }
    const DiffResult diff = moveDiff(move);
    // As wide as this view, less a margin; as tall as the lines, up to most of the view.
    const int lines = diff.files.isEmpty() ? 1 : int(diff.files[0].lines.size());
    const QFontMetrics fm(font());
    const int w = qMax(320, viewport()->width() - 24);
    const int h = qBound(fm.lineSpacing() * 4, fm.lineSpacing() * (lines + 3) + 8, qMax(fm.lineSpacing() * 6, height() * 3 / 4));
    QRectF link = moveCompareLink(move, old);
    if (link.isNull()) link = moveLink(move, old);
    QPoint at = viewport()->mapToGlobal(QPoint(12, link.isNull() ? 0 : int(link.bottom()) + 4));
    if (const QScreen *s = screen()) {
        const QRect avail = s->availableGeometry();
        if (at.y() + h > avail.bottom() && !link.isNull())   // above the link instead
            at.setY(viewport()->mapToGlobal(QPoint(0, int(link.top()) - 4 - h)).y());
        at.setY(qBound(avail.top(), at.y(), qMax(avail.top(), avail.bottom() - h)));
        at.setX(qBound(avail.left(), at.x(), qMax(avail.left(), avail.right() - w)));
    }
    m_moveDiff->setGeometry(QRect(at, QSize(w, h)));
    m_moveDiff->show();
    m_moveDiffView->setSideBySide(m_sideBySide);
    m_moveDiffView->clearAll();
    m_moveDiffView->appendDiff(diff);
    m_moveDiffView->verticalScrollBar()->setValue(0);
    return true;
}

bool DiffView::goToMoveEnd(int move, bool fromOld) {
    if (move < 0 || move >= m_moveRows.size()) return false;
    if ((fromOld ? m_moveRows[move].newFirst : m_moveRows[move].oldFirst) < 0) {
        // Its other end is in a folded file: shown first.
        const MovedBlock &mb = m_moves[move];
        const QString path = m_lastResult.files[fromOld ? mb.newFile : mb.oldFile].id();
        if (isFolded(path)) setFolded(path, false);
        if (move >= m_moveRows.size()) return false;
    }
    const MoveRows &rows = m_moveRows[move];
    const int first = fromOld ? rows.newFirst : rows.oldFirst, last = fromOld ? rows.newLast : rows.oldLast;
    if (first < 0) return false;
    const QTextBlock fb = document()->findBlockByNumber(first), lb = document()->findBlockByNumber(last);
    if (!fb.isValid() || !lb.isValid()) return false;
    QTextCursor c(fb);
    c.setPosition(lb.position() + lb.length() - 1, QTextCursor::KeepAnchor);
    setTextCursor(c);
    // A few lines below the top, clear of the sticky file header.
    verticalScrollBar()->setValue(qMax(0, fb.firstLineNumber() - 3));
    return true;
}

// ---- Folded files -------------------------------------------------------------------------------

bool DiffView::foldable(const FileDiff &f) {
    if (f.submodule >= 0) return false;
    if (f.image && (!f.oldContents.isEmpty() || !f.newContents.isEmpty())) return true;
    for (const QString &l : f.lines)
        if (l.startsWith(QLatin1String("@@"))) return true;
    return false;
}

bool DiffView::foldedNow(const FileDiff &f) const {
    // (appendDiff() drops the folds set for another diff of the file.)
    if (const auto it = m_folds.constFind(f.id()); it != m_folds.cend()) return it->folded;
    return !foldReason(f).isEmpty();
}

QString DiffView::foldReason(const FileDiff &f) const {
    // A file shown alone is what is wanted.
    if (m_lastResult.files.size() < 2 || !f.title.isEmpty()) return {};
    if (DiffEngine::isGenerated(f)) return tr("Generated file");
    int added = 0, removed = 0;
    f.countChanges(&added, &removed);
    if (added + removed >= kFoldLines) return tr("Large diff");
    return {};
}

QList<DiffView::FileHeader::Chip> DiffView::sectionChips(const FileDiff &f) const {
    if (f.section < 0 || f.section >= m_lastResult.sections.size() || !f.inSubmodule.isEmpty()) return {};
    const DiffSection &s = m_lastResult.sections[f.section];
    if (s.label.isEmpty()) return {};
    if (f.status == QLatin1Char('?')) return {{tr("untracked"), tr("A file git didn't track yet")}};
    return {{s.label, s.tip}};
}

QString DiffView::sectionText(const DiffResult &diff, int section) {
    int files = 0, added = 0, removed = 0;
    for (const FileDiff &f : diff.files) {
        if (f.section != section || !f.inSubmodule.isEmpty()) continue;   // a submodule's files: under it
        ++files;
        if (f.submodule >= 0) continue;
        int a = 0, r = 0;
        f.countChanges(&a, &r);
        added += a;
        removed += r;
    }
    const QString title = diff.sections.value(section).title;
    if (files == 0) return title + QStringLiteral(" · ") + tr("no changes");
    QString text = title + QStringLiteral(" · ") + (files == 1 ? tr("1 file") : tr("%1 files").arg(files));
    if (added + removed > 0) text += QStringLiteral(", +%1 \u2212%2").arg(added).arg(removed);
    return text;
}

QColor DiffView::sectionBg() {
    const Settings &st = Settings::instance();
    return Settings::mix(st.bgColor, st.fgColor, Settings::darkTheme() ? 0.1 : 0.06);
}

QString DiffView::foldRowText(const FileDiff &f) const {
    int added = 0, removed = 0;
    f.countChanges(&added, &removed);
    const int n = added + removed;
    const QString what = n == 0 ? tr("Folded") : n == 1 ? tr("1 line changed") : tr("%L1 lines changed").arg(n);
    const QString reason = foldReason(f);
    return reason.isEmpty() ? what : reason + QStringLiteral(" · ") + what;
}

const FileDiff *DiffView::anyFile(const QString &path) const {
    for (const FileDiff &f : m_lastResult.files)
        if (f.id() == path) return &f;
    return nullptr;
}

bool DiffView::canFold(const QString &path) const {
    for (const FileHeader &h : m_fileStarts)
        if (h.path == path) return h.foldable;
    return false;
}

bool DiffView::isFolded(const QString &path) const {
    for (const FileHeader &h : m_fileStarts)
        if (h.path == path) return h.folded;
    return false;
}

bool DiffView::anyFolded(bool folded) const {
    for (const FileHeader &h : m_fileStarts)
        if (h.foldable && h.folded == folded) return true;
    return false;
}

void DiffView::setFolded(const QString &path, bool folded) {
    const FileDiff *f = anyFile(path);
    if (!m_hasResult || !f || !foldable(*f) || foldedNow(*f) == folded) return;
    // Folded from the sticky header, its file goes to the top; else what is in view stays.
    int start = -1;
    for (auto it = m_fileStarts.cbegin(); it != m_fileStarts.cend() && start < 0; ++it)
        if (it->path == path) start = it.key();
    const bool above = start >= 0 && start < firstVisibleBlock().blockNumber();
    m_folds.insert(path, {f->lines, folded});
    rerenderBody();
    if (above) scrollToFile(path);
}

void DiffView::setAllFolded(bool folded) {
    if (!m_hasResult) return;
    const QString top = fileAtTop();
    bool changed = false;
    for (const FileDiff &f : std::as_const(m_lastResult.files))
        if (foldable(f) && foldedNow(f) != folded) {
            m_folds.insert(f.id(), {f.lines, folded});
            changed = true;
        }
    if (!changed) return;
    rerenderBody();
    if (folded && !top.isEmpty()) scrollToFile(top);
}

QRectF DiffView::foldButton(const QString &path) const {
    FileHeader h;
    const QRectF sticky = stickyHeader(&h);
    if (!sticky.isNull() && h.path == path) {
        const auto b = foldButtonOf(sticky, h);
        return b ? b->rect : QRectF();
    }
    for (const Button &b : visibleButtons())
        if (b.action == FoldFileButton && b.path == path && (sticky.isNull() || !sticky.intersects(b.rect))) return b.rect;
    return {};
}

QRectF DiffView::unfoldButton(const QString &path) const {
    for (const Button &b : visibleButtons())
        if (b.action == UnfoldButton && b.path == path) return b.rect;
    return {};
}

// ---- Images -------------------------------------------------------------------------------------

namespace {

const char *const kImageModeLabels[] = {QT_TRANSLATE_NOOP("gitq::DiffView", "Side by side"),
                                        QT_TRANSLATE_NOOP("gitq::DiffView", "Onion skin"),
                                        QT_TRANSLATE_NOOP("gitq::DiffView", "Swipe")};

QString byteSize(qint64 n) {
    if (n < 1024) return QStringLiteral("%1 B").arg(n);
    if (n < 1024 * 1024) return QStringLiteral("%1 KB").arg(double(n) / 1024, 0, 'f', 1);
    return QStringLiteral("%1 MB").arg(double(n) / (1024 * 1024), 0, 'f', 1);
}

QString sizeText(const QSize &s) { return s.isValid() ? QStringLiteral("%1 × %2").arg(s.width()).arg(s.height()) : QString(); }

// Small images are shown enlarged (pixel by pixel), to tell their pixels apart.
double zoomFor(double height) { return height <= 0 ? 1 : height < 32 ? 4 : height < 64 ? 2 : 1; }

constexpr int kMaxImageArea = 360;      // height of the images' area, at most
const QSize kDecodeLimit(2400, 2 * kMaxImageArea);   // bigger images are decoded scaled down to this

} // namespace

void DiffView::addImageBlock(const FileDiff &f, const DiffLineInfo &meta) {
    ImageDiff img;
    img.path = f.path();
    const bool hasOld = f.status != QLatin1Char('A') && f.status != QLatin1Char('?');
    const bool hasNew = f.status != QLatin1Char('D');
    img.showOld = hasOld && m_mode != ShowNew;
    img.showNew = hasNew && m_mode != ShowOld;
    if (!img.showOld && !img.showNew) return;
    // Only the sizes for now (from the files' headers): the images are decoded when first shown.
    auto probe = [&](const QByteArray &data, QSize *size, QString *error) {
        if (data.isEmpty()) {
            *error = tr("too big to show");
            return false;
        }
        QBuffer buf;
        buf.setData(data);
        buf.open(QIODevice::ReadOnly);
        QImageReader reader(&buf);
        reader.setAutoTransform(true);
        if (!reader.canRead()) {
            *error = tr("not an image gitq can read");
            return false;
        }
        if (img.format.isEmpty()) img.format = QString::fromLatin1(reader.format()).toUpper();
        *size = reader.size();
        if (size->isValid() && reader.transformation().testFlag(QImageIOHandler::TransformationRotate90)) size->transpose();
        return true;
    };
    bool unsized = false;
    if (img.showOld) {
        img.oldBytes = f.oldContents.size();
        if (probe(f.oldContents, &img.oldSize, &img.oldError)) img.oldData = f.oldContents;
        unsized |= img.oldError.isEmpty() && !img.oldSize.isValid();
    }
    if (img.showNew) {
        img.newBytes = f.newContents.size();
        if (probe(f.newContents, &img.newSize, &img.newError)) img.newData = f.newContents;
        unsized |= img.newError.isEmpty() && !img.newSize.isValid();
    }
    if (unsized) decodeImages(img);   // a format that only tells its size once read
    const int h = qMax(img.hasOld() ? img.oldSize.height() : 0, img.hasNew() ? img.newSize.height() : 0);
    img.areaHeight = h <= 0 ? 40 : qMin(kMaxImageArea, int(h * zoomFor(h)));

    // A block of its own, one object as tall as the comparison; the view paints it.
    flushBody();
    const int index = int(m_images.size());
    m_images.append(img);
    QTextCursor cur(document());
    cur.movePosition(QTextCursor::End);
    if (!m_meta.isEmpty()) cur.insertBlock();
    QTextCharFormat fmt = plainFormat();
    fmt.setObjectType(kObjectType);
    fmt.setProperty(kKindProp, int(ImageObject));
    fmt.setProperty(kIndexProp, index);
    cur.insertText(QString(QChar::ObjectReplacementCharacter), fmt);
    m_imageBlocks.insert(int(m_meta.size()), index);
    m_meta.append(meta);
    m_style.append(HeaderStyle);   // not highlighted
    m_markLen.append(0);
}

void DiffView::decodeImages(ImageDiff &img) {
    if (img.decoded) return;
    img.decoded = true;
    const bool vector = img.format.startsWith(QLatin1String("SVG"));
    auto decode = [vector](QByteArray &data, QImage *out, QSize *size, QString *error) {
        if (data.isEmpty()) return;
        QBuffer buf(&data);
        buf.open(QIODevice::ReadOnly);
        QImageReader reader(&buf);
        reader.setAutoTransform(true);
        const QSize natural = reader.size();
        // Huge images are scaled down; drawings are drawn big enough to stay sharp when enlarged.
        if (natural.isValid() && (vector || natural.width() > kDecodeLimit.width() || natural.height() > kDecodeLimit.height()))
            reader.setScaledSize(natural.scaled(kDecodeLimit, Qt::KeepAspectRatio));
        *out = reader.read();
        if (out->isNull()) *error = reader.errorString();
        else if (!size->isValid()) *size = out->size();
        buf.close();
        data.clear();
    };
    decode(img.oldData, &img.oldImage, &img.oldSize, &img.oldError);
    decode(img.newData, &img.newImage, &img.newSize, &img.newError);
}

int DiffView::imageBlockHeight(int index) const {
    if (index < 0 || index >= m_images.size()) return 1;
    const double row = QFontMetricsF(buttonFont(), viewport()).height() + 8;
    return int(4 + 4 + row + 8 + m_images[index].areaHeight + 6 + row + 6 + 4);
}

DiffView::ImageLayout DiffView::imageLayout(const QRectF &r, const ImageDiff &img) const {
    ImageLayout l;
    const QFontMetricsF fm(buttonFont(), viewport());
    const double row = fm.height() + 8;
    const double margin = document()->documentMargin();
    l.panel = QRectF(margin + 4, r.top() + 4, qMax(160.0, viewport()->width() - 2 * margin - 12), imageBlockHeight(int(&img - m_images.constData())) - 8);
    l.toolbar = QRectF(l.panel.left() + 8, l.panel.top() + 4, l.panel.width() - 16, row);
    l.area = QRectF(l.panel.left() + 8, l.toolbar.bottom() + 8, l.panel.width() - 16, img.areaHeight);
    l.caption = QRectF(l.area.left(), l.area.bottom() + 6, l.area.width(), row);
    const bool both = img.hasOld() && img.hasNew();
    if (both) {
        double x = l.toolbar.left();
        for (int m = 0; m < 3; ++m) {
            const double w = fm.horizontalAdvance(tr(kImageModeLabels[m])) + 18;
            l.modes[m] = QRectF(x, l.toolbar.top() + 2, w, row - 4);
            x += w + 2;
        }
    }
    // Both versions at the same scale, so that their sizes compare.
    const QSize o = img.hasOld() ? img.oldSize : QSize(0, 0), n = img.hasNew() ? img.newSize : QSize(0, 0);
    const double uw = qMax(o.width(), n.width()), uh = qMax(o.height(), n.height());
    const int mode = both ? m_imageMode : ImageSideBySide;
    const bool two = both && mode == ImageSideBySide;
    const double boxW = two ? (l.area.width() - 16) / 2 : l.area.width();
    if (uw > 0 && uh > 0) l.scale = std::min({double(img.areaHeight) / uh, boxW / uw, zoomFor(uh)});
    auto place = [&](const QSize &size, double cx) {
        const QSizeF sz = QSizeF(size) * l.scale;
        return QRectF(cx - sz.width() / 2, l.area.center().y() - sz.height() / 2, sz.width(), sz.height());
    };
    if (two) {
        l.oldBox = place(o, l.area.left() + boxW / 2);
        l.newBox = place(n, l.area.right() - boxW / 2);
    } else {
        if (img.hasOld()) l.oldBox = place(o, l.area.center().x());
        if (img.hasNew()) l.newBox = place(n, l.area.center().x());
    }
    if (both && mode == ImageOnionSkin) {
        const double w = qMin(260.0, l.caption.width() - 160);
        l.slider = QRectF(l.caption.center().x() - w / 2, l.caption.center().y() - 3, w, 6);
    }
    return l;
}

void DiffView::paintImageDiff(QPainter *p, const QRectF &r, const ImageDiff &img) const {
    const Settings &st = Settings::instance();
    const ImageLayout l = imageLayout(r, img);
    const bool dark = Settings::darkTheme();
    const QColor panelBg = Settings::mix(st.bgColor, st.fgColor, dark ? 0.05 : 0.03);
    const QColor dim = Settings::mix(st.fgColor, panelBg, 0.4);
    p->save();
    p->setRenderHint(QPainter::Antialiasing, true);
    p->setPen(Settings::mix(panelBg, st.fgColor, 0.12));
    p->setBrush(panelBg);
    p->drawRoundedRect(l.panel.adjusted(0.5, 0.5, -0.5, -0.5), 6, 6);
    p->setFont(buttonFont());

    // The tool bar: the modes, or what the one version is; the format and the sizes.
    const bool both = !l.modes[0].isNull();
    for (int m = 0; m < 3; ++m)
        if (both) paintButton(p, Button{l.modes[m], img.path, m, ImageModeButton}, panelBg);
    if (!both) {
        QString what = !img.showOld ? (m_mode == ShowNew ? tr("New version") : tr("Added image"))
                       : !img.showNew ? (m_mode == ShowOld ? tr("Old version") : tr("Deleted image"))
                                      : tr("Image");
        p->setPen(st.fgColor);
        p->drawText(l.toolbar, Qt::AlignLeft | Qt::AlignVCenter, what);
    }
    QStringList info;
    if (!img.format.isEmpty()) info << img.format;
    auto sides = [&](const QString &o, const QString &n) {
        if (img.showOld && img.showNew && o != n) return QStringLiteral("%1 → %2").arg(o, n);
        return img.showNew ? n : o;
    };
    const QString dims = sides(sizeText(img.oldSize), sizeText(img.newSize));
    if (!dims.isEmpty()) info << dims;
    info << sides(byteSize(img.oldBytes), byteSize(img.newBytes));
    p->setPen(dim);
    p->drawText(l.toolbar, Qt::AlignRight | Qt::AlignVCenter, info.join(QStringLiteral("  ·  ")));

    // A checkerboard under each image, for its transparent parts.
    auto checker = [&](const QRectF &box) {
        const QColor a = dark ? QColor(0x3a, 0x3a, 0x3a) : QColor(0xff, 0xff, 0xff);
        const QColor b = dark ? QColor(0x2c, 0x2c, 0x2c) : QColor(0xe6, 0xe6, 0xe6);
        p->save();
        p->setClipRect(box, Qt::IntersectClip);
        p->fillRect(box, a);
        constexpr int cell = 8;
        for (double y = box.top(); y < box.bottom(); y += cell)
            for (double x = box.left() + (int((y - box.top()) / cell) % 2) * cell; x < box.right(); x += 2 * cell)
                p->fillRect(QRectF(x, y, cell, cell), b);
        p->restore();
    };
    auto draw = [&](const QImage &im, const QRectF &box, double opacity = 1.0) {
        if (im.isNull() || box.isEmpty()) return;
        p->save();
        // Enlarged pixels stay square; anything drawn smaller is smoothed.
        p->setRenderHint(QPainter::SmoothPixmapTransform, box.width() <= im.width() + 0.5);
        p->setOpacity(opacity);
        p->drawImage(box, im);
        p->restore();
    };
    auto frame = [&](const QRectF &box, const QColor &c) {
        p->save();
        p->setRenderHint(QPainter::Antialiasing, false);
        p->setPen(QPen(c, 1));
        p->setBrush(Qt::NoBrush);
        p->drawRect(box.adjusted(-1, -1, 0, 0));
        p->restore();
    };
    auto caption = [&](const QRectF &rr, Qt::Alignment align, const QString &text, const QColor &c) {
        p->setPen(c);
        p->drawText(rr, align | Qt::AlignVCenter, text);
    };
    const QColor oldC = st.diffOldColor, newC = st.diffNewColor;
    const QString oldName = tr("Old"), newName = tr("New");
    // A version that can't be shown says why.
    auto error = [&](const QString &what, const QString &why, const QRectF &where) {
        caption(where, Qt::AlignHCenter, tr("%1: can't show the image (%2)").arg(what, why), dim);
    };
    const int mode = both ? m_imageMode : ImageSideBySide;
    if (mode == ImageSideBySide) {
        const bool two = img.showOld && img.showNew;
        const double half = (l.area.width() - 16) / 2;
        const QRectF oldArea(l.area.left(), l.area.top(), two ? half : l.area.width(), l.area.height());
        const QRectF newArea(two ? l.area.right() - half : l.area.left(), l.area.top(), two ? half : l.area.width(), l.area.height());
        if (img.showOld) {
            if (!img.hasOld()) {
                error(oldName, img.oldError, oldArea);
            } else {
                checker(l.oldBox);
                draw(img.oldImage, l.oldBox);
                frame(l.oldBox, two ? oldC : dim);
            }
            caption(QRectF(oldArea.left(), l.caption.top(), oldArea.width(), l.caption.height()), Qt::AlignHCenter,
                    two ? QStringLiteral("%1  %2").arg(oldName, sizeText(img.oldSize)) : sizeText(img.oldSize), two ? oldC : dim);
        }
        if (img.showNew) {
            if (!img.hasNew()) {
                error(newName, img.newError, newArea);
            } else {
                checker(l.newBox);
                draw(img.newImage, l.newBox);
                frame(l.newBox, two ? newC : dim);
            }
            caption(QRectF(newArea.left(), l.caption.top(), newArea.width(), l.caption.height()), Qt::AlignHCenter,
                    two ? QStringLiteral("%1  %2").arg(newName, sizeText(img.newSize)) : sizeText(img.newSize), two ? newC : dim);
        }
    } else {
        const QRectF u = l.oldBox.united(l.newBox);
        checker(u);
        if (mode == ImageOnionSkin) {
            draw(img.oldImage, l.oldBox);
            draw(img.newImage, l.newBox, m_onion);
            frame(u, dim);
            // The slider: from the old version (left) to the new one (right).
            caption(QRectF(l.caption.left(), l.caption.top(), l.slider.left() - 10 - l.caption.left(), l.caption.height()),
                    Qt::AlignRight, oldName, oldC);
            caption(QRectF(l.slider.right() + 10, l.caption.top(), l.caption.right() - l.slider.right() - 10, l.caption.height()),
                    Qt::AlignLeft, newName, newC);
            p->setPen(Qt::NoPen);
            p->setBrush(Settings::mix(panelBg, st.fgColor, 0.2));
            p->drawRoundedRect(l.slider, 3, 3);
            p->setBrush(Settings::mix(oldC, newC, m_onion));
            const double hx = l.slider.left() + m_onion * l.slider.width();
            p->drawEllipse(QPointF(hx, l.slider.center().y()), 7, 7);
        } else {
            // Swipe: the new version, the old one over it left of the divider.
            draw(img.newImage, l.newBox);
            const double x = u.left() + m_swipe * u.width();
            p->save();
            p->setClipRect(QRectF(u.left() - 1, u.top() - 1, x - u.left() + 1, u.height() + 2));
            checker(u);
            draw(img.oldImage, l.oldBox);
            p->restore();
            frame(u, dim);
            p->setPen(QPen(st.fgColor, 2));
            p->drawLine(QPointF(x, u.top() - 4), QPointF(x, u.bottom() + 4));
            p->setPen(QPen(st.fgColor, 1));
            p->setBrush(panelBg);
            p->drawEllipse(QPointF(x, u.center().y()), 7, 7);
            caption(QRectF(u.left(), l.caption.top(), u.width(), l.caption.height()), Qt::AlignLeft, oldName, oldC);
            caption(QRectF(u.left(), l.caption.top(), u.width(), l.caption.height()), Qt::AlignRight, newName, newC);
        }
    }
    p->restore();
}

QRectF DiffView::imageBlockRect(int image) const {
    for (auto it = m_imageBlocks.cbegin(); it != m_imageBlocks.cend(); ++it) {
        if (it.value() != image) continue;
        const QTextBlock b = document()->findBlockByNumber(it.key());
        if (!b.isValid()) return {};
        const QRectF r = blockBoundingGeometry(b).translated(contentOffset());
        if (r.bottom() < 0 || r.top() > viewport()->height()) return {};
        return r;
    }
    return {};
}

void DiffView::dragImage(const QPointF &pos) {
    if (m_dragImage < 0 || m_dragImage >= m_images.size()) return;
    const QRectF r = imageBlockRect(m_dragImage);
    if (r.isNull()) return;
    const ImageLayout l = imageLayout(r, m_images[m_dragImage]);
    if (m_imageMode == ImageOnionSkin && !l.slider.isNull()) {
        m_onion = qBound(0.0, (pos.x() - l.slider.left()) / qMax(1.0, l.slider.width()), 1.0);
    } else if (m_imageMode == ImageSwipe) {
        const QRectF u = l.oldBox.united(l.newBox);
        m_swipe = qBound(0.0, (pos.x() - u.left()) / qMax(1.0, u.width()), 1.0);
    }
    viewport()->update();
}

void DiffView::setImageMode(int mode) {
    m_imageMode = qBound(0, mode, 2);
    Settings::instance().imageDiffMode = m_imageMode;
    viewport()->update();
}

QStringList DiffView::imagePaths() const {
    QStringList out;
    for (const ImageDiff &i : m_images) out << i.path;
    return out;
}

QRectF DiffView::imageModeButton(int image, int mode) const {
    const QRectF r = imageBlockRect(image);
    return r.isNull() || mode < 0 || mode > 2 ? QRectF() : imageLayout(r, m_images[image]).modes[mode];
}

QRectF DiffView::imageArea(int image) const {
    const QRectF r = imageBlockRect(image);
    return r.isNull() ? QRectF() : imageLayout(r, m_images[image]).area;
}

QRectF DiffView::imageSlider(int image) const {
    const QRectF r = imageBlockRect(image);
    return r.isNull() ? QRectF() : imageLayout(r, m_images[image]).slider;
}

namespace {
QString markdownModeLabel(int mode) { return mode ? DiffView::tr("Rendered") : DiffView::tr("Source"); }
} // namespace

QList<DiffView::Button> DiffView::headerButtons(const QRectF &r, const FileHeader &h) const {
    QList<Button> out;
    double right = r.right() - 10;
    if (!h.path.isEmpty() && m_viewed.contains(h.path)) {
        // The "Viewed" checkbox, at the right end.
        const QFontMetricsF fm(buttonFont(), viewport());
        const double height = qMin(r.height() - 8, fm.height() + 6);
        const double w = height + fm.horizontalAdvance(tr("Viewed")) + 14;
        out.append({QRectF(right - w, r.center().y() - height / 2, w, height), h.path, -1, ViewedButton});
        right -= w + 10;
    }
    if (h.actions) {
        for (const auto &[a, rect] : layoutButtons(viewport(), h.actions, false, right, r.center().y(), r.height() - 8)) {
            out.append({rect, h.path, -1, a});
            right = qMin(right, rect.left() - 12);
        }
    }
    if (h.markdown && !h.path.isEmpty()) {
        // The Source | Rendered switch: two segments, Rendered on the right.
        const QFontMetricsF fm(buttonFont(), viewport());
        const double height = qMin(r.height() - 8, fm.height() + 6);
        for (int mode : {1, 0}) {
            const double w = fm.horizontalAdvance(markdownModeLabel(mode)) + 18;
            out.append({QRectF(right - w, r.center().y() - height / 2, w, height), h.path, mode, MarkdownModeButton});
            right -= w + 2;
        }
    }
    return out;
}

void DiffView::setViewedFiles(const QHash<QString, int> &states) {
    if (states == m_viewed) return;
    m_viewed = states;
    viewport()->update();
}

QRectF DiffView::viewedButton(const QString &path) const {
    FileHeader h;
    const QRectF sticky = stickyHeader(&h);
    auto find = [&](const QList<Button> &list) {
        for (const Button &b : list)
            if (b.action == ViewedButton && b.path == path) return b.rect;
        return QRectF();
    };
    if (!sticky.isNull() && h.path == path) return find(headerButtons(sticky, h));
    for (const Button &b : visibleButtons())
        if (b.action == ViewedButton && b.path == path && (sticky.isNull() || !sticky.intersects(b.rect))) return b.rect;
    return {};
}

QList<DiffView::Button> DiffView::hunkButtons(const QRectF &r, const QString &path, int hunk, int actions) const {
    QList<Button> out;
    if (!actions || hunk < 0) return out;
    const double right = viewport()->width() - 10;
    for (const auto &[a, rect] : layoutButtons(viewport(), actions, true, right, r.center().y(), r.height() - 2))
        out.append({rect, path, hunk, a});
    return out;
}

QList<DiffView::Button> DiffView::visibleButtons() const {
    QList<Button> out;
    const QPointF offset = contentOffset();
    for (QTextBlock b = firstVisibleBlock(); b.isValid(); b = b.next()) {
        const QRectF r = blockBoundingGeometry(b).translated(offset);
        if (r.top() > viewport()->height()) break;
        const int n = b.blockNumber();
        if (auto fs = m_fileStarts.constFind(n); fs != m_fileStarts.cend()) {
            const QRectF bar(0, r.top(), viewport()->width(), r.height());
            out += headerButtons(bar, fs.value());
            if (auto c = copyButton(bar, fs.value())) out += *c;
            if (auto f = foldButtonOf(bar, fs.value())) out += *f;
        }
        if (auto ha = m_hunkActions.constFind(n); ha != m_hunkActions.cend() && n < m_meta.size())
            out += hunkButtons(r, m_meta[n].path, m_meta[n].hunk, ha.value());
        out += gapButtons(r, n);
        if (n == m_bannerBlock)
            if (const auto banner = bannerButton()) out += *banner;
        out += moveLinks(n, r);
        if (auto im = m_imageBlocks.constFind(n); im != m_imageBlocks.cend()) {
            const ImageLayout l = imageLayout(r, m_images[im.value()]);
            for (int m = 0; m < 3; ++m)
                if (!l.modes[m].isNull()) out.append({l.modes[m], m_images[im.value()].path, m, ImageModeButton});
        }
    }
    return out;
}

std::optional<DiffView::Button> DiffView::copyButton(const QRectF &r, const FileHeader &h) const {
    const QRectF rect = headerLayout(r, h).copy;
    if (rect.isNull() || h.path.isEmpty() || h.plainTitle) return std::nullopt;
    return Button{rect, h.path, -1, CopyPathButton};
}

std::optional<DiffView::Button> DiffView::foldButtonOf(const QRectF &r, const FileHeader &h) const {
    if (!h.foldable || h.path.isEmpty()) return std::nullopt;
    return Button{headerLayout(r, h).fold, h.path, h.folded ? 1 : 0, FoldFileButton};
}

QRectF DiffView::copyPathButton(const QString &path) const {
    FileHeader h;
    const QRectF sticky = stickyHeader(&h);
    if (!sticky.isNull() && h.path == path) {
        const auto b = copyButton(sticky, h);
        return b ? b->rect : QRectF();
    }
    for (const Button &b : visibleButtons())
        if (b.action == CopyPathButton && b.path == path && (sticky.isNull() || !sticky.intersects(b.rect))) return b.rect;
    return {};
}

QRectF DiffView::hunkButton(const QString &path, int hunk, int action) const {
    const int n = hunkBlock(path, hunk);
    const auto it = m_hunkActions.constFind(n);
    if (n < 0 || it == m_hunkActions.cend()) return {};
    const QRectF r = blockBoundingGeometry(document()->findBlockByNumber(n)).translated(contentOffset());
    for (const Button &b : hunkButtons(r, path, hunk, it.value()))
        if (b.action == action) return b.rect;
    return {};
}

std::optional<DiffView::Button> DiffView::buttonAt(const QPointF &pos) const {
    // While a staging operation runs only the copy buttons act.
    auto active = [this](const Button &b) -> std::optional<Button> {
        if (m_actionsBusy && !alwaysActive(b.action)) return std::nullopt;
        return b;
    };
    FileHeader h;
    const QRectF sticky = stickyHeader(&h);
    if (!sticky.isNull() && sticky.contains(pos)) {   // the sticky header covers what is under it
        for (const Button &b : headerButtons(sticky, h))
            if (b.rect.contains(pos)) return active(b);
        if (auto c = copyButton(sticky, h); c && c->rect.contains(pos)) return c;
        if (auto f = foldButtonOf(sticky, h); f && f->rect.contains(pos)) return f;
        return std::nullopt;
    }
    for (const Button &b : visibleButtons())
        if (b.rect.contains(pos)) return active(b);
    return std::nullopt;
}

void DiffView::setActionsBusy(const QStringList &files, const QString &hunkFile, int hunk) {
    m_actionsBusy = true;
    m_busyFiles = QSet<QString>(files.cbegin(), files.cend());
    m_busyHunkFile = hunkFile;
    m_busyHunk = hunk;
    m_pressedButton.reset();
    m_hoverButton = {};
    viewport()->setCursor(Qt::IBeamCursor);
    viewport()->update();
}

void DiffView::clearActionsBusy() {
    if (!m_actionsBusy) return;
    m_actionsBusy = false;
    m_busyFiles.clear();
    m_busyHunkFile.clear();
    m_busyHunk = -1;
    viewport()->update();
}

bool DiffView::hiddenWhileBusy(const Button &b) const {
    if (!m_actionsBusy || alwaysActive(b.action)) return false;
    return m_busyFiles.contains(b.path) || (b.hunk >= 0 && b.hunk == m_busyHunk && b.path == m_busyHunkFile);
}

void DiffView::paintButton(QPainter *p, const Button &b, const QColor &base) const {
    const Settings &st = Settings::instance();
    const bool hover = b.rect == m_hoverButton;
    if (b.action == ImageModeButton || b.action == MarkdownModeButton) {
        // A segment of the image modes' / Markdown's switch: the current mode filled.
        const bool current = b.action == ImageModeButton ? b.hunk == m_imageMode : (b.hunk == 1) == markdownRendered();
        p->save();
        p->setRenderHint(QPainter::Antialiasing, true);
        p->setPen(Settings::mix(base, st.fgColor, 0.25));
        p->setBrush(current ? Settings::mix(base, st.diffHunkColor, 0.22) : hover ? Settings::mix(base, st.fgColor, 0.08) : base);
        const QRectF r = b.rect.adjusted(0.5, 0.5, -0.5, -0.5);
        p->drawRoundedRect(r, 4, 4);
        p->setFont(buttonFont());
        p->setPen(st.fgColor);
        p->drawText(b.rect, Qt::AlignCenter,
                    b.action == ImageModeButton ? tr(kImageModeLabels[qBound(0, b.hunk, 2)]) : markdownModeLabel(b.hunk));
        p->restore();
        return;
    }
    if (b.action == MoveFromLink || b.action == MoveToLink || b.action == MoveCompareOld || b.action == MoveCompareNew) {
        // A link in the run's colour, underlined when hovered.
        QFont f = buttonFont();
        f.setUnderline(hover);
        p->save();
        p->setFont(f);
        const bool old = b.action == MoveToLink || b.action == MoveCompareOld;
        p->setPen(movedColor(old));
        p->drawText(b.rect, Qt::AlignCenter, b.text.isEmpty() ? moveLinkText(b.hunk, old) : b.text);
        p->restore();
        return;
    }
    if (b.action == ViewedButton) {
        // A checkbox and its label, on a pill that is tinted once the file is viewed.
        const int state = m_viewed.value(b.path, NotViewed);
        const bool viewed = state == Viewed;
        const QColor accent = st.diffHunkColor;
        p->save();
        p->setRenderHint(QPainter::Antialiasing, true);
        const QRectF r = b.rect.adjusted(0.5, 0.5, -0.5, -0.5);
        p->setPen(Settings::mix(base, viewed ? accent : st.fgColor, hover ? 0.6 : 0.3));
        p->setBrush(viewed ? Settings::mix(base, accent, hover ? 0.3 : 0.2) : hover ? Settings::mix(base, st.fgColor, 0.08) : base);
        p->drawRoundedRect(r, r.height() * 0.3, r.height() * 0.3);
        const double s = qRound(b.rect.height() * 0.55);
        const QRectF box(b.rect.left() + 7, b.rect.center().y() - s / 2, s, s);
        p->setPen(QPen(viewed ? accent : Settings::mix(st.fgColor, base, 0.4), 1.2));
        p->setBrush(viewed ? accent : st.bgColor);
        p->drawRoundedRect(box, 2, 2);
        if (viewed) {
            QPen tick(Settings::darkTheme() ? st.bgColor : QColor(Qt::white), qMax(1.5, s / 7));
            tick.setCapStyle(Qt::RoundCap);
            tick.setJoinStyle(Qt::RoundJoin);
            p->setPen(tick);
            p->setBrush(Qt::NoBrush);
            const QPointF pts[3] = {box.topLeft() + QPointF(s * 0.22, s * 0.52), box.topLeft() + QPointF(s * 0.43, s * 0.72),
                                    box.topLeft() + QPointF(s * 0.78, s * 0.3)};
            p->drawPolyline(pts, 3);
        } else if (state == ChangedSinceViewed) {
            // Viewed before, changed since: a dot.
            p->setPen(Qt::NoPen);
            p->setBrush(accent);
            p->drawEllipse(box.center(), s * 0.2, s * 0.2);
        }
        p->setFont(buttonFont());
        p->setPen(st.fgColor);
        p->drawText(b.rect.adjusted(box.right() - b.rect.left() + 5, 0, 0, 0), Qt::AlignVCenter, tr("Viewed"));
        p->restore();
        return;
    }
    if (b.action == FoldFileButton) {
        // A chevron, dimmed: pointing right when folded (Button::hunk 1), down when not; hovered,
        // in the text colour on a tinted square.
        p->save();
        p->setRenderHint(QPainter::Antialiasing, true);
        if (hover) {
            p->setPen(Qt::NoPen);
            p->setBrush(Settings::mix(base, st.fgColor, 0.12));
            p->drawRoundedRect(b.rect, b.rect.height() * 0.25, b.rect.height() * 0.25);
        }
        const QPointF c = b.rect.center();
        const double a = b.rect.height() * 0.17;
        QPainterPath path;
        if (b.hunk == 1) {
            path.moveTo(c.x() - a * 0.6, c.y() - a * 1.2);
            path.lineTo(c.x() + a * 0.6, c.y());
            path.lineTo(c.x() - a * 0.6, c.y() + a * 1.2);
        } else {
            path.moveTo(c.x() - a * 1.2, c.y() - a * 0.6);
            path.lineTo(c.x(), c.y() + a * 0.6);
            path.lineTo(c.x() + a * 1.2, c.y() - a * 0.6);
        }
        QPen pen(hover ? st.fgColor : Settings::mix(st.fgColor, base, 0.35), qMax(1.5, b.rect.height() * 0.1));
        pen.setCapStyle(Qt::RoundCap);
        pen.setJoinStyle(Qt::RoundJoin);
        p->setPen(pen);
        p->setBrush(Qt::NoBrush);
        p->drawPath(path);
        p->restore();
        return;
    }
    if (b.action == CopyPathButton) {
        // Just the glyph, dimmed; hovered, in the text colour on a tinted square.
        if (hover) {
            p->save();
            p->setRenderHint(QPainter::Antialiasing, true);
            p->setPen(Qt::NoPen);
            p->setBrush(Settings::mix(base, st.fgColor, 0.12));
            p->drawRoundedRect(b.rect, b.rect.height() * 0.25, b.rect.height() * 0.25);
            p->restore();
        }
        const double inset = b.rect.height() * 0.08;
        drawGlyph(p, Glyph::Copy, b.rect.adjusted(inset, inset, -inset, -inset),
                  hover ? st.fgColor : Settings::mix(st.fgColor, base, 0.35));
        return;
    }
    const bool danger = b.action == DiscardAction || b.action == DeleteAction;
    const bool disabled = m_actionsBusy && !alwaysActive(b.action);   // a staging operation runs
    p->save();
    p->setRenderHint(QPainter::Antialiasing, true);
    p->setPen(Settings::mix(base, st.fgColor, disabled ? 0.12 : hover ? 0.4 : 0.25));
    p->setBrush(Settings::mix(base, hover ? (danger ? removedColor() : st.fgColor) : st.bgColor, hover ? 0.18 : 0.6));
    const QRectF r = b.rect.adjusted(0.5, 0.5, -0.5, -0.5);
    p->drawRoundedRect(r, r.height() * 0.3, r.height() * 0.3);
    p->setFont(buttonFont());
    const QColor fg = danger ? removedColor() : st.fgColor;
    p->setPen(disabled ? Settings::mix(fg, base, 0.6) : fg);
    p->drawText(b.rect, Qt::AlignCenter, b.text.isEmpty() ? actionLabel(b.action, b.hunk >= 0) : b.text);
    p->restore();
}

void DiffView::mouseMoveEvent(QMouseEvent *e) {
    if (m_dragImage >= 0) {
        dragImage(e->position());
        return;
    }
    if (!m_pressedButton) QPlainTextEdit::mouseMoveEvent(e);
    const auto b = buttonAt(e->position());
    const QRectF hover = b ? b->rect : QRectF();
    if (hover != m_hoverButton) {
        m_hoverButton = hover;
        viewport()->update();
    }
    viewport()->setCursor(b || !anchorAt(e->pos()).isEmpty() ? Qt::PointingHandCursor : Qt::IBeamCursor);
}

void DiffView::leaveEvent(QEvent *e) {
    if (!m_hoverButton.isNull()) {
        m_hoverButton = {};
        viewport()->update();
    }
    QPlainTextEdit::leaveEvent(e);
}

void DiffView::mouseReleaseEvent(QMouseEvent *e) {
    if (m_dragImage >= 0) {
        m_dragImage = -1;
        e->accept();
        return;
    }
    if (m_pressedButton) {
        const Button pressed = *m_pressedButton;
        m_pressedButton.reset();
        e->accept();
        const auto b = buttonAt(e->position());
        if (e->button() == Qt::LeftButton && b && b->path == pressed.path && b->hunk == pressed.hunk &&
            b->action == pressed.action) {
            if (b->action == CopyPathButton) {
                const QString path = FileDiff::pathOfId(b->path);
                copyText(path);
                emit statusMessage(tr("Copied path %1").arg(path), 3000);
            } else if (b->action == MoveFromLink || b->action == MoveToLink) {
                goToMoveEnd(b->hunk, b->action == MoveToLink);
            } else if (b->action == MoveCompareOld || b->action == MoveCompareNew) {
                showMoveDiff(b->hunk, b->action == MoveCompareOld);
            } else if (b->action == FoldFileButton) {
                setFolded(b->path, b->hunk != 1);
            } else if (b->action == UnfoldButton) {
                setFolded(b->path, false);
            } else if (b->action == ImageModeButton) {
                setImageMode(b->hunk);
            } else if (b->action == MarkdownModeButton) {
                setMarkdownRendered(b->hunk == 1);
            } else if (b->action == ViewedButton) {
                emit viewedToggled(b->path, m_viewed.value(b->path) != Viewed);
            } else if (isExpandButton(b->action)) {
                expandGap(b->path, b->hunk,
                          b->action == ExpandUpButton ? ExpandUp : b->action == ExpandDownButton ? ExpandDown : ExpandAll);
            } else if (b->action == FunctionButton) {
                expandFunction(b->path, b->hunk);
            } else if (b->action == FoldRenamesButton) {
                setFoldRenames(!foldRenames());
            } else if (b->hunk >= 0) {
                emit hunkActionRequested(b->path, b->hunk, b->action);
            } else {
                emit fileActionRequested(b->path, b->action);
            }
        }
        return;
    }
    QPlainTextEdit::mouseReleaseEvent(e);
    if (e->button() != Qt::LeftButton || textCursor().hasSelection()) return;
    QString href = anchorAt(e->pos());
    if (href.startsWith(QLatin1String("commit:"))) {
        emit commitLinkActivated(Oid::fromHex(href.mid(7)));
    } else if (href.startsWith(QLatin1String("copy:"))) {
        copyText(href.mid(5));
        emit statusMessage(tr("Copied commit ID %1").arg(href.mid(5)), 3000);
    } else if (href.startsWith(QLatin1String("subcommit:"))) {
        const QString rest = href.mid(10);
        const int colon = int(rest.indexOf(QLatin1Char(':')));
        emit submoduleOpenRequested(QUrl::fromPercentEncoding(rest.mid(colon + 1).toLatin1()),
                                    colon > 0 ? Oid::fromHex(rest.left(colon)) : Oid());
    }
}

void DiffView::contextMenuEvent(QContextMenuEvent *e) {
    emit diffContextMenu(lineInfoAt(e->pos()), e->globalPos());
}

} // namespace gitq

#include "DiffView.moc"
