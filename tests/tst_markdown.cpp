// Rendering Markdown line by line for the diff pane.
#include "ui/Markdown.h"

#include <QDir>
#include <QFile>
#include <QTest>

using namespace gitq;
using namespace gitq::Markdown;

class TestMarkdown : public QObject {
    Q_OBJECT

    static QList<Line> md(const QString &text, const PictureCheck &canShow = {}) {
        QStringList lines = text.split(QLatin1Char('\n'));
        if (!lines.isEmpty() && lines.last().isEmpty()) lines.removeLast();
        const QList<Line> out = render(lines, {}, canShow);
        if (out.size() != lines.size()) qFatal("%d lines rendered from %d", int(out.size()), int(lines.size()));
        return out;
    }
    // The texts of the spans of `kind` on a line, in order.
    static QStringList spans(const Line &l, SpanKind kind) {
        QStringList out;
        for (const Span &s : l.spans)
            if (s.kind == kind) out << l.text.mid(s.start, s.len);
        return out;
    }
    static const Span *span(const Line &l, SpanKind kind) {
        for (const Span &s : l.spans)
            if (s.kind == kind) return &s;
        return nullptr;
    }
    // Every span stays in its line's text.
    static bool spansInside(const QList<Line> &lines) {
        for (const Line &l : lines)
            for (const Span &s : l.spans)
                if (s.start < 0 || s.len < 0 || s.start + s.len > l.text.size()) return false;
        return true;
    }

private slots:
    void headings() {
        const auto l = md("# Title #\n## Sub *it*\n###### six\n#nope\n\nSetext\n===\nTwo\nlines\n---\n");
        QCOMPARE(l[0].text, QString("Title"));
        QCOMPARE(l[0].block, Block::Heading);
        QCOMPARE(l[0].heading, 1);
        QVERIFY(l[0].underline);
        QCOMPARE(l[1].text, QString("Sub it"));
        QCOMPARE(l[1].heading, 2);
        QCOMPARE(spans(l[1], Italic), QStringList{"it"});
        QCOMPARE(l[2].heading, 6);
        QVERIFY(!l[2].underline);
        QCOMPARE(l[3].block, Block::Paragraph);   // no space after '#'
        QCOMPARE(l[3].text, QString("#nope"));
        QCOMPARE(l[5].block, Block::Heading);
        QCOMPARE(l[5].heading, 1);
        QCOMPARE(l[6].block, Block::SetextUnderline);
        QVERIFY(!l[5].underline);   // its underline row is drawn as a rule instead
        QCOMPARE(l[7].block, Block::Heading);   // a heading of two lines
        QCOMPARE(l[7].heading, 2);
        QCOMPARE(l[8].block, Block::Heading);
        QCOMPARE(l[9].block, Block::SetextUnderline);
    }

    void inlineFormatting() {
        const auto l = md("Some **bold** and *it* and ~~gone~~ and `a*b` and [link](https://x.org/a) &amp; \\*.\n");
        QCOMPARE(l[0].text, QString("Some bold and it and gone and a*b and link & *."));
        QCOMPARE(spans(l[0], Bold), QStringList{"bold"});
        QCOMPARE(spans(l[0], Italic), QStringList{"it"});
        QCOMPARE(spans(l[0], Strike), QStringList{"gone"});
        QCOMPARE(spans(l[0], Code), QStringList{"a*b"});
        QCOMPARE(spans(l[0], Link), QStringList{"link"});
        QCOMPARE(span(l[0], Link)->target, QString("https://x.org/a"));
        QVERIFY(spansInside(l));
    }

