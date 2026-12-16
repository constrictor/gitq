#include "Settings.h"

#include <QFontDatabase>
#include <QGuiApplication>
#include <QPalette>
#include <QSettings>

namespace gitq {

namespace {

struct ColorDef {
    const char *key;
    QColor Settings::*member;
};

// Persisted colours.
const ColorDef kColors[] = {
    {"bg", &Settings::bgColor},
    {"fg", &Settings::fgColor},
    {"selectBg", &Settings::selectBgColor},
    {"diffOld", &Settings::diffOldColor},
    {"diffNew", &Settings::diffNewColor},
    {"diffHunk", &Settings::diffHunkColor},
    {"diffOldBg", &Settings::diffOldBg},
    {"diffNewBg", &Settings::diffNewBg},
    {"markBg", &Settings::markBgColor},
    {"headBg", &Settings::headBgColor},
    {"remoteBg", &Settings::remoteBgColor},
    {"tagBg", &Settings::tagBgColor},
    {"otherRefBg", &Settings::otherRefBgColor},
    {"fileSepBg", &Settings::fileSepBgColor},
    {"foundBg", &Settings::foundBgColor},
    {"currentSearchBg", &Settings::currentSearchBgColor},
    {"link", &Settings::linkColor},
};

// Defaults the current colours were derived from (for updateThemeColors()).
Settings &activeDefaults() {
    static Settings d;
    return d;
}

} // namespace

QColor Settings::mix(const QColor &a, const QColor &b, double t) {
    return QColor::fromRgbF(float(a.redF() * (1 - t) + b.redF() * t), float(a.greenF() * (1 - t) + b.greenF() * t),
                            float(a.blueF() * (1 - t) + b.blueF() * t));
}

bool Settings::darkTheme() {
    const QPalette pal = QGuiApplication::palette();
    return pal.color(QPalette::Base).lightness() < pal.color(QPalette::Text).lightness();
}

Settings Settings::themeDefaults() {
    Settings d;
    const QPalette pal = QGuiApplication::palette();
    // The selected commit: a tint of the desktop's selection colour, light enough for the normal
    // text, graph and ref labels to stay readable on it.
    const bool dark = darkTheme();
    d.selectBgColor = mix(dark ? pal.color(QPalette::Base) : d.bgColor, pal.color(QPalette::Highlight), dark ? 0.35 : 0.3);
    if (!dark) return d;
    d.bgColor = pal.color(QPalette::Base);
    d.fgColor = pal.color(QPalette::Text);
    d.graphColors = {QColor(0x4d, 0xa3, 0xff), QColor(0xff, 0x6b, 0x6b), QColor(0x51, 0xcf, 0x66),
                     QColor(0xb1, 0x97, 0xfc), QColor(0xff, 0xa9, 0x4d), QColor(0x3b, 0xc9, 0xdb),
                     QColor(0xf0, 0x65, 0xa8), QColor(0xc9, 0xa2, 0x7a)};
    d.diffOldColor = QColor(0xff, 0x7b, 0x72);
    d.diffNewColor = QColor(0x56, 0xd3, 0x64);
    d.diffHunkColor = QColor(0x6c, 0xa8, 0xff);
    d.diffOldBg = mix(d.bgColor, QColor(0xf8, 0x51, 0x49), 0.16);
    d.diffNewBg = mix(d.bgColor, QColor(0x2e, 0xa0, 0x43), 0.2);
    d.markBgColor = mix(d.bgColor, QColor(0x80, 0x80, 0xff), 0.3);
    d.fileSepBgColor = mix(d.bgColor, d.fgColor, 0.1);
    d.foundBgColor = QColor(0x80, 0x6c, 0x00);
    d.currentSearchBgColor = QColor(0xa8, 0x55, 0x00);
    d.linkColor = QColor(0x6c, 0xa8, 0xff);
    d.headBgColor = QColor(0x1f, 0x4b, 0x2e);
    d.remoteBgColor = QColor(0x55, 0x3a, 0x17);
    d.tagBgColor = QColor(0x52, 0x47, 0x12);
    d.otherRefBgColor = QColor(0x2f, 0x34, 0x63);
    return d;
}

Settings Settings::legacyDefaults() {
    Settings d;
    d.graphColors = {QColor(0x00, 0xff, 0x00), Qt::red, Qt::blue, Qt::magenta,
                     Qt::darkGray, QColor(0xa5, 0x2a, 0x2a), QColor(0xff, 0xa5, 0x00)};
    d.headBgColor = QColor(0x00, 0xff, 0x00);
    d.remoteBgColor = QColor(0xff, 0xdd, 0xaa);
    d.tagBgColor = Qt::yellow;
    d.otherRefBgColor = QColor(0xdd, 0xdd, 0xff);
    d.fileSepBgColor = QColor(0xaa, 0xaa, 0xaa);
    d.diffOldColor = QColor(0xc3, 0x00, 0x00);
    d.diffNewColor = QColor(0x00, 0x98, 0x00);
    d.diffHunkColor = Qt::blue;
    d.diffOldBg = QColor(0xff, 0xf3, 0xf3);
    d.diffNewBg = QColor(0xf0, 0xff, 0xf0);
    return d;
}

void Settings::updateThemeColors() {
    Settings &old = activeDefaults();
    Settings now = themeDefaults();
    for (const ColorDef &c : kColors)
        if (this->*c.member == old.*c.member) this->*c.member = now.*c.member;
    if (graphColors == old.graphColors) graphColors = now.graphColors;
    old = now;
}

Settings &Settings::instance() {
    static Settings s;
    return s;
}

void Settings::load() {
    QSettings q;
    mainFont = QFontDatabase::systemFont(QFontDatabase::GeneralFont);
    textFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    uiFont = QFontDatabase::systemFont(QFontDatabase::GeneralFont);
    auto font = [&](const char *key, QFont &f) {
        QString s = q.value(QLatin1String(key)).toString();
        if (!s.isEmpty()) f.fromString(s);
    };
    font("fonts/main", mainFont);
    font("fonts/text", textFont);
    font("fonts/ui", uiFont);

    q.beginGroup(QStringLiteral("prefs"));
    tabStop = q.value(QStringLiteral("tabStop"), tabStop).toInt();
    maxGraphWidth = q.value(QStringLiteral("maxGraphWidth"), maxGraphWidth).toInt();
    maxGraphPct = q.value(QStringLiteral("maxGraphPct"), maxGraphPct).toInt();
    showLocalChanges = q.value(QStringLiteral("showLocalChanges"), showLocalChanges).toBool();
    showUntracked = q.value(QStringLiteral("showUntracked"), showUntracked).toBool();
    commitSignOff = q.value(QStringLiteral("commitSignOff"), commitSignOff).toBool();
    autoSelect = q.value(QStringLiteral("autoSelect"), autoSelect).toBool();
    autoSelLen = q.value(QStringLiteral("autoSelLen"), autoSelLen).toInt();
    hideRemotes = q.value(QStringLiteral("hideRemotes"), hideRemotes).toBool();
    commitListMultiline = q.value(QStringLiteral("commitListMultiline"), commitListMultiline).toBool();
    limitDiffs = q.value(QStringLiteral("limitDiffs"), limitDiffs).toBool();
    showNearTags = q.value(QStringLiteral("showNearTags"), showNearTags).toBool();
    wrapDiff = q.value(QStringLiteral("wrapDiff"), wrapDiff).toBool();
    syntaxHighlighting = q.value(QStringLiteral("syntaxHighlighting"), syntaxHighlighting).toBool();
    markMoved = q.value(QStringLiteral("markMoved"), markMoved).toBool();
    imageDiffMode = qBound(0, q.value(QStringLiteral("imageDiffMode"), imageDiffMode).toInt(), 2);
    renderMarkdown = q.value(QStringLiteral("renderMarkdown"), renderMarkdown).toBool();
    sideBySide = q.value(QStringLiteral("sideBySide"), sideBySide).toBool();
    fileListMode = q.value(QStringLiteral("fileListMode"), q.value(QStringLiteral("groupFiles"), false).toBool() ? 1 : 0).toInt();
    diffContext = q.value(QStringLiteral("diffContext"), diffContext).toInt();
    ignoreSpace = q.value(QStringLiteral("ignoreSpace"), ignoreSpace).toBool();
    ignoreAllSpace = q.value(QStringLiteral("ignoreAllSpace"), ignoreAllSpace).toBool();
    ignoreSpaceAtEol = q.value(QStringLiteral("ignoreSpaceAtEol"), ignoreSpaceAtEol).toBool();
    ignoreBlankLines = q.value(QStringLiteral("ignoreBlankLines"), ignoreBlankLines).toBool();
    diffAlgorithm = qBound(0, q.value(QStringLiteral("diffAlgorithm"), diffAlgorithm).toInt(), 2);
    indentHeuristic = q.value(QStringLiteral("indentHeuristic"), indentHeuristic).toBool();
    whitespaceErrors = q.value(QStringLiteral("whitespaceErrors"), whitespaceErrors).toBool();
    foldRenames = q.value(QStringLiteral("foldRenames"), foldRenames).toBool();
    onlySelectedFiles = q.value(QStringLiteral("onlySelectedFiles"), onlySelectedFiles).toBool();
    wordDiff = q.value(QStringLiteral("wordDiff"), wordDiff).toInt();
    submoduleDiff = q.value(QStringLiteral("submoduleDiff"), submoduleDiff).toInt();
    dateFormat = q.value(QStringLiteral("dateFormat"), dateFormat).toString();
    relativeDates = q.value(QStringLiteral("relativeDates"), relativeDates).toBool();
    extDiffTool = q.value(QStringLiteral("extDiffTool"), extDiffTool).toString();
    maxRefs = q.value(QStringLiteral("maxRefs"), maxRefs).toInt();
    q.endGroup();

    // A stored colour equal to either theme's default counts as not customised (older versions
    // saved every colour).
    const Settings light;
    const Settings legacy = legacyDefaults();
    const Settings defs = themeDefaults();
    activeDefaults() = defs;
    // The dark theme's selection colour before it followed the desktop's (grey).
    const QColor oldDarkSelect = mix(defs.bgColor, defs.fgColor, 0.25);
    q.beginGroup(QStringLiteral("colors"));
    for (const ColorDef &c : kColors) {
        this->*c.member = defs.*c.member;
        QVariant v = q.value(QLatin1String(c.key));
        if (!v.isValid()) continue;
        QColor col(v.toString());
        if (col.isValid() && col != light.*c.member && col != defs.*c.member && col != legacy.*c.member &&
            !(c.member == &Settings::selectBgColor && col == oldDarkSelect))
            this->*c.member = col;
    }
    graphColors = defs.graphColors;
    QStringList gc = q.value(QStringLiteral("graph")).toStringList();
    if (!gc.isEmpty()) {
        QList<QColor> cols;
        for (const QString &s : gc) cols << QColor(s);
        if (cols != light.graphColors && cols != defs.graphColors && cols != legacy.graphColors) graphColors = cols;
    }
    q.endGroup();

    views.clear();
    int n = q.beginReadArray(QStringLiteral("views"));
    for (int i = 0; i < n; ++i) {
        q.setArrayIndex(i);
        ViewDef v;
        v.name = q.value(QStringLiteral("name")).toString();
        v.args = q.value(QStringLiteral("args")).toStringList();
        v.remember = true;
        views << v;
    }
    q.endArray();
}

void Settings::save() const {
    QSettings q;
    q.setValue(QStringLiteral("fonts/main"), mainFont.toString());
    q.setValue(QStringLiteral("fonts/text"), textFont.toString());
    q.setValue(QStringLiteral("fonts/ui"), uiFont.toString());

    q.beginGroup(QStringLiteral("prefs"));
    q.setValue(QStringLiteral("tabStop"), tabStop);
    q.setValue(QStringLiteral("maxGraphWidth"), maxGraphWidth);
    q.setValue(QStringLiteral("maxGraphPct"), maxGraphPct);
    q.setValue(QStringLiteral("showLocalChanges"), showLocalChanges);
    q.setValue(QStringLiteral("showUntracked"), showUntracked);
    q.setValue(QStringLiteral("commitSignOff"), commitSignOff);
    q.setValue(QStringLiteral("autoSelect"), autoSelect);
    q.setValue(QStringLiteral("autoSelLen"), autoSelLen);
    q.setValue(QStringLiteral("hideRemotes"), hideRemotes);
    q.setValue(QStringLiteral("commitListMultiline"), commitListMultiline);
    q.setValue(QStringLiteral("limitDiffs"), limitDiffs);
    q.setValue(QStringLiteral("showNearTags"), showNearTags);
    q.setValue(QStringLiteral("wrapDiff"), wrapDiff);
    q.setValue(QStringLiteral("syntaxHighlighting"), syntaxHighlighting);
    q.setValue(QStringLiteral("markMoved"), markMoved);
    q.setValue(QStringLiteral("imageDiffMode"), imageDiffMode);
    q.setValue(QStringLiteral("renderMarkdown"), renderMarkdown);
    q.setValue(QStringLiteral("sideBySide"), sideBySide);
    q.setValue(QStringLiteral("fileListMode"), fileListMode);
    q.remove(QStringLiteral("groupFiles"));
    q.setValue(QStringLiteral("diffContext"), diffContext);
    q.setValue(QStringLiteral("ignoreSpace"), ignoreSpace);
    q.setValue(QStringLiteral("ignoreAllSpace"), ignoreAllSpace);
    q.setValue(QStringLiteral("ignoreSpaceAtEol"), ignoreSpaceAtEol);
    q.setValue(QStringLiteral("ignoreBlankLines"), ignoreBlankLines);
    q.setValue(QStringLiteral("diffAlgorithm"), diffAlgorithm);
    q.setValue(QStringLiteral("indentHeuristic"), indentHeuristic);
    q.setValue(QStringLiteral("whitespaceErrors"), whitespaceErrors);
    q.setValue(QStringLiteral("foldRenames"), foldRenames);
    q.setValue(QStringLiteral("onlySelectedFiles"), onlySelectedFiles);
    q.setValue(QStringLiteral("wordDiff"), wordDiff);
    q.setValue(QStringLiteral("submoduleDiff"), submoduleDiff);
    q.setValue(QStringLiteral("dateFormat"), dateFormat);
    q.setValue(QStringLiteral("relativeDates"), relativeDates);
    q.setValue(QStringLiteral("extDiffTool"), extDiffTool);
    q.setValue(QStringLiteral("maxRefs"), maxRefs);
    q.endGroup();

    const Settings &defs = activeDefaults();
    q.beginGroup(QStringLiteral("colors"));
    for (const ColorDef &c : kColors) {
        if (this->*c.member == defs.*c.member) q.remove(QLatin1String(c.key));
        else q.setValue(QLatin1String(c.key), (this->*c.member).name());
    }
    if (graphColors == defs.graphColors) {
        q.remove(QStringLiteral("graph"));
    } else {
        QStringList gc;
        for (const QColor &c : graphColors) gc << c.name();
        q.setValue(QStringLiteral("graph"), gc);
    }
    q.endGroup();

    q.beginWriteArray(QStringLiteral("views"));
    int i = 0;
    for (const ViewDef &v : views) {
        if (!v.remember) continue;
        q.setArrayIndex(i++);
        q.setValue(QStringLiteral("name"), v.name);
        q.setValue(QStringLiteral("args"), v.args);
    }
    q.endArray();
}

} // namespace gitq
