#include "ui/Markdown.h"

#include <QFont>
#include <QHash>
#include <QRegularExpression>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextFragment>
#include <QTextImageFormat>
#include <optional>

namespace gitq::Markdown {

bool isMonospace(Block b) {
    switch (b) {
    case Block::Fence:
    case Block::Code:
    case Block::TableHeader:
    case Block::TableDelimiter:
    case Block::TableRow:
    case Block::FrontMatter: return true;
    default: return false;
    }
}

namespace {

using RE = QRegularExpression;

// Tabs expanded to stops of 4 columns, as CommonMark measures indentation; a trailing CR dropped.
QString expandTabs(const QString &line) {
    const QString s = line.endsWith(QLatin1Char('\r')) ? line.chopped(1) : line;
    if (!s.contains(QLatin1Char('\t'))) return s;
    QString out;
    out.reserve(s.size() + 8);
    for (QChar c : s) {
        if (c == QLatin1Char('\t')) out += QString(4 - out.size() % 4, QLatin1Char(' '));
        else out += c;
    }
    return out;
}

int spacesAt(const QString &s, int from) {
    int i = from;
    while (i < s.size() && s[i] == QLatin1Char(' ')) ++i;
    return i - from;
}

bool isBlank(QStringView s) {
    for (QChar c : s)
        if (!c.isSpace()) return false;
    return true;
}

// A list item's marker at `pos` (after at most 3 spaces of indentation).
struct ListMarker {
    bool ok = false;
    bool ordered = false;
    int number = 0;
    QString text;    // as written: "-", "3.", "2)"
    int width = 0;   // columns from the marker to the item's content
    bool empty = false;
};

ListMarker listMarker(const QString &s, int pos) {
    ListMarker m;
    int i = pos;
    if (i < s.size() && (s[i] == QLatin1Char('-') || s[i] == QLatin1Char('+') || s[i] == QLatin1Char('*'))) {
        m.text = s[i];
        ++i;
    } else {
        int j = i;
        while (j < s.size() && j - i < 9 && s[j].isDigit()) ++j;
        if (j == i || j >= s.size() || (s[j] != QLatin1Char('.') && s[j] != QLatin1Char(')'))) return m;
        m.ordered = true;
        m.number = s.mid(i, j - i).toInt();
        m.text = s.mid(i, j - i + 1);
        i = j + 1;
    }
    if (i < s.size() && s[i] != QLatin1Char(' ')) return m;
    const int spaces = spacesAt(s, i);
    m.empty = isBlank(QStringView(s).mid(i));
    m.ok = true;
    m.width = int(m.text.size()) + (m.empty || spaces > 4 ? 1 : spaces);
    return m;
}

const RE &ruleRe() {
    static const RE re(QStringLiteral(R"(^ {0,3}([-*_])(?:[ \t]*\1){2,}[ \t]*$)"));
    return re;
}
const RE &atxRe() {
    static const RE re(QStringLiteral(R"(^ {0,3}(#{1,6})(?:[ \t]+(.*?))?[ \t]*$)"));
    return re;
}
const RE &fenceRe() {
    static const RE re(QStringLiteral(R"(^( {0,3})(`{3,}|~{3,})[ \t]*(.*)$)"));
    return re;
}
const RE &setextRe() {
    static const RE re(QStringLiteral(R"(^ {0,3}(=+|-+)[ \t]*$)"));
    return re;
}
const RE &delimiterRowRe() {
    static const RE re(QStringLiteral(R"(^ {0,3}\|?[ \t]*:?-+:?[ \t]*(?:\|[ \t]*:?-+:?[ \t]*)*\|?[ \t]*$)"));
    return re;
}
const RE &definitionRe() {
    static const RE re(QStringLiteral(R"(^ {0,3}\[[^\]]+\]:[ \t]*\S)"));
    return re;
}

const QSet<QString> &htmlBlockTags() {
    static const QSet<QString> tags = [] {
        QSet<QString> s;
        for (const char *t : {"address", "article", "aside", "base", "basefont", "blockquote", "body", "caption", "center",
                              "col", "colgroup", "dd", "details", "dialog", "dir", "div", "dl", "dt", "fieldset",
                              "figcaption", "figure", "footer", "form", "frame", "frameset", "h1", "h2", "h3", "h4", "h5",
                              "h6", "head", "header", "hr", "html", "iframe", "legend", "li", "link", "main", "menu",
                              "menuitem", "nav", "noframes", "ol", "optgroup", "option", "p", "param", "picture",
                              "search", "section", "source", "summary", "table", "tbody", "td", "tfoot", "th", "thead",
                              "title", "tr", "track", "ul", "pre", "script", "style", "textarea"})
            s.insert(QString::fromLatin1(t));
        return s;
    }();
    return tags;
}

// Whether `rest` starts an HTML block; `end`: what ends it ("-->", "</pre>"; empty: a blank line).
bool htmlBlockStart(const QString &rest, bool inParagraph, QString *end) {
    static const RE start(QStringLiteral(R"re(^ {0,3}<(!--|/?([A-Za-z][A-Za-z0-9-]*)(?=[\s/>]|$)))re"));
    static const RE wholeTag(QStringLiteral(R"(^ {0,3}</?[A-Za-z][A-Za-z0-9-]*(?:\s[^<>]*)?/?>[ \t]*$)"));
    const auto m = start.match(rest);
    if (!m.hasMatch()) return false;
    if (m.captured(1) == QLatin1String("!--")) {
        *end = QStringLiteral("-->");
        return true;
    }
    const QString tag = m.captured(2).toLower();
    if (tag == QLatin1String("pre") || tag == QLatin1String("script") || tag == QLatin1String("style") ||
        tag == QLatin1String("textarea")) {
        *end = QStringLiteral("</") + tag + QLatin1Char('>');
        return true;
    }
    end->clear();
    if (htmlBlockTags().contains(tag)) return true;
    return !inParagraph && wholeTag.match(rest).hasMatch();   // any other tag alone on its line
}

// Whether `rest` (container markers taken off) starts a block that ends a paragraph, i.e. is not
// a lazy continuation line of it.
// Whether a line starts a block instead of continuing a paragraph. `lazy`: some of the paragraph's
// containers did not match (the line would be a lazy continuation): then any list item starts,
// also an ordered one not starting at 1 or an empty one ("1. a" / "2. b" are items of one list).
bool interruptsParagraph(const QString &rest, bool lazy = false) {
    if (isBlank(rest)) return true;
    const int ind = spacesAt(rest, 0);
    if (ind >= 4) return false;
    const QChar c = rest[ind];
    if (c == QLatin1Char('>')) return true;
    if (atxRe().match(rest).hasMatch() || ruleRe().match(rest).hasMatch()) return true;
    if (fenceRe().match(rest).hasMatch()) return true;
    const ListMarker lm = listMarker(rest, ind);
    if (lm.ok && (lazy || (!lm.empty && (!lm.ordered || lm.number == 1)))) return true;
    QString end;
    return htmlBlockStart(rest, true, &end);
}

// ---- Inline formatting ----------------------------------------------------------------------

struct Inline {
    QString text;
    QList<Span> spans;
};

Span makeSpan(int start, int len, SpanKind kind) {
    Span s;
    s.start = start;
    s.len = len;
    s.kind = kind;
    return s;
}

// A text with one span (or two) over all of it.
Inline whole(const QString &text, SpanKind kind, std::optional<SpanKind> also = std::nullopt) {
    Inline in{text, {}};
    if (text.isEmpty()) return in;
    in.spans.append(makeSpan(0, int(text.size()), kind));
    if (also) in.spans.append(makeSpan(0, int(text.size()), *also));
    return in;
}

// Text Qt's reader would show as it is: nothing to parse.
bool plainInline(const QString &s) {
    static const RE special(QStringLiteral(R"([*_`\[\]<>&\\!~]|https?:|www\.|@)"));
    return !special.match(s).hasMatch();
}

// A paragraph line given to the reader on its own must not start a block of its own.
QString escapeLead(const QString &t) {
    static const RE ordered(QStringLiteral(R"(^(\d{1,9})([.)])(?=\s|$))"));
    static const RE blockLead(QStringLiteral(R"re(^(?:#{1,6}(?=\s|$)|>|[-+*](?=\s|$)|`{3,}|~{3,}|=+\s*$|-+\s*$|\+))re"));
    if (auto m = ordered.match(t); m.hasMatch()) return m.captured(1) + QLatin1Char('\\') + t.mid(m.capturedLength(1));
    if (blockLead.match(t).hasMatch() || ruleRe().match(t).hasMatch()) return QLatin1Char('\\') + t;
    return t;
}

QString htmlAttr(const QString &attrs, const QString &name) {
    const RE re(QStringLiteral(R"re(\b%1\s*=\s*(?:"([^"]*)"|'([^']*)'|([^\s>]+)))re").arg(name), RE::CaseInsensitiveOption);
    const auto m = re.match(attrs);
    if (!m.hasMatch()) return {};
    return m.capturedLength(1) ? m.captured(1) : m.capturedLength(2) ? m.captured(2) : m.captured(3);
}

QString decodeEntities(QString s) {
    if (!s.contains(QLatin1Char('&'))) return s;
    static const RE entity(QStringLiteral(R"(&(#[0-9]{1,7}|#[xX][0-9a-fA-F]{1,6}|[A-Za-z]+);)"));
    static const QHash<QString, QString> named = {{"amp", "&"},   {"lt", "<"},     {"gt", ">"},     {"quot", "\""},
                                                  {"apos", "'"},  {"nbsp", " "},   {"copy", "©"},   {"reg", "®"},
                                                  {"trade", "™"}, {"mdash", "—"},  {"ndash", "–"},  {"hellip", "…"},
                                                  {"middot", "·"}, {"bull", "•"}, {"rarr", "→"}, {"larr", "←"}};
    QString out;
    int last = 0;
    for (auto it = entity.globalMatch(s); it.hasNext();) {
        const auto m = it.next();
        const QString e = m.captured(1);
        QString rep;
        if (e.startsWith(QLatin1Char('#'))) {
            bool ok = false;
            const uint code = e.startsWith(QLatin1String("#x"), Qt::CaseInsensitive) ? e.mid(2).toUInt(&ok, 16) : e.mid(1).toUInt(&ok);
            if (ok && code > 0 && code <= 0x10FFFF) rep = QString::fromUcs4(reinterpret_cast<const char32_t *>(&code), 1);
        } else {
            rep = named.value(e);
        }
        if (rep.isEmpty()) continue;
        out += QStringView(s).mid(last, m.capturedStart() - last);
        out += rep;
        last = int(m.capturedEnd());
    }
    out += QStringView(s).mid(last);
    return out;
}

QString fileName(const QString &path) {
    const int slash = int(path.lastIndexOf(QLatin1Char('/')));
    return slash < 0 ? path : path.mid(slash + 1);
}

// A picture: U+FFFC if it can be shown, its alt text otherwise.
void appendPicture(Inline &in, const QString &source, const QString &alt, QSize size, const PictureCheck &canShow) {
    Span sp;
    sp.kind = Picture;
    sp.target = source;
    sp.alt = alt;
    sp.size = size;
    sp.start = int(in.text.size());
    if (!canShow || canShow(source)) {
        in.text += QChar(QChar::ObjectReplacementCharacter);
        sp.len = 1;
    } else {
        const QString shown = !alt.trimmed().isEmpty()        ? alt.trimmed()
                              : !fileName(source).isEmpty() ? fileName(source)
                                                            : QStringLiteral("?");
        in.text += shown;
        sp.len = int(shown.size());
        sp.missing = true;
    }
    in.spans.append(sp);
}

// Stands for an empty alt text: Qt's reader (6.4) leaves out pictures without one.
constexpr QChar kNoAlt(0xE000);

// <img> and <br> as Qt's reader handles them: a Markdown picture (its size in the title), a space.
// Pictures without alt text get a stand-in.
QString inlineHtmlForReader(const QString &s) {
    static const RE noAlt(QStringLiteral(R"((?<!\\)!\[\])"));
    QString out = s;
    if (out.contains(QLatin1String("![]"))) out.replace(noAlt, QStringLiteral("![") + kNoAlt + QLatin1Char(']'));
    if (!out.contains(QLatin1Char('<'))) return out;
    static const RE br(QStringLiteral(R"(<br\s*/?>)"), RE::CaseInsensitiveOption);
    static const RE img(QStringLiteral(R"(<img\b([^>]*)>)"), RE::CaseInsensitiveOption);
    out.replace(br, QStringLiteral(" "));
    QString res;
    int last = 0;
    for (auto it = img.globalMatch(out); it.hasNext();) {
        const auto m = it.next();
        res += QStringView(out).mid(last, m.capturedStart() - last);
        last = int(m.capturedEnd());
        const QString attrs = m.captured(1);
        const QString src = htmlAttr(attrs, QStringLiteral("src"));
        if (src.isEmpty()) continue;
        QString alt = htmlAttr(attrs, QStringLiteral("alt"));
        alt.replace(QLatin1Char('\\'), QLatin1String("\\\\"))
            .replace(QLatin1Char('['), QLatin1String("\\["))
            .replace(QLatin1Char(']'), QLatin1String("\\]"));
        if (alt.trimmed().isEmpty()) alt = kNoAlt;
        const int w = htmlAttr(attrs, QStringLiteral("width")).toInt(), h = htmlAttr(attrs, QStringLiteral("height")).toInt();
        res += QStringLiteral("![%1](<%2> \"gitq:%3x%4\")").arg(alt, src).arg(w).arg(h);
    }
    res += QStringView(out).mid(last);
    return res;
}

void appendFragment(Inline &in, const QString &text, const QTextCharFormat &fmt, const PictureCheck &canShow) {
    if (fmt.isImageFormat()) {
        const QTextImageFormat img = fmt.toImageFormat();
        const QString title = img.property(QTextFormat::ImageTitle).toString();
        QSize size(int(img.width()), int(img.height()));
        static const RE sized(QStringLiteral(R"(^gitq:(\d+)x(\d+)$)"));
        if (auto m = sized.match(title); m.hasMatch()) size = QSize(m.captured(1).toInt(), m.captured(2).toInt());
        QString alt = img.property(QTextFormat::ImageAltText).toString();
        alt.remove(kNoAlt);
        for (int i = 0; i < text.size(); ++i) appendPicture(in, img.name(), alt, size, canShow);
        return;
    }
    const int start = int(in.text.size()), len = int(text.size());
    in.text += text;
    if (len == 0) return;
    auto add = [&](SpanKind k, const QString &target = {}) {
        Span sp;
        sp.start = start;
        sp.len = len;
        sp.kind = k;
        sp.target = target;
        in.spans.append(sp);
    };
    if (fmt.fontWeight() > QFont::Normal) add(Bold);
    if (fmt.fontItalic()) add(Italic);
    if (fmt.fontStrikeOut()) add(Strike);
    if (fmt.fontFixedPitch() || fmt.fontFamilies().toStringList().contains(QStringLiteral("monospace"))) add(Code);
    if (fmt.isAnchor() && !fmt.anchorHref().isEmpty()) add(Link, fmt.anchorHref());
}

// Joins spans of a kind that follow each other (the reader splits text where any format changes).
void mergeSpans(QList<Span> &spans) {
    QList<Span> out;
    for (const Span &s : std::as_const(spans)) {
        bool merged = false;
        for (Span &o : out) {
            if (o.kind == s.kind && o.kind != Picture && o.target == s.target && o.start + o.len == s.start) {
                o.len += s.len;
                merged = true;
                break;
            }
        }
        if (!merged) out.append(s);
    }
    spans = out;
}

// The inline contents of a paragraph's lines rendered, one per line; none if the reader's result
// can't be split into the lines (a hard break in a code span, say).
std::optional<QList<Inline>> renderInline(QTextDocument &doc, const QStringList &contents, const QString &defs,
                                          const PictureCheck &canShow) {
    QList<Inline> out;
    bool plain = true;
    for (const QString &c : contents) plain = plain && plainInline(c);
    if (plain) {
        for (const QString &c : contents) out.append(Inline{c.trimmed(), {}});
        return out;
    }
    // The lines joined by hard breaks, so that each comes out as a line of its own.
    QString md;
    for (int i = 0; i < contents.size(); ++i) {
        const QString t = escapeLead(inlineHtmlForReader(contents[i]).trimmed());
        md += t;
        if (i + 1 == contents.size()) break;
        int backslashes = 0;
        for (int k = int(t.size()) - 1; k >= 0 && t[k] == QLatin1Char('\\'); --k) ++backslashes;
        if (backslashes % 2 == 0) md += QLatin1Char('\\');   // an odd number is a hard break already
        md += QLatin1Char('\n');
    }
    if (!defs.isEmpty()) md += QStringLiteral("\n\n") + defs;
    doc.setMarkdown(md, QTextDocument::MarkdownDialectGitHub);
    // A hard break is a block of its own (Qt 6.4) or a line separator in the block.
    out.append(Inline());
    for (QTextBlock b = doc.begin(); b.isValid(); b = b.next()) {
        if (b != doc.begin()) out.append(Inline());
        for (auto it = b.begin(); !it.atEnd(); ++it) {
            const QTextFragment f = it.fragment();
            const QStringList pieces = f.text().split(QChar::LineSeparator);
            for (int p = 0; p < pieces.size(); ++p) {
                if (p > 0) out.append(Inline());
                appendFragment(out.last(), pieces[p], f.charFormat(), canShow);
            }
        }
    }
    if (out.size() != contents.size()) return std::nullopt;
    for (Inline &in : out) mergeSpans(in.spans);
    return out;
}

// One line on its own if its paragraph couldn't be rendered; as it is if not even that.
Inline renderInlineLine(QTextDocument &doc, const QString &content, const QString &defs, const PictureCheck &canShow) {
    if (auto r = renderInline(doc, {content}, defs, canShow)) return r->first();
    return Inline{content.trimmed(), {}};
}

// A line of an HTML block: the tags taken out, pictures shown, a few inline tags styled.
Inline renderHtml(const QString &content, int *heading, const PictureCheck &canShow) {
    static const RE tagRe(QStringLiteral(R"(<!--.*?-->|<(/?)([A-Za-z][A-Za-z0-9-]*)([^>]*)>)"));
    Inline in;
    int bold = 0, italic = 0, code = 0;
    QString link;
    auto text = [&](const QString &t) {
        const QString s = decodeEntities(t);
        if (s.isEmpty()) return;
        const int start = int(in.text.size());
        in.text += s;
        auto add = [&](SpanKind k, const QString &target = {}) {
            Span sp;
            sp.start = start;
            sp.len = int(s.size());
            sp.kind = k;
            sp.target = target;
            in.spans.append(sp);
        };
        if (bold > 0) add(Bold);
        if (italic > 0) add(Italic);
        if (code > 0) add(Code);
        if (!link.isEmpty()) add(Link, link);
    };
    int last = 0;
    for (auto it = tagRe.globalMatch(content); it.hasNext();) {
        const auto m = it.next();
        text(content.mid(last, m.capturedStart() - last));
        last = int(m.capturedEnd());
        if (m.captured(2).isEmpty()) continue;   // a comment
        const bool close = !m.captured(1).isEmpty();
        const QString tag = m.captured(2).toLower();
        const int d = close ? -1 : 1;
        if (tag == QLatin1String("img") && !close) {
            const QString attrs = m.captured(3);
            const QString src = htmlAttr(attrs, QStringLiteral("src"));
            if (!src.isEmpty())
                appendPicture(in, src, htmlAttr(attrs, QStringLiteral("alt")),
                              QSize(htmlAttr(attrs, QStringLiteral("width")).toInt(), htmlAttr(attrs, QStringLiteral("height")).toInt()),
                              canShow);
        } else if (tag.size() == 2 && tag[0] == QLatin1Char('h') && tag[1] >= QLatin1Char('1') && tag[1] <= QLatin1Char('6')) {
            if (!close) *heading = tag[1].digitValue();
        } else if (tag == QLatin1String("b") || tag == QLatin1String("strong")) {
            bold = qMax(0, bold + d);
        } else if (tag == QLatin1String("i") || tag == QLatin1String("em")) {
            italic = qMax(0, italic + d);
        } else if (tag == QLatin1String("code") || tag == QLatin1String("kbd") || tag == QLatin1String("tt")) {
            code = qMax(0, code + d);
        } else if (tag == QLatin1String("a")) {
            link = close ? QString() : htmlAttr(m.captured(3), QStringLiteral("href"));
        }
    }
    text(content.mid(last));
    // Without the indentation of the HTML source.
    int lead = 0;
    while (lead < in.text.size() && in.text[lead].isSpace()) ++lead;
    if (lead > 0) {
        in.text.remove(0, lead);
        for (Span &s : in.spans) s.start -= lead;
    }
    while (!in.text.isEmpty() && in.text.back().isSpace()) in.text.chop(1);
    in.spans.removeIf([&](const Span &s) { return s.start < 0 || s.start >= in.text.size(); });
    for (Span &s : in.spans) s.len = qMin(s.len, int(in.text.size()) - s.start);
    mergeSpans(in.spans);
    return in;
}

// ---- Block structure ------------------------------------------------------------------------

struct Container {
    bool quote = false;
    int indent = 0;      // list item: columns its content is indented by
    int columns = 3;     // list item: columns of the prefix shown for it
    int startLine = -1;  // list item: the line with its marker
    QString shown;       // list item: the marker shown ("•", "3.", "☐")
};

// Matches the containers of a line: how many of `open` continue on it, and where its rest starts.
int matchContainers(const QString &s, const QList<Container> &open, int *pos) {
    int p = 0, matched = 0;
    for (; matched < open.size(); ++matched) {
        const Container &c = open[matched];
        if (c.quote) {
            const int sp = spacesAt(s, p);
            if (sp > 3 || p + sp >= s.size() || s[p + sp] != QLatin1Char('>')) break;
            p += sp + 1;
            if (p < s.size() && s[p] == QLatin1Char(' ')) ++p;
        } else {
            if (isBlank(QStringView(s).mid(p))) continue;
            if (spacesAt(s, p) < c.indent) break;
            p += c.indent;
        }
    }
    *pos = p;
    return matched;
}

struct Raw {
    Block block = Block::Blank;
    QString content;
    QString prefix;
    QList<int> bars;
    QList<QPair<int, int>> markers;   // in prefix: start, length
    int heading = 0;
    QString language;
    int para = -1;        // the paragraph (inline group) the line belongs to
    int table = -1;
    bool label = false;   // a GitHub alert's "[!NOTE]"
    bool comment = false; // an HTML comment's line
};

struct Table {
    int first = 0, last = 0;   // the header row and the last row
    QList<int> aligns;         // per column: -1 left, 0 centre, 1 right (a delimiter without colons: left)
};

QStringList splitCells(const QString &row) {
    QString t = row.trimmed();
    if (t.startsWith(QLatin1Char('|'))) t.remove(0, 1);
    if (t.endsWith(QLatin1Char('|')) && !t.endsWith(QLatin1String("\\|"))) t.chop(1);
    QStringList cells;
    QString cur;
    for (int i = 0; i < t.size(); ++i) {
        if (t[i] == QLatin1Char('\\') && i + 1 < t.size() && t[i + 1] == QLatin1Char('|')) {
            cur += QLatin1String("\\|");
            ++i;
        } else if (t[i] == QLatin1Char('|')) {
            cells << cur.trimmed();
            cur.clear();
        } else {
            cur += t[i];
        }
    }
    cells << cur.trimmed();
    return cells;
}

} // namespace

QList<Line> render(const QStringList &input, const QSet<int> &wanted, const PictureCheck &canShow) {
    const int n = int(input.size());
    QList<Raw> raws(n);
    QList<Table> tables;
    QStringList defs;
    int paras = 0;

    // Front matter: "---" on the first line, up to the next "---" or "...".
    int i0 = 0;
    if (n > 1 && expandTabs(input[0]).trimmed() == QLatin1String("---")) {
        for (int k = 1; k < qMin(n, 500); ++k) {
            const QString t = expandTabs(input[k]).trimmed();
            if (t != QLatin1String("---") && t != QLatin1String("...")) continue;
            for (int j = 0; j <= k; ++j) {
                raws[j].block = Block::FrontMatter;
                raws[j].content = expandTabs(input[j]);
            }
            i0 = k + 1;
            break;
        }
    }

    enum Leaf { NoLeaf, Para, Fenced, HtmlBlock, TableBlock };
    QList<Container> open;
    Leaf leaf = NoLeaf;
    int leafDepth = 0;          // containers open when the leaf started
    int paraStart = -1;         // first line of the paragraph
    QChar fenceChar;
    int fenceLen = 0, fenceIndent = 0;
    QString fenceLanguage, htmlEnd;
    bool delimiterNext = false;

    for (int i = i0; i < n; ++i) {
        const QString s = expandTabs(input[i]);
        Raw &raw = raws[i];
        int pos = 0;
        int matched = matchContainers(s, open, &pos);
        if (matched < open.size()) {
            // A lazy continuation line of a paragraph keeps every container.
            if (leaf == Para && !interruptsParagraph(s.mid(pos), true)) matched = int(open.size());
            else open.resize(matched);
        }
        if (leaf != NoLeaf && leafDepth > open.size()) leaf = NoLeaf;
        QString rest = s.mid(pos);

        if (leaf == Fenced) {
            const auto m = fenceRe().match(rest);
            if (m.hasMatch() && m.captured(2)[0] == fenceChar && m.capturedLength(2) >= fenceLen && m.captured(3).trimmed().isEmpty()) {
                raw.block = Block::Fence;
                leaf = NoLeaf;
            } else {
                raw.block = Block::Code;
                raw.content = rest.mid(qMin(fenceIndent, spacesAt(rest, 0)));
            }
            raw.language = fenceLanguage;
        } else if (leaf == HtmlBlock && (htmlEnd.isEmpty() ? !isBlank(rest) : true)) {
            raw.block = Block::Html;
            raw.content = rest;
            raw.comment = htmlEnd == QLatin1String("-->");
            if (!htmlEnd.isEmpty() && rest.contains(htmlEnd, Qt::CaseInsensitive)) leaf = NoLeaf;
        } else if (delimiterNext) {
            delimiterNext = false;
            raw.block = Block::TableDelimiter;
            raw.content = rest;
            raw.table = int(tables.size()) - 1;
            for (const QString &c : splitCells(rest)) {
                const bool l = c.startsWith(QLatin1Char(':')), r = c.endsWith(QLatin1Char(':'));
                tables.last().aligns << (l && r ? 0 : r ? 1 : -1);
            }
            tables.last().last = i;
        } else {
            if (leaf == HtmlBlock) leaf = NoLeaf;   // ended by this blank line
            // New containers.
            bool opened = false;
            for (;;) {
                if (isBlank(QStringView(rest))) break;
                const int ind = spacesAt(rest, 0);
                if (ind >= 4) break;
                if (rest[ind] == QLatin1Char('>')) {
                    Container c;
                    c.quote = true;
                    open.append(c);
                    pos += ind + 1;
                    if (pos < s.size() && s[pos] == QLatin1Char(' ')) ++pos;
                    rest = s.mid(pos);
                    opened = true;
                    continue;
                }
                if (ruleRe().match(rest).hasMatch()) break;
                if (leaf == Para && !opened && setextRe().match(rest).hasMatch()) break;
                const ListMarker lm = listMarker(rest, ind);
                if (!lm.ok) break;
                // An empty item, or a numbered one not starting at 1, can't interrupt a paragraph.
                if (leaf == Para && !opened && (lm.empty || (lm.ordered && lm.number != 1))) break;
                int depth = 0;
                for (const Container &c : std::as_const(open)) depth += !c.quote;
                Container c;
                c.indent = ind + lm.width;
                c.startLine = i;
                c.shown = lm.ordered   ? lm.text
                          : depth == 0 ? QStringLiteral("•")
                          : depth == 1 ? QStringLiteral("◦")
                                       : QStringLiteral("▪");
                c.columns = qMax(3, int(c.shown.size()) + 1);
                open.append(c);
                pos += lm.empty ? int(rest.size()) : qMin(int(rest.size()), ind + lm.width);
                rest = s.mid(pos);
                opened = true;
                // A task item: its box instead of the bullet.
                static const RE task(QStringLiteral(R"(^\[([ xX])\](?:\s+|$))"));
                if (const auto tm = task.match(rest); tm.hasMatch()) {
                    open.last().shown = tm.captured(1) == QLatin1String(" ") ? QStringLiteral("☐") : QStringLiteral("☑");
                    pos += int(tm.capturedLength());
                    rest = s.mid(pos);
                }
            }
            if (opened) leaf = NoLeaf;

            // The leaf block.
            const auto atx = atxRe().match(rest);
            const auto fence = fenceRe().match(rest);
            QString end;
            if (isBlank(QStringView(rest))) {
                raw.block = Block::Blank;
                if (leaf != Fenced) leaf = NoLeaf;
            } else if (leaf == TableBlock && rest.contains(QLatin1Char('|')) && !interruptsParagraph(rest)) {
                raw.block = Block::TableRow;
                raw.content = rest;
                raw.table = int(tables.size()) - 1;
                tables.last().last = i;
            } else if (leaf != Para && spacesAt(rest, 0) >= 4) {
                raw.block = Block::Code;
                raw.content = rest.mid(4);
                leaf = NoLeaf;
            } else if (atx.hasMatch()) {
                raw.block = Block::Heading;
                raw.heading = atx.capturedLength(1);
                QString t = atx.captured(2);
                static const RE closing(QStringLiteral(R"((?:^|[ \t]+)#+[ \t]*$)"));
                t.remove(closing);
                raw.content = t;
                raw.para = paras++;
                leaf = NoLeaf;
            } else if (fence.hasMatch() &&
                       !(fence.captured(2)[0] == QLatin1Char('`') && fence.captured(3).contains(QLatin1Char('`')))) {
                raw.block = Block::Fence;
                fenceChar = fence.captured(2)[0];
                fenceLen = fence.capturedLength(2);
                fenceIndent = fence.capturedLength(1);
                fenceLanguage = fence.captured(3).trimmed().section(QLatin1Char(' '), 0, 0);
                fenceLanguage.remove(QLatin1Char('{')).remove(QLatin1Char('}'));
                raw.language = fenceLanguage;
                raw.content = fenceLanguage;
                leaf = Fenced;
                leafDepth = int(open.size());
            } else if (leaf == Para && leafDepth == open.size() && matched == open.size() && setextRe().match(rest).hasMatch()) {
                // The paragraph above is a heading.
                const int level = rest.trimmed().startsWith(QLatin1Char('=')) ? 1 : 2;
                for (int k = paraStart; k < i; ++k)
                    if (raws[k].para == raws[i - 1].para) raws[k].heading = level;
                raw.block = Block::SetextUnderline;
                raw.heading = level;
                leaf = NoLeaf;
            } else if (ruleRe().match(rest).hasMatch()) {
                raw.block = Block::Rule;
                leaf = NoLeaf;
            } else if (htmlBlockStart(rest, leaf == Para, &end)) {
                raw.block = Block::Html;
                raw.content = rest;
                raw.comment = end == QLatin1String("-->");
                htmlEnd = end;
                const bool closed = !end.isEmpty() && rest.indexOf(end, rest.indexOf(QLatin1Char('<')) + 1, Qt::CaseInsensitive) >= 0;
                leaf = closed ? NoLeaf : HtmlBlock;
                leafDepth = int(open.size());
            } else if (leaf != Para && rest.contains(QLatin1Char('|')) && i + 1 < n && [&] {
                           // A table: this row, then a delimiter row with as many cells.
                           const QString next = expandTabs(input[i + 1]);
                           int np = 0;
                           if (matchContainers(next, open, &np) != open.size()) return false;
                           const QString nrest = next.mid(np);
                           return nrest.contains(QLatin1Char('|')) && delimiterRowRe().match(nrest).hasMatch() &&
                                  splitCells(nrest).size() == splitCells(rest).size();
                       }()) {
                raw.block = Block::TableHeader;
                raw.content = rest;
                Table t;
                t.first = t.last = i;
                tables.append(t);
                raw.table = int(tables.size()) - 1;
                delimiterNext = true;
                leaf = TableBlock;
                leafDepth = int(open.size());
            } else if (leaf != Para && definitionRe().match(rest).hasMatch()) {
                raw.block = Block::LinkDefinition;
                raw.content = rest.trimmed();
                defs << raw.content;
                leaf = NoLeaf;
            } else {
                raw.block = Block::Paragraph;
                raw.content = rest;
                static const RE alert(QStringLiteral(R"(^\s*\[!(NOTE|TIP|IMPORTANT|WARNING|CAUTION)\]\s*$)"), RE::CaseInsensitiveOption);
                bool inQuote = false;
                for (const Container &c : std::as_const(open)) inQuote = inQuote || c.quote;
                if (leaf != Para && inQuote && alert.match(rest).hasMatch()) {
                    raw.label = true;
                    raw.content = alert.match(rest).captured(1).toLower();
                    raw.content[0] = raw.content[0].toUpper();
                    leaf = NoLeaf;
                } else {
                    if (leaf != Para) {
                        leaf = Para;
                        leafDepth = int(open.size());
                        paraStart = i;
                        ++paras;
                    }
                    raw.para = paras - 1;
                }
            }
            // A list item started on this line marks it.
            if (!open.isEmpty() && !open.last().quote && open.last().startLine == i && raw.block == Block::Paragraph)
                raw.block = Block::ListItem;
        }

        // The prefix: quote bars, list markers, indentation.
        for (const Container &c : std::as_const(open)) {
            if (c.quote) {
                raw.bars << int(raw.prefix.size());
                raw.prefix += QLatin1String("  ");
            } else if (c.startLine == i) {
                raw.markers.append({int(raw.prefix.size()), int(c.shown.size())});
                raw.prefix += c.shown.leftJustified(c.columns);
            } else {
                raw.prefix += QString(c.columns, QLatin1Char(' '));
            }
        }
    }

    // Inline formatting: the paragraphs and tables shown, and every heading.
    QTextDocument doc;
    const QString defText = defs.join(QLatin1Char('\n'));
    QList<std::optional<Inline>> inl(n);
    QHash<int, QList<int>> paraLines;
    for (int i = 0; i < n; ++i)
        if (raws[i].para >= 0) paraLines[raws[i].para].append(i);
    for (auto it = paraLines.cbegin(); it != paraLines.cend(); ++it) {
        const QList<int> &idx = it.value();
        bool want = wanted.isEmpty();
        for (int i : idx) want = want || wanted.contains(i) || raws[i].heading > 0;
        if (!want) continue;
        QStringList contents;
        for (int i : idx) contents << raws[i].content;
        if (auto r = renderInline(doc, contents, defText, canShow)) {
            for (int k = 0; k < idx.size(); ++k) inl[idx[k]] = r->at(k);
        } else {
            for (int i : idx) inl[i] = renderInlineLine(doc, raws[i].content, defText, canShow);
        }
    }

    QList<Line> out(n);
    // Tables: cells rendered and padded to their column's width.
    for (const Table &t : std::as_const(tables)) {
        bool want = wanted.isEmpty();
        for (int i = t.first; i <= t.last && !want; ++i) want = wanted.contains(i);
        const int cols = int(t.aligns.size());
        if (!want || cols == 0) continue;
        QHash<int, QList<Inline>> cells;
        QList<int> widths(cols, 1);
        for (int i = t.first; i <= t.last; ++i) {
            if (raws[i].block == Block::TableDelimiter) continue;
            QStringList raw = splitCells(raws[i].content);
            raw.resize(cols);
            QList<Inline> row;
            for (int c = 0; c < cols; ++c) {
                row.append(renderInlineLine(doc, raw[c], defText, canShow));
                widths[c] = qMax(widths[c], int(row.last().text.size()));
            }
            cells.insert(i, row);
        }
        for (int i = t.first; i <= t.last; ++i) {
            Line &l = out[i];
            const Raw &raw = raws[i];
            QString text = raw.prefix;
            auto border = [&](const QString &b) {
                l.spans.append(makeSpan(int(text.size()), int(b.size()), Border));
                text += b;
            };
            if (raw.block == Block::TableDelimiter) {
                QString b = QStringLiteral("├");
                for (int c = 0; c < cols; ++c)
                    b += QString(widths[c] + 2, QChar(0x2500)) + (c + 1 < cols ? QStringLiteral("┼") : QStringLiteral("┤"));
                border(b);
            } else {
                border(QStringLiteral("│ "));
                const QList<Inline> &row = cells[i];
                for (int c = 0; c < cols; ++c) {
                    const Inline &cell = row[c];
                    const int pad = widths[c] - int(cell.text.size());
                    const int before = t.aligns[c] > 0 ? pad : t.aligns[c] == 0 ? pad / 2 : 0;
                    text += QString(before, QLatin1Char(' '));
                    const int at = int(text.size());
                    text += cell.text;
                    for (Span sp : cell.spans) {
                        sp.start += at;
                        l.spans.append(sp);
                    }
                    if (raw.block == Block::TableHeader && !cell.text.isEmpty()) l.spans.append(makeSpan(at, int(cell.text.size()), Bold));
                    text += QString(pad - before, QLatin1Char(' '));
                    border(c + 1 < cols ? QStringLiteral(" │ ") : QStringLiteral(" │"));
                }
            }
            l.text = text;
        }
    }

    for (int i = 0; i < n; ++i) {
        const Raw &raw = raws[i];
        Line &l = out[i];
        l.block = raw.block;
        l.heading = raw.heading;
        if (raw.block == Block::Paragraph && raw.heading > 0) l.block = Block::Heading;   // a setext heading's text
        l.prefix = int(raw.prefix.size());
        l.quoteBars = raw.bars;
        l.language = raw.language;
        if (raw.table >= 0 && !l.text.isEmpty()) continue;   // done above
        auto content = [&](const Inline &in) {
            l.text = raw.prefix + in.text;
            for (Span sp : in.spans) {
                sp.start += l.prefix;
                l.spans.append(sp);
            }
        };
        switch (raw.block) {
        case Block::Blank:
        case Block::Rule:
        case Block::SetextUnderline: break;
        case Block::FrontMatter:
        case Block::LinkDefinition: content(whole(raw.content, Dim)); break;
        case Block::Fence: content(whole(raw.content, Dim)); break;
        case Block::Code: l.text = raw.prefix + raw.content; break;
        case Block::Html: {
            if (raw.comment) {
                const QString t = raw.content.trimmed();
                content(whole(t, Dim, Italic));
            } else {
                int heading = 0;
                content(renderHtml(raw.content, &heading, canShow));
                if (heading > 0) l.heading = heading;
            }
            break;
        }
        default:
            if (raw.label) content(whole(raw.content, Label));
            else if (inl[i]) content(*inl[i]);
            else l.text = raw.prefix + raw.content.trimmed();   // not shown: as it is
            break;
        }
        for (const auto &[start, len] : raw.markers) l.spans.append(makeSpan(start, len, Marker));
        // A level 1 or 2 heading's last line (a setext heading's underline is drawn as a rule).
        l.underline = l.block == Block::Heading && l.heading > 0 && l.heading <= 2 && raw.para >= 0 &&
                      (i + 1 >= n || (raws[i + 1].para != raw.para && raws[i + 1].block != Block::SetextUnderline));
        // Table rows not rendered (not shown): as they are.
        if (raw.table >= 0 && l.text.isEmpty()) l.text = raw.prefix + raw.content.trimmed();
    }
    return out;
}

} // namespace gitq::Markdown