    void acrossLines() {
        // A paragraph is read whole: emphasis and links may cross a line break; each line keeps
        // its own text.
        const auto l = md("Start **bold\ncontinues** here and [a\nlink][ref] too.\n\n[ref]: https://example.com\n");
        QCOMPARE(l[0].text, QString("Start bold"));
        QCOMPARE(spans(l[0], Bold), QStringList{"bold"});
        QCOMPARE(l[1].text, QString("continues here and a"));
        QCOMPARE(spans(l[1], Bold), QStringList{"continues"});
        QCOMPARE(spans(l[1], Link), QStringList{"a"});
        QCOMPARE(l[2].text, QString("link too."));
        QCOMPARE(span(l[2], Link)->target, QString("https://example.com"));
        QCOMPARE(l[4].block, Block::LinkDefinition);
        QCOMPARE(spans(l[4], Dim), QStringList{"[ref]: https://example.com"});
    }

    void unsplittable() {
        // A code span across lines can't be split back into them: each line is read on its own.
        const auto l = md("`code\nspan` and **b**\nend <br> here\n");
        QCOMPARE(l.size(), 3);
        QCOMPARE(l[0].text, QString("`code"));
        QCOMPARE(spans(l[1], Bold), QStringList{"b"});
        QCOMPARE(l[2].text, QString("end   here"));
        QVERIFY(spansInside(l));
    }

    void lists() {
        const auto l = md("- one\n  more\n- two\n  1. first\n  2. second\n     - deep\n- [ ] todo\n- [x] done\n\n10. ten\n");
        QCOMPARE(l[0].block, Block::ListItem);
        QCOMPARE(l[0].text, QString("•  one"));
        QCOMPARE(l[0].prefix, 3);
        QCOMPARE(spans(l[0], Marker), QStringList{"•"});
        QCOMPARE(l[1].block, Block::Paragraph);
        QCOMPARE(l[1].text, QString("   more"));
        QCOMPARE(l[3].text, QString("   1. first"));
        QCOMPARE(spans(l[3], Marker), QStringList{"1."});
        QCOMPARE(l[5].text, QString("      ▪  deep"));
        QCOMPARE(l[6].text, QString("☐  todo"));
        QCOMPARE(l[7].text, QString("☑  done"));
        QCOMPARE(l[8].block, Block::Blank);
        QCOMPARE(l[9].text, QString("10. ten"));
        QCOMPARE(l[9].prefix, 4);
        QCOMPARE(l[4].block, Block::ListItem);   // a sibling item, not a lazy continuation of "first"
        QCOMPARE(l[4].text, QString("   2. second"));

        // Ordered items after the first: items of the same list, not lazy continuation lines.
        const auto o = md("1. Install it.\n2. Run `cmake`.\n3. Build:\n");
        for (int i = 0; i < 3; ++i) QCOMPARE(o[i].block, Block::ListItem);
        QCOMPARE(o[1].text, QString("2. Run cmake."));
        QCOMPARE(spans(o[1], Marker), QStringList{"2."});
        QCOMPARE(spans(o[2], Marker), QStringList{"3."});
        // But within a paragraph only "1." and non-empty bullets start a list.
        const auto p = md("Some text\n2. not a list\n");
        QCOMPARE(p[1].block, Block::Paragraph);
        QCOMPARE(p[1].text, QString("2. not a list"));
    }

    void quotes() {
        const auto l = md("> quoted *text*\nlazy line\n> > nested\n>\n> [!WARNING]\n> careful\n\nafter\n");
        QCOMPARE(l[0].text, QString("  quoted text"));
        QCOMPARE(l[0].quoteBars, QList<int>{0});
        QCOMPARE(l[1].quoteBars, QList<int>{0});   // lazy continuation
        QCOMPARE(l[1].text, QString("  lazy line"));
        QCOMPARE(l[2].quoteBars, (QList<int>{0, 2}));
        QCOMPARE(l[2].text, QString("    nested"));
        QCOMPARE(l[3].block, Block::Blank);
        QCOMPARE(l[3].quoteBars, QList<int>{0});
        QCOMPARE(l[4].text, QString("  Warning"));
        QCOMPARE(spans(l[4], Label), QStringList{"Warning"});
        QCOMPARE(l[5].text, QString("  careful"));
        QVERIFY(l[7].quoteBars.isEmpty());
    }

