// Rendering Markdown line by line, for the diff pane: each line of a file becomes one line of
// display text with the markup taken out (heading marks, emphasis marks, link targets, table pipes)
// and spans saying how its parts are to look. Lines are rendered in the context of the whole
// file (inside a code block, a list, a quote, a table), but the result keeps the file's lines, so
// that a diff of the file can be shown rendered with its line numbers and hunks.
//
// Block structure (CommonMark containers and leaf blocks, GitHub tables) is worked out here;
// inline formatting (emphasis, code, links, pictures, entities) by Qt's Markdown reader.
#pragma once

#include <QList>
#include <QSet>
#include <QSize>
#include <QString>
#include <QStringList>
#include <functional>

namespace gitq::Markdown {

enum class Block : quint8 {
    Blank,
    Paragraph,        // a paragraph's line (also a list item's lines after its first)
    ListItem,         // the line starting a list item (its marker in the prefix)
    Heading,          // ATX heading, or a line of a setext heading's text
    SetextUnderline,  // the "===" / "---" under a setext heading
    Fence,            // a code fence's opening or closing line
    Code,             // a line of a fenced or indented code block
    Rule,             // thematic break
    TableHeader,
    TableDelimiter,
    TableRow,
    Html,             // a line of an HTML block: tags taken out, pictures shown
    LinkDefinition,   // [id]: target
    FrontMatter,      // YAML front matter between "---" lines at the top
};

// Code, tables and front matter are shown in the monospace font, the rest in the UI font.
bool isMonospace(Block b);

enum SpanKind : quint8 {
    Bold,
    Italic,
    Strike,
    Code,      // inline code
    Link,      // target: the URL
    Picture,   // target: the picture's source as written; one U+FFFC, or its alt text if it can't be shown
    Marker,    // list bullet, number or task box in the prefix
    Dim,       // a fence's language, comments, link definitions, front matter
    Border,    // table borders
    Label,     // a GitHub alert's kind ("Note", "Warning", ...)
};

struct Span {
    int start = 0, len = 0;
    SpanKind kind = Bold;
    QString target;   // Link: URL; Picture: source
    QString alt;      // Picture: alternative text
    QSize size;       // Picture: <img width / height> (0: not given)
    bool missing = false;   // Picture: shown as its alt text
};

struct Line {
    QString text;              // as shown: the prefix (indentation, list marker), then the content
    Block block = Block::Blank;
    int heading = 0;           // Heading: 1 to 6
    bool underline = false;    // a level 1 or 2 heading: a rule under it
    int prefix = 0;            // leading characters (monospace columns) before the content
    QList<int> quoteBars;      // columns of the prefix where a quote's bar is drawn
    QString language;          // Code and Fence: the fence's language ("cpp"), if any
    QList<Span> spans;         // positions in `text`
};

// Whether a picture's source can be shown (otherwise its alt text stands for it).
using PictureCheck = std::function<bool(const QString &source)>;

// Renders the lines of a Markdown file: one Line per line of `lines`, always. Inline formatting
// is worked out for the paragraphs, headings and tables that touch a line of `wanted` (0-based;
// all lines if empty) and for every heading; the other lines keep their text as it is.
QList<Line> render(const QStringList &lines, const QSet<int> &wanted = {}, const PictureCheck &canShow = {});

} // namespace gitq::Markdown