    void code() {
        const auto l = md("```cpp\nint *p = **q; // [x](y)\n\n```\n\n    indented *x*\n\n~~~\n```\n~~~\n");
        QCOMPARE(l[0].block, Block::Fence);
        QCOMPARE(l[0].text, QString("cpp"));
        QCOMPARE(l[0].language, QString("cpp"));
        QCOMPARE(l[1].block, Block::Code);
        QCOMPARE(l[1].text, QString("int *p = **q; // [x](y)"));   // not read as Markdown
        QVERIFY(l[1].spans.isEmpty());
        QCOMPARE(l[1].language, QString("cpp"));
        QCOMPARE(l[2].block, Block::Code);   // a blank line in a fence
        QCOMPARE(l[3].block, Block::Fence);
        QCOMPARE(l[3].text, QString());
        QCOMPARE(l[5].block, Block::Code);
        QCOMPARE(l[5].text, QString("indented *x*"));
        QCOMPARE(l[8].block, Block::Code);   // ``` inside a ~~~ fence
        QCOMPARE(l[9].block, Block::Fence);
        QVERIFY(isMonospace(Block::Code) && !isMonospace(Block::Paragraph));
    }

    void codeInList() {
        const auto l = md("1. step\n\n   ```sh\n   make\n   ```\n2. next\n");
        QCOMPARE(l[2].block, Block::Fence);
        QCOMPARE(l[3].block, Block::Code);
        QCOMPARE(l[3].text, QString("   make"));
        QCOMPARE(l[3].prefix, 3);
        QCOMPARE(l[5].block, Block::ListItem);
    }

    void tables() {
        const auto l = md("| Name | Size |  C  |\n|:-----|-----:|:---:|\n| **a** | 1 | x |\n| long name | 12345 | |\nafter\n");
        QCOMPARE(l[0].block, Block::TableHeader);
        QCOMPARE(l[1].block, Block::TableDelimiter);
        QCOMPARE(l[2].block, Block::TableRow);
        QCOMPARE(l[0].text, QString("│ Name      │  Size │ C │"));
        QCOMPARE(l[1].text, QString("├───────────┼───────┼───┤"));
        QCOMPARE(l[2].text, QString("│ a         │     1 │ x │"));
        QCOMPARE(l[3].text, QString("│ long name │ 12345 │   │"));
        QCOMPARE(spans(l[0], Bold), (QStringList{"Name", "Size", "C"}));
        QVERIFY(spans(l[2], Bold).contains("a"));
        QCOMPARE(spans(l[1], Border), QStringList{l[1].text});
        QCOMPARE(l[4].block, Block::Paragraph);
        QVERIFY(spansInside(l));
        // Not a table without its delimiter row.
        QCOMPARE(md("a | b\nc | d\n")[0].block, Block::Paragraph);
    }

    void rulesAndHtml() {
        const auto l = md("***\n- - -\n\n<p align=\"center\">\n  <img src=\"logo.png\" alt=\"Logo\" width=\"120\">\n  <b>Fast</b> &amp; small\n</p>\n\n<!-- a\ncomment -->\n<h2 align=center>Title</h2>\n");
        QCOMPARE(l[0].block, Block::Rule);
        QCOMPARE(l[1].block, Block::Rule);
        QCOMPARE(l[3].block, Block::Html);
        QCOMPARE(l[3].text, QString());
        QCOMPARE(l[4].text, QString(QChar(QChar::ObjectReplacementCharacter)));
        const Span *pic = span(l[4], Picture);
        QVERIFY(pic);
        QCOMPARE(pic->target, QString("logo.png"));
        QCOMPARE(pic->alt, QString("Logo"));
        QCOMPARE(pic->size, QSize(120, 0));
        QCOMPARE(l[5].text, QString("Fast & small"));
        QCOMPARE(spans(l[5], Bold), QStringList{"Fast"});
        QCOMPARE(l[8].text, QString("<!-- a"));
        QCOMPARE(spans(l[8], Dim), QStringList{"<!-- a"});
        QCOMPARE(spans(l[9], Dim), QStringList{"comment -->"});
        QCOMPARE(l[10].text, QString("Title"));
        QCOMPARE(l[10].heading, 2);
    }

    void pictures() {
        const PictureCheck canShow = [](const QString &src) { return src == QLatin1String("img/a.png"); };
        const auto l = md("See ![A](img/a.png) and ![Gone](img/b.png) and ![][x] and <img src=\"img/a.png\" height=\"20\">.\n\n[x]: https://h/c.svg\n", canShow);
        const QChar obj(QChar::ObjectReplacementCharacter);
        QCOMPARE(l[0].text, QString("See %1 and Gone and c.svg and %1.").arg(obj));
        QList<const Span *> pics;
        for (const Span &s : l[0].spans)
            if (s.kind == Picture) pics << &s;
        QCOMPARE(pics.size(), 4);
        QCOMPARE(pics[0]->target, QString("img/a.png"));
        QVERIFY(!pics[0]->missing);
        QCOMPARE(pics[1]->target, QString("img/b.png"));
        QVERIFY(pics[1]->missing);
        QCOMPARE(l[0].text.mid(pics[1]->start, pics[1]->len), QString("Gone"));
        QCOMPARE(pics[2]->target, QString("https://h/c.svg"));
        QCOMPARE(pics[3]->size, QSize(0, 20));
        QVERIFY(spansInside(l));
    }

    void frontMatter() {
        const auto l = md("---\ntitle: x\n---\n# Doc\n");
        QCOMPARE(l[0].block, Block::FrontMatter);
        QCOMPARE(l[1].block, Block::FrontMatter);
        QCOMPARE(l[1].text, QString("title: x"));
        QCOMPARE(l[2].block, Block::FrontMatter);
        QCOMPARE(l[3].block, Block::Heading);
        // A rule at the top without an end is no front matter.
        QCOMPARE(md("---\ntext\n")[0].block, Block::Rule);
    }

    void wantedOnly() {
        // Only the paragraphs touching the lines wanted are read; headings always.
        const QStringList lines = {"# Head *x*", "", "**a**", "", "**b**"};
        const auto l = render(lines, {4});
        QCOMPARE(l[0].text, QString("Head x"));
        QCOMPARE(l[2].text, QString("**a**"));
        QCOMPARE(l[4].text, QString("b"));
    }

    void crlfAndTabs() {
        const auto l = md("# Title\r\n-\titem\r\n");
        QCOMPARE(l[0].text, QString("Title"));
        QCOMPARE(l[1].block, Block::ListItem);
        QCOMPARE(l[1].text, QString("•  item"));
    }

    void ownDocs() {
        // This repository's own documents: a line for each line, spans inside the text.
        const QDir root(QStringLiteral(GITQ_SOURCE_DIR));
        QStringList files = {root.filePath("README.md")};
        for (const QString &f : root.entryList({"*.md"}, QDir::Files)) files << root.filePath(f);
        for (const QString &f : QDir(root.filePath("docs")).entryList({"*.md"}, QDir::Files)) files << root.filePath("docs/" + f);
        int checked = 0;
        for (const QString &path : files) {
            QFile f(path);
            if (!f.open(QIODevice::ReadOnly)) continue;
            QStringList lines = QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'));
            const QList<Line> out = render(lines);
            QCOMPARE(out.size(), lines.size());
            QVERIFY2(spansInside(out), qPrintable(path));
            ++checked;
        }
        QVERIFY(checked > 0);
    }
};

QTEST_MAIN(TestMarkdown)
#include "tst_markdown.moc"
