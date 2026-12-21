// GUI smoke tests: drive the main window like a user would.
#include "Settings.h"
#include "TestRepo.h"
#include "model/CommitModel.h"
#include "model/FileListModel.h"
#include "ui/BranchPicker.h"
#include "ui/BusyOverlay.h"
#include "ui/Choice.h"
#include "ui/CommitListView.h"
#include "ui/CommitPane.h"
#include "ui/DiffView.h"
#include "ui/FileListDelegate.h"
#include "ui/MainWindow.h"
#include "ui/PrefsDialog.h"
#include "ui/RangeDiffWindow.h"
#include "ui/ReflogWindow.h"
#include "ui/ReviewWindow.h"
#include "ui/RepoTab.h"
#include "ui/ViewDialog.h"

#include <QApplication>
#include <QBuffer>
#include <QImageReader>
#include <QPainter>
#include <QCheckBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QClipboard>
#include <QScrollBar>
#include <QSignalSpy>
#include <QTextBlock>
#include <QComboBox>
#include <QFileInfo>
#include <QFrame>
#include <QHeaderView>
#include <QHelpEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QListWidget>
#include <QMenu>
#include <QStatusBar>
#include <QTabBar>
#include <QTimer>
#include <QToolButton>
#include <QToolTip>
#include <QRadioButton>
#include <QScopeGuard>
#include <QSettings>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTreeView>
#include <QTreeWidget>

#include <DockManager.h>
#include <DockWidget.h>

using namespace gitq;

class TestMainWindow : public QObject {
    Q_OBJECT
    LibGit2Init init;
    std::unique_ptr<test::TestRepo> repo;
    QString mergeId, fixId;

    template <typename T> T *child(QWidget *w, const char *name) {
        T *c = w->findChild<T *>(QLatin1String(name));
        if (!c) qFatal("no child %s", name);
        return c;
    }

    void shot(QWidget *w, const QString &name) {
        QString dir = qEnvironmentVariable("GITQ_TEST_SHOTS");
        if (!dir.isEmpty()) w->grab().save(QDir(dir).filePath(name + ".png"));
    }

    CommitModel *model(QWidget *w) { return static_cast<CommitModel *>(child<QTreeView>(w, "commitList")->model()); }

    void waitLoaded(QWidget *w) {
        QTRY_VERIFY_WITH_TIMEOUT(model(w)->rowCount() > 0, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!selectedId(w).isEmpty(), 10000);
        QTest::qWait(200);
    }

    // The id of the commit selected in the list of the tab on display (or of the given tab).
    QString selectedId(QWidget *w) {
        QTreeView *list = nullptr;
        for (QTreeView *v : w->findChildren<QTreeView *>("commitList"))
            if (v->isVisible() || !list) list = v;
        if (!list) return {};
        const QModelIndex i = list->currentIndex();
        const CommitInfo *c = i.isValid() ? static_cast<CommitModel *>(list->model())->commitAt(i.row()) : nullptr;
        return c ? c->id.hex() : QString();
    }

    bool m_selectedIsWorkdir(QWidget *w) {
        const QModelIndex i = child<QTreeView>(w, "commitList")->currentIndex();
        return i.isValid() && model(w)->commitAt(i.row())->id.isWorkdir();
    }

    QString diffText(QWidget *w) { return child<DiffView>(w, "diffView")->toPlainText(); }
    QStringList diffFiles(QWidget *w) { return child<DiffView>(w, "diffView")->files(); }

    void selectId(QWidget *w, const QString &id) {
        // Through the find bar's "go to commit" mode, leaving the find bar as it was.
        auto *find = child<QLineEdit>(w, "findEdit");
        auto *what = child<Choice>(w, "findWhat");
        const int before = what->currentIndex();
        what->setCurrentIndex(8);
        find->setText(id);
        QMetaObject::invokeMethod(find, "returnPressed");
        find->clear();
        what->setCurrentIndex(before);
        QTRY_VERIFY(!diffFiles(w).isEmpty() || diffText(w).contains(QStringLiteral("Parent: ")));
    }

    static QByteArray textLines(const char *word, int n) {
        QByteArray out;
        for (int i = 0; i < n; ++i) out += QByteArray(word) + ' ' + QByteArray::number(i) + '\n';
        return out;
    }

    // Files in nested folders, changed by the last commit and again in the work tree. src/z.c is
    // short and last in the diff: the diff can't bring it to the top. In Tree mode src/lib/ comes
    // before src/a.c, in the diff after it.
    static void makeTreeRepo(test::TestRepo &r) {
        const QStringList paths = {"README", "docs/guide.txt", "src/a.c", "src/lib/b.c", "src/lib/c.c", "src/z.c"};
        QList<QPair<QString, QByteArray>> base, changed;
        for (const QString &p : paths) {
            const int n = p == QLatin1String("src/z.c") ? 1 : 80;
            base.append({p, textLines("line", n)});
            changed.append({p, textLines("changed", n)});
        }
        r.commit("init", base);
        r.commit("change", changed);
        for (const auto &f : std::as_const(base)) r.write(f.first, f.second);
    }

    // The file list of a window, driven with the mouse and keyboard.
    struct Files {
        QTreeView *view;
        FileListModel *model;
        explicit Files(QTreeView *v) : view(v), model(qobject_cast<FileListModel *>(v->model())) {}
        QModelIndexList rows() const {   // the visible rows, top to bottom
            QModelIndexList out;
            for (QModelIndex i = model->index(0, 0); i.isValid(); i = view->indexBelow(i)) out << i;
            return out;
        }
        QModelIndexList selected() const {
            QModelIndexList out = view->selectionModel()->selectedRows();
            std::sort(out.begin(), out.end(), [](const QModelIndex &a, const QModelIndex &b) {
                return a.data(Qt::DisplayRole).toString() < b.data(Qt::DisplayRole).toString();
            });
            return out;
        }
        QStringList selectedPaths() const {
            QStringList out;
            for (const QModelIndex &i : view->selectionModel()->selectedRows()) out << i.data(FileListModel::PathRole).toString();
            out.sort();
            return out;
        }
        QModelIndex file(const char *p) const { return model->indexOfPath(QLatin1String(p)); }
        QModelIndex folder(const char *p) const { return model->indexOfFolder(QLatin1String(p)); }
        // On the row's name, clear of the row button on the right.
        void click(const QModelIndex &i, Qt::KeyboardModifiers mods = {}) const {
            view->scrollTo(i);
            const QRect r = view->visualRect(i);
            QTest::mouseClick(view->viewport(), Qt::LeftButton, mods, QPoint(r.left() + qMin(40, r.width() / 3), r.center().y()));
            QTest::qWait(30);
        }
        // On the expand / collapse arrow.
        void clickArrow(const QModelIndex &i) const {
            const QRect r = view->visualRect(i);
            QTest::mouseClick(view->viewport(), Qt::LeftButton, {}, QPoint(r.left() - view->indentation() / 2, r.center().y()));
            QTest::qWait(30);
        }
    };

private slots:
    void initTestCase() {
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("gitq-test"));
        Settings::instance().load();
        QSettings().remove(QStringLiteral("window/dockState"));   // tests expect the default layout
        QSettings().remove(QStringLiteral("session"));            // open tabs, recent repositories
        Settings::instance().showNearTags = true;
        Settings::instance().commitListMultiline = false;
        Settings::instance().fileListMode = 0;                    // Flat
        repo = std::make_unique<test::TestRepo>();
        auto &r = *repo;
        r.commit("Initial commit", {{"README", "hello\n"}, {"src/main.c", "int main;\nint x = 1;\n"}});
        r.git({"tag", "v0.1"});
        r.git({"checkout", "-q", "-b", "feature"});
        r.commit("Add feature", {{"src/feature.c", "feature\n"}, {"src/main.c", "int main;\nint x = 2;\n"}});
        r.git({"checkout", "-q", "master"});
        fixId = r.commit("Fix main", {{"src/main.c", "int main;\nint x = 3;\n"}});
        r.git({"merge", "-q", "feature"}, false);
        r.write("src/main.c", "int main;\nint x = 4;\n");
        r.git({"add", "-A"});
        r.m_tick++;
        r.git({"commit", "-q", "-m", "Merge feature"});
        mergeId = r.rev("HEAD");
        r.commit("After merge", {{"README", "hello world\n"}});
    }

    void loadsAndSelectsHead() {
        MainWindow w(repo->path(), {QStringLiteral("--all")});
        w.resize(1200, 900);
        w.show();
        waitLoaded(&w);
        QCOMPARE(model(&w)->rowCount(), 5);
        QCOMPARE(selectedId(&w), repo->rev("HEAD"));
        QVERIFY(diffText(&w).contains(QStringLiteral("Tester <tester@example.com>")));
        QVERIFY(diffText(&w).contains(QStringLiteral("After merge")));   // the subject heading
        QVERIFY(diffFiles(&w).contains(QStringLiteral("README")));
        QTRY_VERIFY(diffText(&w).contains(QStringLiteral("Branches: master")));
        // The find bar sits above the list; no SHA1 row below it.
        QVERIFY(child<QLineEdit>(&w, "findEdit")->mapTo(&w, QPoint()).y() <
                child<QTreeView>(&w, "commitList")->mapTo(&w, QPoint()).y());
        QVERIFY(!w.findChild<QLineEdit *>("shaEdit"));
        shot(&w, QStringLiteral("01-head"));

        // Clicking the id chip in the header copies the commit id.
        auto *diff = child<DiffView>(&w, "diffView");
        QTextCursor chip;
        for (QTextBlock b = diff->document()->begin(); b.isValid() && chip.isNull(); b = b.next())
            for (auto it = b.begin(); !it.atEnd(); ++it)
                if (it.fragment().charFormat().anchorHref().startsWith(QStringLiteral("copy:"))) {
                    chip = QTextCursor(diff->document());
                    chip.setPosition(it.fragment().position());
                    break;
                }
        QVERIFY(!chip.isNull());
        QApplication::clipboard()->clear();
        QTest::mouseClick(diff->viewport(), Qt::LeftButton, {}, diff->cursorRect(chip).center() + QPoint(6, 0));
        QCOMPARE(QApplication::clipboard()->text(), repo->rev("HEAD"));
    }

    void mergeShowsCombinedDiff() {
        MainWindow w(repo->path(), {});
        w.resize(1200, 900);
        w.show();
        waitLoaded(&w);
        selectId(&w, mergeId.left(8));
        QTRY_VERIFY(diffText(&w).contains(QStringLiteral("@@@")));
        QVERIFY(diffText(&w).contains(QStringLiteral("++int x = 4;")));
        QVERIFY(diffText(&w).contains(QStringLiteral("Parent: ")));
        // Combined diffs number the merge result's lines (for the gutter, blame and line origin).
        QVERIFY(child<DiffView>(&w, "diffView")->scrollToLine(QStringLiteral("src/main.c"), 2, true));
        shot(&w, QStringLiteral("02-merge"));
    }

    void findAndNavigate() {
        MainWindow w(repo->path(), {});
        w.resize(1200, 900);
        w.show();
        waitLoaded(&w);
        auto *find = child<QLineEdit>(&w, "findEdit");
        find->setText(QStringLiteral("feature"));
        QTRY_COMPARE(model(&w)->highlighted().size(), 2);   // "Add feature", "Merge feature"
        QMetaObject::invokeMethod(find, "returnPressed");
        QTRY_COMPARE(selectedId(&w), mergeId);

        child<Choice>(&w, "findWhat")->setCurrentIndex(5);   // touching paths
        find->setText(QStringLiteral("src/feature.c"));
        QTRY_COMPARE(model(&w)->highlighted().size(), 1);
        shot(&w, QStringLiteral("03-find"));
    }

    void treeModeAndWordDiff() {
        MainWindow w(repo->path(), {});
        w.resize(1200, 900);
        w.show();
        waitLoaded(&w);
        selectId(&w, fixId);
        child<Choice>(&w, "wordDiff")->setCurrentIndex(1);   // markup words
        QTRY_VERIFY(diffText(&w).contains(QStringLiteral("[-1-]{+3+}")));
        child<Choice>(&w, "wordDiff")->setCurrentIndex(2);   // color words
        QTRY_VERIFY(diffText(&w).contains(QStringLiteral(" int x = 13;")));
        shot(&w, QStringLiteral("05-colorwords"));
        child<Choice>(&w, "wordDiff")->setCurrentIndex(0);
        QTRY_VERIFY(diffText(&w).contains(QStringLiteral("+int x = 3;")));

        // Flat mode: line counts per file; Grouped: a node for each folder.
        auto *files = child<QTreeView>(&w, "fileList");
        QAbstractItemModel *fm = files->model();
        QTRY_COMPARE(fm->rowCount(), 2);   // Comments, src/main.c
        QCOMPARE(fm->index(1, 0).data(FileListModel::NameRole).toString(), QStringLiteral("src/main.c"));
        QCOMPARE(fm->index(1, 0).data(FileListModel::AddedRole).toInt(), 1);
        QCOMPARE(fm->index(1, 0).data(FileListModel::RemovedRole).toInt(), 1);
        child<QToolButton>(&w, "groupedMode")->click();
        QCOMPARE(fm->rowCount(), 2);   // Comments, src/
        QModelIndex src = fm->index(1, 0);
        QVERIFY(src.data(FileListModel::IsFolderRole).toBool());
        QCOMPARE(src.data(FileListModel::NameRole).toString(), QStringLiteral("src/"));
        // A folder shows its files' line counts together.
        QCOMPARE(src.data(FileListModel::AddedRole).toInt(), 1);
        QCOMPARE(src.data(FileListModel::RemovedRole).toInt(), 1);
        QVERIFY(files->isExpanded(src));
        QCOMPARE(fm->rowCount(src), 1);
        QCOMPARE(fm->index(0, 0, src).data(FileListModel::NameRole).toString(), QStringLiteral("main.c"));
        QCOMPARE(fm->index(0, 0, src).data(FileListModel::PathRole).toString(), QStringLiteral("src/main.c"));
        shot(&w, QStringLiteral("12-grouped-files"));
        // Clicking a folder keeps it selected while the diff shows its first file.
        QTest::mouseClick(files->viewport(), Qt::LeftButton, {}, files->visualRect(src).center());
        QVERIFY(files->selectionModel()->isSelected(src));
        emit child<DiffView>(&w, "diffView")->fileAtTopChanged(QStringLiteral("src/main.c"));
        QVERIFY(files->selectionModel()->isSelected(src));
        QCOMPARE(files->currentIndex(), src);
        // A file outside the selection on top: it gets selected.
        emit child<DiffView>(&w, "diffView")->fileAtTopChanged(QString());
        QCOMPARE(files->currentIndex(), fm->index(0, 0));
        // Tree: the changed files in nested folders, expanded.
        child<QToolButton>(&w, "treeMode")->click();
        QCOMPARE(fm->rowCount(), 2);   // Comments, src
        src = fm->index(1, 0);
        QCOMPARE(src.data(FileListModel::FolderPathRole).toString(), QStringLiteral("src"));
        QCOMPARE(src.data(FileListModel::AddedRole).toInt(), 1);
        QVERIFY(files->isExpanded(src));
        QCOMPARE(fm->rowCount(src), 1);
        QCOMPARE(fm->index(0, 0, src).data(FileListModel::PathRole).toString(), QStringLiteral("src/main.c"));
        QCOMPARE(fm->index(0, 0, src).data(FileListModel::StatusRole).toString(), QStringLiteral("M"));
        QCOMPARE(fm->index(0, 0, src).data(FileListModel::AddedRole).toInt(), 1);
        child<QToolButton>(&w, "flatMode")->click();
        QCOMPARE(fm->rowCount(), 2);
        QCOMPARE(fm->index(1, 0).data(FileListModel::PathRole).toString(), QStringLiteral("src/main.c"));

        // Full tree mode: all files in nested folders (folders first), collapsed.
        child<QToolButton>(&w, "fullTreeMode")->setChecked(true);
        QTRY_COMPARE(fm->index(1, 0).data(FileListModel::PathRole).toString(), QStringLiteral("README"));
        QCOMPARE(fm->rowCount(), 2);   // src/, README at that commit
        src = fm->index(0, 0);
        QCOMPARE(src.data(FileListModel::FolderPathRole).toString(), QStringLiteral("src"));
        QCOMPARE(src.data(FileListModel::NameRole).toString(), QStringLiteral("src"));
        QCOMPARE(src.data(FileListModel::AddedRole).toInt(), -1);   // the full tree has no line counts
        QVERIFY(!files->isExpanded(src));
        files->expand(src);
        QModelIndex idx = fm->index(0, 0, src);
        QCOMPARE(idx.data(FileListModel::PathRole).toString(), QStringLiteral("src/main.c"));
        QCOMPARE(idx.data(FileListModel::NameRole).toString(), QStringLiteral("main.c"));
        emit files->clicked(idx);
        QTRY_VERIFY(diffText(&w).contains(QStringLiteral("int x = 3;")));
        shot(&w, QStringLiteral("04-tree"));
    }

    void submodules() {
        test::TestRepo sub, r;
        const QString s1 = sub.commit("s1", {{"x.c", "1\n2\n3\n"}});
        r.commit("init", {{"main.c", "m\n"}});
        r.addSubmodule(sub.path(), "lib/sub");
        r.commit("Add sub");
        const QString s2 = sub.commit("Change x in sub", {{"x.c", "1\ntwo\n3\n"}});
        r.moveSubmodule("lib/sub", s2);
        r.commit("Bump sub");

        MainWindow w(r.path(), {});
        w.resize(1200, 900);
        w.show();
        waitLoaded(&w);
        auto *diff = child<DiffView>(&w, "diffView");
        auto *files = child<QTreeView>(&w, "fileList");
        auto *fileModel = qobject_cast<FileListModel *>(files->model());
        auto fileRows = [files] {
            QStringList out;
            for (int i = 0; i < files->model()->rowCount(); ++i)
                out << files->model()->index(i, 0).data(FileListModel::PathRole).toString();
            return out;
        };

        // Commits: the submodule's commits in between; its files when its node is expanded.
        auto *mode = child<Choice>(&w, "submoduleMode");
        mode->setCurrentIndex(DiffOptions::SubmoduleLog);
        QTRY_VERIFY(diffText(&w).contains("Submodule lib/sub " + s1.left(7) + ".." + s2.left(7)));
        QVERIFY(diffText(&w).contains("  > " + s2.left(7) + " Change x in sub"));
        QVERIFY(!diffText(&w).contains("[show files]"));
        QCOMPARE(fileRows(), (QStringList{QString(), "lib/sub"}));
        QModelIndex subIdx = fileModel->indexOfPath("lib/sub");
        QVERIFY(subIdx.data(FileListModel::IsSubmoduleRole).toBool());
        QVERIFY(fileModel->hasChildren(subIdx));
        QVERIFY(!files->isExpanded(subIdx));
        files->expand(subIdx);
        QTRY_VERIFY(diffText(&w).contains("+two"));
        QVERIFY(diffFiles(&w).contains("lib/sub/x.c"));
        QCOMPARE(fileRows(), (QStringList{QString(), "lib/sub"}));   // the file is under the submodule
        subIdx = fileModel->indexOfPath("lib/sub");
        QVERIFY(files->isExpanded(subIdx));
        QCOMPARE(fileModel->rowCount(subIdx), 1);
        QCOMPARE(fileModel->index(0, 0, subIdx).data(FileListModel::PathRole).toString(), QStringLiteral("lib/sub/x.c"));
        QCOMPARE(fileModel->index(0, 0, subIdx).data(FileListModel::NameRole).toString(), QStringLiteral("x.c"));
        shot(&w, QStringLiteral("09-submodule"));
        files->collapse(subIdx);
        QTRY_VERIFY(!diffText(&w).contains("+two"));
        QVERIFY(!files->isExpanded(fileModel->indexOfPath("lib/sub")));

        // Full diff: every submodule's files; collapsing the node only folds it. Summary: git's lines.
        mode->setCurrentIndex(DiffOptions::SubmoduleDiff);
        QTRY_VERIFY(diffText(&w).contains("+two"));
        subIdx = fileModel->indexOfPath("lib/sub");
        QVERIFY(files->isExpanded(subIdx));
        files->collapse(subIdx);
        QVERIFY(diffText(&w).contains("+two"));
        mode->setCurrentIndex(DiffOptions::SubmoduleSummary);
        QTRY_VERIFY(diffText(&w).contains("+Subproject commit " + s2));
        QCOMPARE(fileRows(), (QStringList{QString(), "lib/sub"}));
        QVERIFY(!fileModel->hasChildren(fileModel->indexOfPath("lib/sub")));

        // Tree mode: the submodule under its folder, expanding to its files.
        mode->setCurrentIndex(DiffOptions::SubmoduleLog);
        QTRY_VERIFY(fileModel->hasChildren(fileModel->indexOfPath("lib/sub")));
        for (QToolButton *b : w.findChildren<QToolButton *>("treeMode"))
            if (b->isVisible()) b->click();
        subIdx = fileModel->indexOfPath("lib/sub");
        QCOMPARE(subIdx.parent(), fileModel->indexOfFolder("lib"));
        files->expand(subIdx);
        QTRY_VERIFY(diffText(&w).contains("+two"));
        subIdx = fileModel->indexOfPath("lib/sub");
        QVERIFY(files->isExpanded(subIdx));
        QCOMPARE(fileModel->index(0, 0, subIdx).data(FileListModel::PathRole).toString(), QStringLiteral("lib/sub/x.c"));
        files->collapse(subIdx);
        QTRY_VERIFY(!diffText(&w).contains("+two"));
        for (QToolButton *b : w.findChildren<QToolButton *>("flatMode"))
            if (b->isVisible()) b->click();
        mode->setCurrentIndex(DiffOptions::SubmoduleLog);

        // The submodule opens in a tab of its own, at the commit asked for.
        QTRY_VERIFY(diffText(&w).contains("[open in tab]"));
        emit diff->submoduleOpenRequested("lib/sub", Oid::fromHex(s1));
        QTRY_COMPARE(w.tabCount(), 2);
        RepoTab *t = w.currentTab();
        QCOMPARE(QFileInfo(t->displayPath()).canonicalFilePath(), QFileInfo(r.path() + "/lib/sub").canonicalFilePath());
        QTRY_COMPARE(selectedId(t), s1);
        // Asking again switches to that tab.
        w.setCurrentTab(0);
        emit diff->submoduleOpenRequested("lib/sub", Oid());
        QCOMPARE(w.tabCount(), 2);
        QCOMPARE(w.currentTab(), t);
        QTRY_COMPARE(selectedId(t), s2);
        // Full tree mode lists the submodule's files.
        w.setCurrentTab(0);
        for (QToolButton *b : w.findChildren<QToolButton *>("fullTreeMode"))
            if (b->isVisible()) b->setChecked(true);
        QTRY_COMPARE(fileModel->filesUnder(QModelIndex()), (QStringList{"lib/sub/x.c", ".gitmodules", "main.c"}));
        QVERIFY(fileModel->indexOfFolder("lib/sub").parent() == fileModel->indexOfFolder("lib"));
        emit files->clicked(fileModel->indexOfPath("lib/sub/x.c"));
        QTRY_VERIFY(diffText(&w).contains("two"));

        Settings::instance().submoduleDiff = DiffOptions::SubmoduleLog;
    }

    void folderClicksKeepSelection() {
        // Folders whose files don't fit on screen: clicking one after another selects each.
        test::TestRepo r;
        QByteArray text;
        for (int i = 0; i < 80; ++i) text += "line " + QByteArray::number(i) + "\n";
        r.commit("init", {{"a/x.txt", "a\n"}, {"b/x.txt", "b\n"}, {"c/x.txt", "c\n"}});
        r.commit("long", {{"a/x.txt", text}, {"b/x.txt", text}, {"c/x.txt", text}});
        MainWindow w(r.path(), {});
        w.resize(1200, 900);
        w.show();
        waitLoaded(&w);
        auto *files = child<QTreeView>(&w, "fileList");
        auto *fm = qobject_cast<FileListModel *>(files->model());
        child<QToolButton>(&w, "groupedMode")->click();
        QTRY_VERIFY(fm->indexOfFolder("c").isValid());
        for (const QString f : {"b", "a", "c", "b"}) {
            const QModelIndex idx = fm->indexOfFolder(f);
            QTest::mouseClick(files->viewport(), Qt::LeftButton, {}, files->visualRect(idx).center());
            QTest::qWait(50);
            QCOMPARE(files->currentIndex(), idx);
            QCOMPARE(files->selectionModel()->selectedRows(), QModelIndexList{idx});
        }
        // Scrolling the diff by hand still moves the selection.
        child<DiffView>(&w, "diffView")->scrollToTop();
        QCOMPARE(files->currentIndex(), fm->commentsIndex());
        Settings::instance().fileListMode = 0;
    }

    void folderRowButton() {
        // The Stage / Unstage button of a folder row acts on every file in the folder.
        test::TestRepo r;
        r.commit("init", {{"a/x.txt", "x\n"}, {"a/y.txt", "y\n"}, {"b/z.txt", "z\n"}});
        r.write("a/x.txt", "x2\n");
        r.write("a/y.txt", "y2\n");
        r.write("b/z.txt", "z2\n");
        MainWindow w(r.path(), {});
        w.resize(1200, 900);
        w.show();
        waitLoaded(&w);
        auto *list = child<QTreeView>(&w, "commitList");
        list->setCurrentIndex(model(&w)->index(0, 0));
        QTRY_COMPARE(diffFiles(&w).size(), 3);
        auto *files = child<QTreeView>(&w, "fileList");
        auto *fm = qobject_cast<FileListModel *>(files->model());
        child<QToolButton>(&w, "groupedMode")->click();
        QTRY_VERIFY(fm->indexOfFolder("a").isValid());
        auto clickButton = [&](const QString &folder) {
            const QRect rect = files->visualRect(fm->indexOfFolder(folder));
            QTest::mouseClick(files->viewport(), Qt::LeftButton, {}, QPoint(rect.right() - 12, rect.center().y()));
        };
        clickButton(QStringLiteral("a"));
        QTRY_COMPARE(r.git({"diff", "--cached", "--name-only"}).trimmed(), QStringLiteral("a/x.txt\na/y.txt"));
        QTRY_VERIFY(!child<DiffView>(&w, "diffView")->actionsBusy());   // the buttons act again

        // The staged row: Unstage the folder again.
        QTRY_VERIFY(model(&w)->rowOf(Oid::indexId()) >= 0);
        list->setCurrentIndex(model(&w)->index(model(&w)->rowOf(Oid::indexId()), 0));
        QTRY_COMPARE(child<DiffView>(&w, "diffView")->actionSet(), DiffView::IndexActions);
        QTRY_VERIFY(fm->indexOfFolder("a").isValid());
        clickButton(QStringLiteral("a"));
        QTRY_VERIFY(r.git({"diff", "--cached", "--name-only"}).trimmed().isEmpty());
        Settings::instance().fileListMode = 0;
    }

    void fileListClickSelectsEachRow() {
        // In every mode, a click on a row selects it alone and shows its file (a folder: its first
        // file in the diff).
        test::TestRepo r;
        makeTreeRepo(r);
        MainWindow w(r.path(), {});
        w.resize(1200, 900);
        w.show();
        waitLoaded(&w);
        QTRY_COMPARE(diffFiles(&w).size(), 6);
        auto *diff = child<DiffView>(&w, "diffView");
        Files f(child<QTreeView>(&w, "fileList"));
        for (const char *mode : {"flatMode", "groupedMode", "treeMode"}) {
            child<QToolButton>(&w, mode)->click();
            const QModelIndexList rows = f.rows();
            QVERIFY(rows.size() >= 7);
            for (const QModelIndex &i : rows) {
                f.click(i);
                QCOMPARE(f.view->currentIndex(), i);
                QCOMPARE(f.selected(), QModelIndexList{i});
                QString want = i.data(FileListModel::PathRole).toString();
                if (i.data(FileListModel::IsFolderRole).toBool()) {
                    const QStringList under = f.model->filesUnder(i);
                    for (const QString &p : diffFiles(&w))
                        if (under.contains(p)) {
                            want = p;
                            break;
                        }
                }
                if (want != QLatin1String("src/z.c")) QCOMPARE(diff->fileAtTop(), want);
            }
        }
        Settings::instance().fileListMode = 0;
    }

    void copyPathFromFileHeader() {
        // The button after the path in a file's header bar copies the path, also on the sticky
        // header (where a click elsewhere goes back to the file's start).
        test::TestRepo r;
        makeTreeRepo(r);
        MainWindow w(r.path(), {});
        w.resize(1200, 900);
        w.show();
        waitLoaded(&w);
        QTRY_COMPARE(diffFiles(&w).size(), 6);
        auto *diff = child<DiffView>(&w, "diffView");
        QSignalSpy status(diff, &DiffView::statusMessage);
        const QString path = QStringLiteral("src/lib/b.c");

        diff->scrollToFile(path);
        const QRectF own = diff->copyPathButton(path);
        QVERIFY(!own.isNull());
        QVERIFY(diff->copyPathButton(QStringLiteral("src/a.c")).isNull());   // scrolled away
        QTest::mouseMove(diff->viewport(), own.center().toPoint());
        shot(&w, QStringLiteral("22-copy-path"));
        QApplication::clipboard()->clear();
        QTest::mouseClick(diff->viewport(), Qt::LeftButton, {}, own.center().toPoint());
        QCOMPARE(QApplication::clipboard()->text(), path);
        QCOMPARE(status.size(), 1);
        QCOMPARE(status.first().first().toString(), QStringLiteral("Copied path src/lib/b.c"));

        QVERIFY(diff->scrollToLine(path, 30, true));
        QVERIFY(diff->fileTopLine(path) < diff->verticalScrollBar()->value());   // the header is sticky
        const int scroll = diff->verticalScrollBar()->value();
        const QRectF sticky = diff->copyPathButton(path);
        QVERIFY(!sticky.isNull());
        QApplication::clipboard()->clear();
        QTest::mouseClick(diff->viewport(), Qt::LeftButton, {}, sticky.center().toPoint());
        QCOMPARE(QApplication::clipboard()->text(), path);
        QCOMPARE(diff->verticalScrollBar()->value(), scroll);
    }

    void fileListSelectionSurvivesRefill() {
        test::TestRepo r;
        makeTreeRepo(r);
        MainWindow w(r.path(), {});
        w.resize(1200, 900);
        w.show();
        waitLoaded(&w);
        auto *list = child<QTreeView>(&w, "commitList");
        list->setCurrentIndex(model(&w)->index(0, 0));   // local changes
        QTRY_COMPARE(diffFiles(&w).size(), 6);
        auto *diff = child<DiffView>(&w, "diffView");
        Files f(child<QTreeView>(&w, "fileList"));
        int round = 0;
        auto refresh = [&] {   // a change in the work tree: the list and the diff are refilled
            const QByteArray word = "again" + QByteArray::number(++round);
            r.write("README", textLines(word.constData(), 80));
            w.currentTab()->refreshLocalChanges();
            QTRY_VERIFY(diffText(&w).contains(word + " 3"));
            QTest::qWait(50);
        };

        // The last file, which the diff can't bring to the top.
        f.click(f.file("src/z.c"));
        QVERIFY(diff->fileAtTop() != QLatin1String("src/z.c"));
        refresh();
        QCOMPARE(f.selected(), QModelIndexList{f.file("src/z.c")});
        QCOMPARE(f.view->currentIndex(), f.file("src/z.c"));
        // Redisplayed with other options: the same.
        auto *ctx = child<QSpinBox>(&w, "contextSpin");
        const int ctxBefore = ctx->value();
        ctx->setValue(ctxBefore + 2);
        QTest::qWait(300);
        QCOMPARE(f.selected(), QModelIndexList{f.file("src/z.c")});
        ctx->setValue(ctxBefore);
        QTest::qWait(300);

        // Several rows (Ctrl+click, Shift+click): the same after a refresh.
        f.click(f.file("README"));
        f.click(f.file("src/a.c"), Qt::ControlModifier);
        f.click(f.file("src/lib/c.c"), Qt::ShiftModifier);
        const QStringList several = {"README", "src/a.c", "src/lib/b.c", "src/lib/c.c"};
        QCOMPARE(f.selectedPaths(), several);
        refresh();
        QCOMPARE(f.selectedPaths(), several);
        QCOMPARE(f.view->currentIndex(), f.file("src/lib/c.c"));

        // A folder stays selected through a refresh and a change of mode.
        child<QToolButton>(&w, "treeMode")->click();
        f.click(f.folder("src"));
        refresh();
        QCOMPARE(f.selected(), QModelIndexList{f.folder("src")});
        QCOMPARE(f.view->currentIndex(), f.folder("src"));
        // Grouped: the folders holding the same files.
        child<QToolButton>(&w, "groupedMode")->click();
        QCOMPARE(f.selected(), (QModelIndexList{f.folder("src"), f.folder("src/lib")}));
        // Flat: the files.
        child<QToolButton>(&w, "flatMode")->click();
        QCOMPARE(f.selectedPaths(), (QStringList{"src/a.c", "src/lib/b.c", "src/lib/c.c", "src/z.c"}));
        // Back to Tree: the folder again.
        child<QToolButton>(&w, "treeMode")->click();
        QCOMPARE(f.selected(), QModelIndexList{f.folder("src")});

        // No commit message: no "Comments" row.
        QVERIFY(!f.model->commentsIndex().isValid());

        // Full tree: the file shown stays selected.
        child<QToolButton>(&w, "fullTreeMode")->click();
        QTRY_VERIFY(f.folder("docs").isValid() && !f.view->isExpanded(f.folder("docs")));   // all files, collapsed
        f.clickArrow(f.folder("docs"));
        QVERIFY(f.view->isExpanded(f.folder("docs")));
        f.click(f.file("docs/guide.txt"));
        QTRY_VERIFY(diffText(&w).contains(QStringLiteral("line 79")));
        refresh();
        QTRY_VERIFY(f.file("docs/guide.txt").isValid());
        QCOMPARE(f.selected(), QModelIndexList{f.file("docs/guide.txt")});
        child<QToolButton>(&w, "flatMode")->click();
        Settings::instance().fileListMode = 0;
    }

    void fileListCollapseKeepsSelection() {
        test::TestRepo r;
        makeTreeRepo(r);
        MainWindow w(r.path(), {});
        w.resize(1200, 900);
        w.show();
        waitLoaded(&w);
        QTRY_COMPARE(diffFiles(&w).size(), 6);
        auto *diff = child<DiffView>(&w, "diffView");
        Files f(child<QTreeView>(&w, "fileList"));
        child<QToolButton>(&w, "treeMode")->click();
        const QModelIndex lib = f.folder("src/lib"), b = f.file("src/lib/b.c");
        f.click(b);
        QCOMPARE(diff->fileAtTop(), QStringLiteral("src/lib/b.c"));

        // Collapsed: the folder is current, the file stays selected and the folder shows it.
        f.clickArrow(lib);
        QVERIFY(!f.view->isExpanded(lib));
        QCOMPARE(f.view->currentIndex(), lib);
        QCOMPARE(f.selected(), QModelIndexList{b});
        // Scrolling the diff within the file changes nothing.
        diff->verticalScrollBar()->setValue(diff->verticalScrollBar()->value() + 5);
        QCOMPARE(diff->fileAtTop(), QStringLiteral("src/lib/b.c"));
        QCOMPARE(f.selected(), QModelIndexList{b});
        QCOMPARE(f.view->currentIndex(), lib);
        // Into the next file, also inside: that file is selected, the folder still current.
        diff->scrollToFile(QStringLiteral("src/lib/c.c"));
        QCOMPARE(f.selectedPaths(), QStringList{"src/lib/c.c"});
        QCOMPARE(f.view->currentIndex(), lib);
        diff->scrollToFile(QStringLiteral("src/lib/b.c"));
        QCOMPARE(f.selectedPaths(), QStringList{"src/lib/b.c"});
        // Expanded again: the file is selected.
        f.clickArrow(lib);
        QVERIFY(f.view->isExpanded(lib));
        QCOMPARE(f.selected(), QModelIndexList{b});
        // Collapsed, the folder is tinted: lighter than a selected row, not the background.
        auto colorAt = [&](const QModelIndex &i) {
            QTest::mouseMove(diff->viewport(), QPoint(10, 10));   // no row under the mouse
            QTest::qWait(30);
            const QRect rect = f.view->visualRect(i);
            return f.view->viewport()->grab().toImage().pixelColor(rect.right() - 2, rect.center().y());
        };
        const QColor selected = colorAt(b), base = f.view->palette().color(QPalette::Base);
        f.clickArrow(lib);
        const QColor tint = colorAt(lib);
        shot(&w, QStringLiteral("13-collapsed-selection"));
        QVERIFY2(tint != base && tint != selected && tint.lightness() > selected.lightness(),
                 qPrintable(QStringLiteral("tint %1, selected %2, base %3").arg(tint.name(), selected.name(), base.name())));
        f.clickArrow(lib);
        // Collapsed, Down moves to the row below the folder, not to the top of the list.
        f.clickArrow(lib);
        f.view->setFocus();
        QTest::keyClick(f.view, Qt::Key_Down);
        QCOMPARE(f.view->currentIndex(), f.file("src/a.c"));
        QCOMPARE(f.selected(), QModelIndexList{f.file("src/a.c")});
        Settings::instance().fileListMode = 0;
    }

    void fileListExpandedOnOtherCommit() {
        // Folders collapsed stay collapsed while the same commit is shown (refreshes, a reload after
        // staging); another commit shows all folders expanded.
        test::TestRepo r;
        makeTreeRepo(r);
        const QString init = r.rev("HEAD~1");
        MainWindow w(r.path(), {});
        w.resize(1200, 900);
        w.show();
        waitLoaded(&w);
        auto *list = child<QTreeView>(&w, "commitList");
        auto *diff = child<DiffView>(&w, "diffView");
        Files f(child<QTreeView>(&w, "fileList"));
        child<QToolButton>(&w, "treeMode")->click();
        auto allExpanded = [&] {
            for (const QModelIndex &i : f.model->allIndexes())
                if (f.model->hasChildren(i) && !f.view->isExpanded(i)) return false;
            return true;
        };

        // Local changes: collapsed folders stay so through a refresh and the reload after staging.
        list->setCurrentIndex(model(&w)->index(0, 0));
        QTRY_COMPARE(diffFiles(&w).size(), 6);
        QVERIFY(allExpanded());
        f.clickArrow(f.folder("docs"));
        f.clickArrow(f.folder("src/lib"));
        r.write("README", textLines("again", 80));
        w.currentTab()->refreshLocalChanges();
        QTRY_VERIFY(diffText(&w).contains(QStringLiteral("again 3")));
        QTest::qWait(50);
        QVERIFY(!f.view->isExpanded(f.folder("docs")));
        QVERIFY(!f.view->isExpanded(f.folder("src/lib")));
        QMetaObject::invokeMethod(diff, "fileActionRequested", Q_ARG(QString, "src/z.c"), Q_ARG(int, DiffView::StageAction));
        QTRY_VERIFY(model(&w)->rowOf(Oid::indexId()) >= 0);
        QTRY_VERIFY(!diffFiles(&w).contains(QStringLiteral("src/z.c")) && f.folder("docs").isValid());
        QTest::qWait(50);
        QVERIFY(!f.view->isExpanded(f.folder("docs")));
        QVERIFY(!f.view->isExpanded(f.folder("src/lib")));

        // Another commit: all expanded.
        list->setCurrentIndex(model(&w)->index(model(&w)->rowOf(Oid::fromHex(init)), 0));
        QTRY_VERIFY(diffText(&w).contains(QStringLiteral("+line 3")));
        QTest::qWait(50);
        QVERIFY(f.folder("docs").isValid());
        QVERIFY(allExpanded());
        // Collapsed there, then the next commit: all expanded again.
        f.clickArrow(f.folder("src"));
        QVERIFY(!f.view->isExpanded(f.folder("src")));
        list->setCurrentIndex(model(&w)->index(model(&w)->rowOf(Oid::fromHex(r.rev("HEAD"))), 0));
        QTRY_VERIFY(diffText(&w).contains(QStringLiteral("+changed 3")));
        QTest::qWait(50);
        QVERIFY(allExpanded());

        // Full tree: folders start collapsed on every commit, whatever was expanded before.
        auto noneExpanded = [&] {
            for (const QModelIndex &i : f.model->allIndexes())
                if (f.model->hasChildren(i) && f.view->isExpanded(i)) return false;
            return true;
        };
        child<QToolButton>(&w, "fullTreeMode")->click();
        QTRY_VERIFY(!f.model->commentsIndex().isValid() && f.folder("docs").isValid());
        QVERIFY(noneExpanded());
        f.clickArrow(f.folder("docs"));
        f.clickArrow(f.folder("src"));
        QVERIFY(f.view->isExpanded(f.folder("src")));
        list->setCurrentIndex(model(&w)->index(model(&w)->rowOf(Oid::fromHex(init)), 0));
        QTRY_VERIFY(diffText(&w).contains(QStringLiteral("+line 3")));
        QTest::qWait(50);
        QVERIFY(f.folder("src").isValid());
        QVERIFY(noneExpanded());
        f.clickArrow(f.folder("src"));
        QVERIFY(f.view->isExpanded(f.folder("src")));
        list->setCurrentIndex(model(&w)->index(model(&w)->rowOf(Oid::fromHex(r.rev("HEAD"))), 0));
        QTRY_VERIFY(diffText(&w).contains(QStringLiteral("+changed 3")));
        QTest::qWait(50);
        QVERIFY(noneExpanded());
        child<QToolButton>(&w, "treeMode")->click();
        Settings::instance().fileListMode = 0;
    }

    void fileListKeptThroughStaging() {
        // Staging keeps the diff where it was and the file selection, also when the index row
        // appears (the commit list is reloaded) and when a file above the one on screen goes.
        test::TestRepo r;
        makeTreeRepo(r);
        MainWindow w(r.path(), {});
        w.resize(1200, 900);
        w.show();
        waitLoaded(&w);
        auto *list = child<QTreeView>(&w, "commitList");
        auto *diff = child<DiffView>(&w, "diffView");
        Files f(child<QTreeView>(&w, "fileList"));
        child<QToolButton>(&w, "treeMode")->click();
        list->setCurrentIndex(model(&w)->index(0, 0));
        QTRY_COMPARE(diffFiles(&w).size(), 6);
        f.click(f.file("src/lib/b.c"));
        f.clickArrow(f.folder("docs"));
        diff->verticalScrollBar()->setValue(diff->verticalScrollBar()->value() + 10);
        const int offset = diff->verticalScrollBar()->value() - diff->fileTopLine("src/lib/b.c");
        QCOMPARE(offset, 10);
        auto stage = [&](const QString &path) {
            QMetaObject::invokeMethod(diff, "fileActionRequested", Q_ARG(QString, path), Q_ARG(int, DiffView::StageAction));
            QTRY_VERIFY(!diffFiles(&w).contains(path));
            QTRY_VERIFY(model(&w)->rowOf(Oid::indexId()) >= 0 && f.file("src/lib/b.c").isValid());
            QTest::qWait(100);
        };
        // A file after it: the index row appears, the commit list is reloaded.
        stage(QStringLiteral("src/z.c"));
        QCOMPARE(diff->fileAtTop(), QStringLiteral("src/lib/b.c"));
        QCOMPARE(diff->verticalScrollBar()->value() - diff->fileTopLine("src/lib/b.c"), offset);
        QCOMPARE(f.selected(), QModelIndexList{f.file("src/lib/b.c")});
        QVERIFY(!f.view->isExpanded(f.folder("docs")));
        // A file before it.
        stage(QStringLiteral("README"));
        QCOMPARE(diff->fileAtTop(), QStringLiteral("src/lib/b.c"));
        QCOMPARE(diff->verticalScrollBar()->value() - diff->fileTopLine("src/lib/b.c"), offset);
        QCOMPARE(f.selected(), QModelIndexList{f.file("src/lib/b.c")});
        Settings::instance().fileListMode = 0;
    }

    void fileListFollowsDiff() {
        test::TestRepo r;
        makeTreeRepo(r);
        const QString init = r.rev("HEAD~1");
        MainWindow w(r.path(), {});
        w.resize(1200, 900);
        w.show();
        QVERIFY(QTest::qWaitForWindowActive(&w));
        waitLoaded(&w);
        QTRY_COMPARE(diffFiles(&w).size(), 6);
        auto *diff = child<DiffView>(&w, "diffView");
        Files f(child<QTreeView>(&w, "fileList"));

        // Keys move the diff along.
        f.click(f.file("README"));
        f.view->setFocus();
        QTest::keyClick(f.view, Qt::Key_Down);
        QCOMPARE(f.view->currentIndex(), f.file("docs/guide.txt"));
        QCOMPARE(diff->fileAtTop(), QStringLiteral("docs/guide.txt"));

        // The diff scrolled while Shift is held (selecting text): still one row.
        diff->setFocus();
        QTest::keyPress(diff, Qt::Key_Shift, Qt::ShiftModifier);
        QCOMPARE(QGuiApplication::keyboardModifiers(), Qt::ShiftModifier);
        diff->scrollToFile(QStringLiteral("src/a.c"));
        QTest::keyRelease(diff, Qt::Key_Shift, Qt::NoModifier);
        QCOMPARE(f.selected(), QModelIndexList{f.file("src/a.c")});
        QCOMPARE(f.view->currentIndex(), f.file("src/a.c"));
        // ... or Ctrl.
        QTest::keyPress(diff, Qt::Key_Control, Qt::ControlModifier);
        diff->scrollToFile(QStringLiteral("src/lib/b.c"));
        QTest::keyRelease(diff, Qt::Key_Control, Qt::NoModifier);
        QCOMPARE(f.selected(), QModelIndexList{f.file("src/lib/b.c")});

        // Another commit: its diff is shown from the top, "Comments" selected.
        auto *list = child<QTreeView>(&w, "commitList");
        list->setCurrentIndex(model(&w)->index(model(&w)->rowOf(Oid::fromHex(init)), 0));
        QTRY_VERIFY(diffText(&w).contains(QStringLiteral("+line 3")));
        QTest::qWait(50);
        QCOMPARE(f.selected(), QModelIndexList{f.model->commentsIndex()});
        QCOMPARE(f.view->currentIndex(), f.model->commentsIndex());

        // The local changes: no commit message, no "Comments"; nothing is selected at the top.
        list->setCurrentIndex(model(&w)->index(0, 0));
        QTRY_VERIFY(diffText(&w).contains(QStringLiteral("-changed 3")));
        QTest::qWait(50);
        QVERIFY(!f.model->commentsIndex().isValid());
        QVERIFY(f.selected().isEmpty());
        QVERIFY(!f.view->currentIndex().isValid());
        // F from the top: the first file.
        diff->setFocus();
        QTest::keyClick(diff, Qt::Key_F);
        QCOMPARE(diff->fileAtTop(), QStringLiteral("README"));
        QCOMPARE(f.selected(), QModelIndexList{f.file("README")});
        // Back to the top: no file selected.
        diff->scrollToTop();
        QVERIFY(f.selected().isEmpty());

        // A range of commits: no "Comments" either.
        list->setCurrentIndex(model(&w)->index(model(&w)->rowOf(Oid::fromHex(r.rev("HEAD"))), 0));
        QTRY_VERIFY(f.model->commentsIndex().isValid());
        list->selectionModel()->select(model(&w)->index(model(&w)->rowOf(Oid::fromHex(init)), 0),
                                       QItemSelectionModel::Select | QItemSelectionModel::Rows);
        QTRY_VERIFY(diffText(&w).contains(QStringLiteral("Combined diff of 2 commits")));
        QTRY_VERIFY(!f.model->commentsIndex().isValid() && f.file("README").isValid());
        QTest::qWait(50);
        QVERIFY(f.selected().isEmpty());

        // A commit again: "Comments", selected.
        list->setCurrentIndex(model(&w)->index(model(&w)->rowOf(Oid::fromHex(init)), 0));
        QTRY_VERIFY(f.model->commentsIndex().isValid());
        QTest::qWait(50);
        QCOMPARE(f.selected(), QModelIndexList{f.model->commentsIndex()});
    }

    void fileListSelectionGoneOrScrolled() {
        // Many files: the file list scrolls.
        test::TestRepo r;
        QList<QPair<QString, QByteArray>> base;
        for (int d = 0; d < 8; ++d)
            for (int i = 0; i < 6; ++i) base.append({QStringLiteral("d%1/f%2.txt").arg(d).arg(i), "one\n"});
        r.commit("init", base);
        for (const auto &f : std::as_const(base)) r.write(f.first, "two\n");
        MainWindow w(r.path(), {});
        w.resize(1200, 900);
        w.show();
        waitLoaded(&w);
        child<QTreeView>(&w, "commitList")->setCurrentIndex(model(&w)->index(0, 0));
        QTRY_COMPARE(diffFiles(&w).size(), 48);
        auto *diff = child<DiffView>(&w, "diffView");
        Files f(child<QTreeView>(&w, "fileList"));
        child<QToolButton>(&w, "treeMode")->click();
        QScrollBar *sb = f.view->verticalScrollBar();
        QVERIFY(sb->maximum() > 0);

        // A refresh leaves the list where it was.
        f.click(f.file("d4/f3.txt"));
        sb->setValue(sb->maximum() / 2);
        const int at = sb->value();
        r.write("d0/f0.txt", "three\n");
        w.currentTab()->refreshLocalChanges();
        QTRY_VERIFY(diffText(&w).contains(QStringLiteral("+three")));
        QTest::qWait(50);
        QCOMPARE(sb->value(), at);
        QCOMPARE(f.selected(), QModelIndexList{f.file("d4/f3.txt")});

        // The file selected reverted: it leaves the list; the row of what the diff shows on top is
        // selected. Staged, the same.
        f.click(f.file("d5/f0.txt"));
        r.write("d5/f0.txt", "one\n");
        w.currentTab()->refreshLocalChanges();
        QTRY_VERIFY(!diffFiles(&w).contains(QStringLiteral("d5/f0.txt")));
        QTest::qWait(50);
        QCOMPARE(f.selected(), QModelIndexList{f.model->indexOfPath(diff->fileAtTop())});
        QVERIFY(f.selected().value(0).isValid());
        QMetaObject::invokeMethod(diff, "fileActionRequested", Q_ARG(QString, "d4/f3.txt"), Q_ARG(int, DiffView::StageAction));
        QTRY_VERIFY(!diffFiles(&w).contains(QStringLiteral("d4/f3.txt")));
        QTest::qWait(50);
        const QString top = diff->fileAtTop();
        QCOMPARE(f.selected(), top.isEmpty() ? QModelIndexList{} : QModelIndexList{f.model->indexOfPath(top)});   // no "Comments" here
        QCOMPARE(f.view->currentIndex(), f.selected().value(0));
        Settings::instance().fileListMode = 0;
    }

    void fileListCollapsedSubmodule() {
        // A submodule's files selected, then the node collapsed ("Commits in between": they leave
        // the diff): the submodule is selected.
        test::TestRepo sub, r;
        sub.commit("s1", {{"x.c", "1\n2\n3\n"}});
        r.commit("init", {{"main.c", "m\n"}});
        r.addSubmodule(sub.path(), "lib/sub");
        r.commit("Add sub");
        const QString s2 = sub.commit("Change x in sub", {{"x.c", "1\ntwo\n3\n"}});
        r.moveSubmodule("lib/sub", s2);
        r.commit("Bump sub");
        MainWindow w(r.path(), {});
        w.resize(1200, 900);
        w.show();
        waitLoaded(&w);
        child<Choice>(&w, "submoduleMode")->setCurrentIndex(DiffOptions::SubmoduleLog);
        Files f(child<QTreeView>(&w, "fileList"));
        QTRY_VERIFY(f.model->hasChildren(f.file("lib/sub")));
        f.clickArrow(f.file("lib/sub"));
        QTRY_VERIFY(f.file("lib/sub/x.c").isValid());
        f.click(f.file("lib/sub/x.c"));
        QCOMPARE(f.selected(), QModelIndexList{f.file("lib/sub/x.c")});
        f.clickArrow(f.file("lib/sub"));
        QTRY_VERIFY(!f.file("lib/sub/x.c").isValid());
        QTest::qWait(50);
        QCOMPARE(f.selected(), QModelIndexList{f.file("lib/sub")});
        QCOMPARE(f.view->currentIndex(), f.file("lib/sub"));

        // Expanded, then another commit and back: collapsed, its files out of the diff again.
        f.clickArrow(f.file("lib/sub"));
        QTRY_VERIFY(diffText(&w).contains(QStringLiteral("+two")));
        auto *list = child<QTreeView>(&w, "commitList");
        list->setCurrentIndex(model(&w)->index(model(&w)->rowOf(Oid::fromHex(r.rev("HEAD~1"))), 0));
        QTRY_VERIFY(diffText(&w).contains(QStringLiteral("Add sub")) && !diffText(&w).contains(QStringLiteral("+two")));
        list->setCurrentIndex(model(&w)->index(model(&w)->rowOf(Oid::fromHex(r.rev("HEAD"))), 0));
        QTRY_VERIFY(diffText(&w).contains(QStringLiteral("Change x in sub")));
        QTest::qWait(100);
        QVERIFY(!diffText(&w).contains(QStringLiteral("+two")));
        QVERIFY(!f.view->isExpanded(f.file("lib/sub")));
        QVERIFY(!f.file("lib/sub/x.c").isValid());
    }

    void fileListOnlySelectedFolder() {
        // "Selected files only" with a folder selected: a refresh keeps the folder selected, and
        // scrolling the diff doesn't change the selection.
        test::TestRepo r;
        makeTreeRepo(r);
        MainWindow w(r.path(), {});
        w.resize(1200, 900);
        w.show();
        waitLoaded(&w);
        child<QTreeView>(&w, "commitList")->setCurrentIndex(model(&w)->index(0, 0));
        QTRY_COMPARE(diffFiles(&w).size(), 6);
        auto *diff = child<DiffView>(&w, "diffView");
        Files f(child<QTreeView>(&w, "fileList"));
        child<QToolButton>(&w, "treeMode")->click();
        child<QCheckBox>(&w, "onlySelectedFiles")->setChecked(true);
        f.click(f.folder("src/lib"));
        QCOMPARE(diffFiles(&w), (QStringList{"src/lib/b.c", "src/lib/c.c"}));
        r.write("src/lib/b.c", textLines("again", 80));
        w.currentTab()->refreshLocalChanges();
        QTRY_VERIFY(diffText(&w).contains(QStringLiteral("again 3")));
        QTest::qWait(50);
        QCOMPARE(diffFiles(&w), (QStringList{"src/lib/b.c", "src/lib/c.c"}));
        QCOMPARE(f.selected(), QModelIndexList{f.folder("src/lib")});
        diff->scrollToTop();
        QCOMPARE(f.selected(), QModelIndexList{f.folder("src/lib")});
        diff->scrollToFile(QStringLiteral("src/lib/c.c"));
        QCOMPARE(f.selected(), QModelIndexList{f.folder("src/lib")});
        child<QCheckBox>(&w, "onlySelectedFiles")->setChecked(false);
        Settings::instance().onlySelectedFiles = false;
        Settings::instance().fileListMode = 0;
    }

    void keyBindings() {
        MainWindow w(repo->path(), {});
        w.resize(1200, 900);
        w.show();
        QVERIFY(QTest::qWaitForWindowActive(&w));
        waitLoaded(&w);
        auto *list = child<QTreeView>(&w, "commitList");
        auto *find = child<QLineEdit>(&w, "findEdit");
        auto *what = child<Choice>(&w, "findWhat");
        auto *diff = child<DiffView>(&w, "diffView");
        auto row = [&] { return list->currentIndex().row(); };
        list->setFocus();
        QTest::keyClick(list, Qt::Key_N);
        QTRY_COMPARE(row(), 1);
        QTest::keyClick(list, Qt::Key_J);
        QTRY_COMPARE(row(), 2);
        QTest::keyClick(list, Qt::Key_P);
        QTRY_COMPARE(row(), 1);
        diff->setFocus();
        QTest::keyClick(diff, Qt::Key_N);
        QTRY_COMPARE(row(), 2);
        QTest::keyClick(diff, Qt::Key_Left);   // back in history
        QTRY_COMPARE(row(), 1);
        QTest::keyClick(diff, Qt::Key_Right);
        QTRY_COMPARE(row(), 2);
        QTest::keyClick(diff, Qt::Key_G);
        QTRY_VERIFY(find->hasFocus());   // the find bar, in "go to commit" mode
        QCOMPARE(what->currentIndex(), 8);
        QTest::keyClicks(find, "n");   // typing goes to the field, not the shortcut
        QCOMPARE(row(), 2);
        QCOMPARE(find->text(), QStringLiteral("n"));
        QVERIFY(model(&w)->highlighted().isEmpty());   // nothing is searched in this mode
        find->setText(repo->rev("HEAD").left(7));
        QTest::keyClick(find, Qt::Key_Return);
        QTRY_COMPARE(row(), 0);
        find->setText(QStringLiteral("HEAD~2"));   // any revision
        QTest::keyClick(find, Qt::Key_Return);
        QTRY_COMPARE(selectedId(&w), repo->rev("HEAD~2"));
        list->setFocus();
        QTest::keyClick(list, Qt::Key_Home);
        QTRY_COMPARE(row(), 0);
        find->clear();
        what->setCurrentIndex(0);
        QTest::keyClick(list, Qt::Key_1, Qt::ControlModifier);   // first parent
        QTRY_COMPARE(row(), 1);
    }

    void localChangesRows() {
        repo->write("README", "edited in work tree\n");
        MainWindow w(repo->path(), {});
        w.resize(1200, 900);
        w.show();
        waitLoaded(&w);
        QCOMPARE(model(&w)->rowCount(), 6);
        QVERIFY(model(&w)->commitAt(0)->id.isWorkdir());
        QCOMPARE(selectedId(&w), repo->rev("HEAD"));   // HEAD stays selected
        auto *list = child<QTreeView>(&w, "commitList");
        list->setCurrentIndex(model(&w)->index(0, 0));
        QTRY_VERIFY(diffFiles(&w).contains(QStringLiteral("README")));
        QVERIFY(diffText(&w).contains(QStringLiteral("+edited in work tree")));
        QVERIFY(diffText(&w).trimmed().startsWith(QStringLiteral("Local uncommitted changes")));
        repo->git({"checkout", "--", "README"});
    }

    void commitPreparation() {
        test::TestRepo r;
        QByteArray text;
        for (int i = 1; i <= 60; ++i) text += QByteArray::number(i) + '\n';
        r.commit("Base", {{"f.txt", text}});
        QByteArray changed = text;
        changed.replace("\n5\n", "\nfive\n").replace("\n30\n", "\nthirty\n");
        r.write("f.txt", changed);
        r.write("new.txt", "brand new\n");

        MainWindow w(r.path(), {});
        w.resize(1200, 900);
        w.show();
        QVERIFY(QTest::qWaitForWindowActive(&w));
        waitLoaded(&w);
        QCOMPARE(model(&w)->rowCount(), 2);   // local changes (untracked files count) + Base
        QVERIFY(model(&w)->commitAt(0)->id.isWorkdir());
        auto *list = child<QTreeView>(&w, "commitList");
        list->setCurrentIndex(model(&w)->index(0, 0));
        QTRY_VERIFY(diffFiles(&w).contains(QStringLiteral("new.txt")));
        QVERIFY(diffFiles(&w).contains(QStringLiteral("f.txt")));
        auto *diff = child<DiffView>(&w, "diffView");
        QCOMPARE(diff->actionSet(), DiffView::WorkdirActions);
        QVERIFY(diff->hunkActions(QStringLiteral("f.txt")) & DiffView::StageAction);
        QCOMPARE(diff->fileActions(QStringLiteral("new.txt")), DiffView::StageAction | DiffView::DeleteAction);
        QCOMPARE(diff->hunkActions(QStringLiteral("new.txt")), 0);   // untracked: whole file only
        shot(&w, QStringLiteral("20-local-changes"));

        // Click the "Stage hunk" button at the right end of f.txt's first hunk line.
        diff->scrollToFile(QStringLiteral("f.txt"));
        QTextBlock hunkLine;
        for (QTextBlock b = diff->document()->begin(); b.isValid(); b = b.next())
            if (b.text().startsWith(QStringLiteral("@@ -2,7"))) hunkLine = b;
        QVERIFY(hunkLine.isValid());
        const QRect cr = diff->cursorRect(QTextCursor(hunkLine));
        QTest::mouseClick(diff->viewport(), Qt::LeftButton, {}, QPoint(diff->viewport()->width() - 20, cr.center().y()));
        QTRY_COMPARE(r.git({"show", ":f.txt"}).count(QStringLiteral("five")), 1);
        QVERIFY(!r.git({"show", ":f.txt"}).contains(QStringLiteral("thirty")));
        // The staged changes row appears; the unstaged one stays selected and loses the hunk.
        QTRY_COMPARE(model(&w)->rowCount(), 3);
        QTRY_VERIFY(model(&w)->commitAt(model(&w)->rowOf(Oid::workdirId())) && m_selectedIsWorkdir(&w));
        QTRY_VERIFY(!diffText(&w).contains(QStringLiteral("+five")));
        QVERIFY(diffText(&w).contains(QStringLiteral("+thirty")));

        // Stage the new file from its header button.
        QMetaObject::invokeMethod(diff, "fileActionRequested", Q_ARG(QString, QStringLiteral("new.txt")),
                                  Q_ARG(int, DiffView::StageAction));
        QTRY_VERIFY(r.git({"status", "--porcelain"}).contains(QStringLiteral("A  new.txt")));
        // Done once the view shows it (until then the buttons, and Commit, wait).
        QTRY_VERIFY(!diff->actionsBusy());

        // The staged row offers Unstage.
        list->setCurrentIndex(model(&w)->index(model(&w)->rowOf(Oid::indexId()), 0));
        QTRY_VERIFY(diffFiles(&w).contains(QStringLiteral("new.txt")));
        QTRY_COMPARE(diff->actionSet(), DiffView::IndexActions);
        QCOMPARE(diff->fileActions(QStringLiteral("new.txt")), int(DiffView::UnstageAction));
        shot(&w, QStringLiteral("21-staged-changes"));

        // Writing the message doesn't trigger the window's single-key shortcuts.
        auto *edit = child<QPlainTextEdit>(&w, "commitMessage");
        auto *button = child<QPushButton>(&w, "commitButton");
        QVERIFY(edit->isVisible());
        QTRY_VERIFY(child<QLabel>(&w, "commitInfo")->text().contains(QStringLiteral("2 files staged")));
        QVERIFY(!button->isEnabled());   // no message yet
        edit->setFocus();
        const QString selectedBefore = selectedId(&w);
        QTest::keyClicks(edit, QStringLiteral("pnj Add five and new"));
        QCOMPARE(edit->toPlainText(), QStringLiteral("pnj Add five and new"));
        QCOMPARE(selectedId(&w), selectedBefore);
        QVERIFY(button->isEnabled());

        // The draft survives until the commit.
        QTRY_VERIFY(QFile::exists(QDir(r.path()).filePath(QStringLiteral(".git/gitq/COMMIT_DRAFT"))));
        QTest::keyClick(edit, Qt::Key_Return, Qt::ControlModifier);
        QTRY_COMPARE(r.git({"log", "-1", "--format=%s"}).trimmed(), QStringLiteral("pnj Add five and new"));
        QTRY_COMPARE(selectedId(&w), r.rev("HEAD"));   // the new commit is shown
        QVERIFY(edit->toPlainText().isEmpty());
        QVERIFY(!QFile::exists(QDir(r.path()).filePath(QStringLiteral(".git/gitq/COMMIT_DRAFT"))));
        QTRY_COMPARE(model(&w)->rowCount(), 3);   // local changes (thirty) + 2 commits
        QVERIFY(model(&w)->commitAt(0)->id.isWorkdir());

        // Amend shows HEAD's message for editing.
        auto *amend = child<QCheckBox>(&w, "amendCheck");
        amend->setChecked(true);
        QCOMPARE(edit->toPlainText(), QStringLiteral("pnj Add five and new"));
        QVERIFY(button->isEnabled());   // amending needs nothing staged
        edit->setPlainText(QStringLiteral("Add five and new"));
        button->click();
        QTRY_VERIFY(!amend->isChecked());   // reset once the commit is done
        QCOMPARE(r.git({"log", "-1", "--format=%s"}).trimmed(), QStringLiteral("Add five and new"));
        QCOMPARE(r.git({"rev-list", "--count", "HEAD"}).trimmed(), QStringLiteral("2"));
        QTRY_COMPARE(selectedId(&w), r.rev("HEAD"));
    }

    void stageHunkShowsNextHunk() {
        // Files with long hunks, so that the diff scrolls.
        auto numbered = [](int n) {
            QByteArray t;
            for (int i = 1; i <= n; ++i) t += QByteArray::number(i) + '\n';
            return t;
        };
        auto changed = [](QByteArray t, const QList<int> &starts, const QByteArray &tag) {
            for (int s : starts)
                for (int i = s; i < s + 15; ++i)
                    t.replace('\n' + QByteArray::number(i) + '\n', '\n' + tag + QByteArray::number(i) + '\n');
            return t;
        };
        test::TestRepo r;
        r.commit("Base", {{"f.txt", numbered(200)}, {"g.txt", numbered(400)}});
        r.write("f.txt", changed(numbered(200), {5, 70, 140}, "f"));
        r.write("g.txt", changed(numbered(400), {5, 70, 140, 210, 280, 350}, "g"));
        const QString f = QStringLiteral("f.txt"), g = QStringLiteral("g.txt");

        MainWindow w(r.path(), {});
        w.resize(1200, 900);
        w.show();
        waitLoaded(&w);
        auto *list = child<QTreeView>(&w, "commitList");
        list->setCurrentIndex(model(&w)->index(0, 0));
        auto *diff = child<DiffView>(&w, "diffView");
        QTRY_COMPARE(diff->hunkCount(g), 6);
        QCOMPARE(diff->hunkCount(f), 3);

        // Stage f.txt's second hunk: the index row appears (a reload), its third hunk takes its place.
        QVERIFY(diff->scrollToHunk(f, 1, 10));
        QCOMPARE(diff->hunkLineOffset(f, 1).value_or(-999), 10);
        QMetaObject::invokeMethod(diff, "hunkActionRequested", Q_ARG(QString, f), Q_ARG(int, 1),
                                  Q_ARG(int, DiffView::StageAction));
        QTRY_COMPARE(model(&w)->rowCount(), 3);
        QTRY_COMPARE(diff->hunkCount(f), 2);
        QVERIFY(m_selectedIsWorkdir(&w));
        QVERIFY(!diffText(&w).contains(QStringLiteral("+f75")));
        QTRY_COMPARE(diff->hunkLineOffset(f, 1).value_or(-999), 10);
        QVERIFY(diffText(&w).contains(QStringLiteral("+f145")));
        QVERIFY(diff->verticalScrollBar()->value() > 0);

        // Again (a refresh of the diff shown): f.txt's last hunk, so g.txt's first one comes next.
        QMetaObject::invokeMethod(diff, "hunkActionRequested", Q_ARG(QString, f), Q_ARG(int, 1),
                                  Q_ARG(int, DiffView::StageAction));
        QTRY_COMPARE(diff->hunkCount(f), 1);
        QTRY_COMPARE(diff->hunkLineOffset(g, 0).value_or(-999), 10);
    }

    void stagingWaitsForOutcome() {
        QByteArray text;
        for (int i = 1; i <= 60; ++i) text += QByteArray::number(i) + '\n';
        QByteArray changed = text;
        changed.replace("\n5\n", "\nfive\n").replace("\n40\n", "\nforty\n");
        test::TestRepo r;
        r.commit("Base", {{"a.txt", text}, {"b.txt", text}});
        r.write("a.txt", changed);
        r.write("b.txt", text + "b\n");
        const QString a = QStringLiteral("a.txt"), b = QStringLiteral("b.txt");

        MainWindow w(r.path(), {});
        w.resize(1200, 900);
        w.show();
        QVERIFY(QTest::qWaitForWindowActive(&w));
        waitLoaded(&w);
        child<QTreeView>(&w, "commitList")->setCurrentIndex(model(&w)->index(0, 0));
        auto *diff = child<DiffView>(&w, "diffView");
        QTRY_COMPARE(diff->hunkCount(a), 2);
        auto *overlay = child<BusyOverlay>(&w, "filesBusy");
        auto *diffOverlay = child<BusyOverlay>(&w, "diffBusy");
        auto *stageAll = child<QToolButton>(&w, "stageAll");
        auto *rows = qobject_cast<FileListDelegate *>(child<QTreeView>(&w, "fileList")->itemDelegate());
        QVERIFY(rows);
        QTRY_VERIFY(stageAll->isVisible());
        QVERIFY(!diff->actionsBusy() && !overlay->isRunning() && !diffOverlay->isRunning() && !rows->isBusy());

        // Click a.txt's first "Stage hunk": git runs in the background, no button acts and the diff
        // and the file list show a spinner until the refreshed diff is shown.
        diff->scrollToFile(a);
        QTextBlock hunkLine;
        for (QTextBlock blk = diff->document()->begin(); blk.isValid(); blk = blk.next())
            if (blk.text().startsWith(QStringLiteral("@@ -2,7"))) hunkLine = blk;
        QVERIFY(hunkLine.isValid());
        const QPoint button(diff->viewport()->width() - 20, diff->cursorRect(QTextCursor(hunkLine)).center().y());
        QTest::mouseClick(diff->viewport(), Qt::LeftButton, {}, button);
        QVERIFY(diff->actionsBusy());
        QVERIFY(overlay->isRunning());
        QCOMPARE(overlay->text(), QStringLiteral("Staging…"));
        QVERIFY(diffOverlay->isRunning());
        QCOMPARE(diffOverlay->text(), QStringLiteral("Staging…"));
        QVERIFY(rows->isBusy());
        QVERIFY(!stageAll->isVisible());
        // A second click, and another file's button, do nothing meanwhile.
        QTest::mouseClick(diff->viewport(), Qt::LeftButton, {}, button);
        QMetaObject::invokeMethod(diff, "fileActionRequested", Q_ARG(QString, b), Q_ARG(int, DiffView::StageAction));

        QTRY_VERIFY(!diff->actionsBusy());
        QVERIFY(!overlay->isRunning());
        QVERIFY(!diffOverlay->isRunning());
        QVERIFY(!rows->isBusy());
        QVERIFY(stageAll->isVisible());
        QCOMPARE(model(&w)->rowCount(), 3);   // the staged changes row came
        QVERIFY(m_selectedIsWorkdir(&w));
        QVERIFY(!diffText(&w).contains(QStringLiteral("+five")) && diffText(&w).contains(QStringLiteral("+forty")));
        QCOMPARE(r.git({"diff", "--cached", "--name-only"}).trimmed(), a);   // the hunk once, b.txt not
        QCOMPARE(r.git({"show", ":a.txt"}).count(QStringLiteral("five")), 1);
        QVERIFY(!r.git({"show", ":a.txt"}).contains(QStringLiteral("forty")));

        // The buttons act again.
        QMetaObject::invokeMethod(diff, "fileActionRequested", Q_ARG(QString, b), Q_ARG(int, DiffView::StageAction));
        QVERIFY(diff->actionsBusy());
        QTRY_VERIFY(!diff->actionsBusy());
        QCOMPARE(r.git({"diff", "--cached", "--name-only"}).trimmed(), QStringLiteral("a.txt\nb.txt"));
        QVERIFY(!diffFiles(&w).contains(b));
    }

    void onlySelectedFiles() {
        QByteArray text;
        for (int i = 1; i <= 60; ++i) text += QByteArray::number(i) + '\n';
        QByteArray twoHunks = text;
        twoHunks.replace("\n5\n", "\nfive\n").replace("\n40\n", "\nforty\n");
        test::TestRepo r;
        r.commit("Base", {{"a.txt", text}, {"b.txt", text}, {"c.txt", text}});
        r.write("a.txt", text + "a\n");
        r.write("b.txt", twoHunks);
        r.write("c.txt", text + "c\n");
        const QString a = QStringLiteral("a.txt"), b = QStringLiteral("b.txt"), c = QStringLiteral("c.txt");

        MainWindow w(r.path(), {});
        w.resize(1200, 900);
        w.show();
        waitLoaded(&w);
        child<QTreeView>(&w, "commitList")->setCurrentIndex(model(&w)->index(0, 0));
        QTRY_COMPARE(diffFiles(&w), QStringList({a, b, c}));
        auto *diff = child<DiffView>(&w, "diffView");
        auto *files = child<QTreeView>(&w, "fileList");
        auto *fileModel = qobject_cast<FileListModel *>(files->model());
        auto selectedPaths = [&] {
            QStringList out;
            for (const QModelIndex &i : files->selectionModel()->selectedIndexes()) out << i.data(FileListModel::PathRole).toString();
            return out;
        };

        // Nothing selected: everything. Select b.txt: only it.
        child<QCheckBox>(&w, "onlySelectedFiles")->setChecked(true);
        QCOMPARE(diffFiles(&w), QStringList({a, b, c}));
        files->selectionModel()->setCurrentIndex(fileModel->indexOfPath(b), QItemSelectionModel::ClearAndSelect);
        QCOMPARE(diffFiles(&w), QStringList({b}));

        // Staging one of its hunks keeps it shown (the index row appears: a reload).
        QMetaObject::invokeMethod(diff, "hunkActionRequested", Q_ARG(QString, b), Q_ARG(int, 0), Q_ARG(int, DiffView::StageAction));
        QTRY_COMPARE(model(&w)->rowCount(), 3);
        QTRY_COMPARE(diff->hunkCount(b), 1);
        QCOMPARE(diffFiles(&w), QStringList({b}));
        QCOMPARE(selectedPaths(), QStringList({b}));

        // Staging its last hunk: the next file is shown and selected.
        QMetaObject::invokeMethod(diff, "hunkActionRequested", Q_ARG(QString, b), Q_ARG(int, 0), Q_ARG(int, DiffView::StageAction));
        QTRY_COMPARE(diffFiles(&w), QStringList({c}));
        QCOMPARE(selectedPaths(), QStringList({c}));

        // No next file: the one before.
        QMetaObject::invokeMethod(diff, "fileActionRequested", Q_ARG(QString, c), Q_ARG(int, DiffView::StageAction));
        QTRY_COMPARE(diffFiles(&w), QStringList({a}));
        QCOMPARE(selectedPaths(), QStringList({a}));

        // Unchecked: all files again.
        r.write("c.txt", text + "c\nmore\n");
        child<QCheckBox>(&w, "onlySelectedFiles")->setChecked(false);
        QTRY_COMPARE(diffFiles(&w), QStringList({a, c}));
        Settings::instance().onlySelectedFiles = false;
    }

    void commitRangeDiff() {
        const QByteArray text = "one\ntwo\n";
        test::TestRepo r;
        r.commit("Base", {{"base.txt", text}});
        r.commit("A", {{"a.txt", text}});
        r.commit("B", {{"b.txt", text}});
        r.commit("C", {{"c.txt", text}});
        MainWindow w(r.path(), {});
        w.resize(1200, 900);
        w.show();
        waitLoaded(&w);
        QCOMPARE(model(&w)->rowCount(), 4);
        auto *list = child<QTreeView>(&w, "commitList");
        auto click = [&](int row, Qt::KeyboardModifiers mods) {
            const QModelIndex i = model(&w)->index(row, 1);
            list->scrollTo(i);
            QTest::mouseClick(list->viewport(), Qt::LeftButton, mods, list->visualRect(i).center());
        };
        const QString base = QStringLiteral("base.txt"), a = QStringLiteral("a.txt"), b = QStringLiteral("b.txt"),
                      c = QStringLiteral("c.txt");

        // Shift+click: the two newest commits together.
        click(0, Qt::NoModifier);
        QTRY_COMPARE(diffFiles(&w), QStringList({c}));
        click(1, Qt::ShiftModifier);
        QTRY_COMPARE(diffFiles(&w), QStringList({b, c}));
        QVERIFY(diffText(&w).contains(QStringLiteral("Combined diff of 2 commits")));
        QCOMPARE(list->selectionModel()->selectedRows().size(), 2);

        // Down to the root commit: everything is added.
        click(3, Qt::ShiftModifier);
        QTRY_COMPARE(diffFiles(&w), QStringList({a, b, base, c}));
        QVERIFY(diffText(&w).contains(QStringLiteral("Combined diff of 4 commits")));

        // A plain click: one commit again.
        click(2, Qt::NoModifier);
        QTRY_COMPARE(diffFiles(&w), QStringList({a}));
        QVERIFY(!diffText(&w).contains(QStringLiteral("Combined diff")));
        QCOMPARE(list->selectionModel()->selectedRows().size(), 1);
        shot(&w, "commit-range");
    }

    void reflogLostCommits() {
        test::TestRepo r;
        r.commit("Base", {{"f", "1\n"}});
        r.commit("Keep", {{"f", "2\n"}});
        const QString lostId = r.commit("Lost work", {{"f", "3\n"}});
        r.git({"reset", "-q", "--hard", "HEAD~1"});
        MainWindow w(r.path(), {});
        w.resize(1200, 900);
        w.show();
        waitLoaded(&w);
        QCOMPARE(model(&w)->rowCount(), 2);

        // File > Reflog (F3): HEAD's reflog, the commit reset away marked lost.
        QAction *action = nullptr;
        for (QAction *a : w.findChildren<QAction *>())
            if (a->text().contains(QStringLiteral("Reflo"))) action = a;
        QVERIFY(action);
        QCOMPARE(action->shortcut(), QKeySequence(Qt::Key_F3));
        action->trigger();
        auto *win = w.findChild<ReflogWindow *>(QStringLiteral("reflogWindow"));
        QVERIFY(win);
        QVERIFY(win->isVisible());
        auto *table = child<QTreeWidget>(win, "reflogTable");
        QTRY_COMPARE(table->topLevelItemCount(), 4);
        QCOMPARE(table->topLevelItem(0)->text(0), QStringLiteral("HEAD@{0}"));
        QCOMPARE(table->topLevelItem(0)->text(2), QStringLiteral("reset: moving to HEAD~1"));
        QCOMPARE(table->topLevelItem(1)->text(1), lostId.left(10) + QStringLiteral("  (lost)"));
        QCOMPARE(table->topLevelItem(1)->text(3), QStringLiteral("Lost work"));
        QCOMPARE(table->topLevelItem(3)->text(2), QStringLiteral("commit (initial): Base"));
        QVERIFY(child<QLabel>(win, "reflogSummary")->text().contains(QStringLiteral("4 entries, 1 with a lost commit")));
        QCOMPARE(child<QComboBox>(win, "reflogRef")->currentText(), QStringLiteral("HEAD"));
        // HEAD@{0} is where HEAD is: nothing to diff.
        QVERIFY(!child<QPushButton>(win, "reflogDiff")->isEnabled());

        // Only the lost ones.
        child<QCheckBox>(win, "reflogOnlyLost")->setChecked(true);
        QCOMPARE(table->topLevelItemCount(), 1);
        QCOMPARE(table->currentItem()->text(3), QStringLiteral("Lost work"));
        shot(win, QStringLiteral("reflog"));

        // Shown in the list: the commit list gets it, labelled with its entry, and selects it.
        QTest::mouseClick(child<QPushButton>(win, "reflogShow"), Qt::LeftButton);
        QTRY_COMPARE(selectedId(&w), lostId);
        QCOMPARE(model(&w)->rowCount(), 3);
        const QList<RefInfo> labels = model(&w)->refsFor(Oid::fromHex(lostId));
        QCOMPARE(labels.size(), 1);
        QCOMPARE(labels[0].name, QStringLiteral("HEAD@{1}"));
        QTRY_VERIFY(diffText(&w).contains(QStringLiteral("Lost work")));
        shot(&w, QStringLiteral("reflog-in-list"));

        // All entries again, the lost one still selected; diffed with where HEAD is now.
        child<QCheckBox>(win, "reflogOnlyLost")->setChecked(false);
        QTRY_COMPARE(table->topLevelItemCount(), 4);
        QCOMPARE(table->currentItem()->text(0), QStringLiteral("HEAD@{1}"));
        QVERIFY(child<QPushButton>(win, "reflogDiff")->isEnabled());
        QTest::mouseClick(child<QPushButton>(win, "reflogDiff"), Qt::LeftButton);
        QTRY_VERIFY(diffText(&w).contains(QStringLiteral("Diff from HEAD@{1}")));
        QTRY_COMPARE(diffFiles(&w), QStringList({"f"}));
        QVERIFY(diffText(&w).contains(QStringLiteral("-3")));
        QVERIFY(diffText(&w).contains(QStringLiteral("+2")));

        // A branch keeps it: no longer lost; the window follows the refs.
        r.git({"branch", "-q", "saved", lostId});
        w.currentTab()->rereadRefs();
        QTRY_VERIFY(child<QLabel>(win, "reflogSummary")->text().contains(QStringLiteral("every commit listed")));
        QCOMPARE(table->topLevelItem(1)->text(1), lostId.left(10));

        // The label's menu takes the commit out of the list again.
        auto pick = [this](const QString &text) {
            QTimer::singleShot(100, this, [text] {
                auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
                if (!menu) return;
                for (QAction *a : menu->actions())
                    if (a->text() == text) menu->setActiveAction(a);
                QTest::keyClick(menu, Qt::Key_Return);
            });
        };
        pick(QStringLiteral("Remove from the list"));
        emit child<CommitListView>(&w, "commitList")->refContextMenu(0, labels[0], w.mapToGlobal(QPoint(200, 200)));
        QTRY_COMPARE(model(&w)->rowCount(), 2);
        const QList<RefInfo> after = model(&w)->refsFor(Oid::fromHex(lostId));   // the branch "saved" only
        QCOMPARE(after.size(), 1);
        QCOMPARE(after[0].name, QStringLiteral("saved"));

        // A branch label's menu shows that branch's reflog.
        RefInfo master;
        master.kind = RefInfo::LocalBranch;
        master.fullName = QStringLiteral("refs/heads/master");
        master.name = QStringLiteral("master");
        pick(QStringLiteral("Show this branch's reflog"));
        emit child<CommitListView>(&w, "commitList")->refContextMenu(0, master, w.mapToGlobal(QPoint(200, 200)));
        QCOMPARE(win->ref(), QStringLiteral("refs/heads/master"));
        QTRY_COMPARE(child<QComboBox>(win, "reflogRef")->currentText(), QStringLiteral("master"));
        QTRY_COMPARE(table->topLevelItemCount(), 4);
        QCOMPARE(table->topLevelItem(0)->text(0), QStringLiteral("master@{0}"));
        QCOMPARE(child<QComboBox>(win, "reflogRef")->count(), 3);   // HEAD, master, saved
        w.close();
    }

    void movedCode() {
        // first() moves from a.c to b.c.
        const QByteArray first = "int first(void)\n{\n    return compute_something(1, 2, 3);\n}\n";
        const QByteArray second = "int second(void)\n{\n    return other_thing(4, 5);\n}\n";
        test::TestRepo r;
        r.commit("Base", {{"a.c", first + "\n" + second}, {"b.c", "int z;\n"}});
        const QString id = r.commit("Move first() to b.c", {{"a.c", second}, {"b.c", "int z;\n" + first}});
        Settings::instance().markMoved = true;
        MainWindow w(r.path(), {});
        w.resize(1200, 900);
        w.show();
        waitLoaded(&w);
        selectId(&w, id);
        auto *view = child<DiffView>(&w, "diffView");
        QTRY_COMPARE(view->moves().size(), 1);
        QCOMPARE(view->moves()[0].newLength, 4);
        shot(&w, QStringLiteral("moved-code"));

        // The removed end links to the added one: clicking it selects those lines.
        auto lineFile = [view] { return view->lineInfoAt(view->cursorRect().center()).path; };
        QRectF link = view->moveLink(0, true);
        QVERIFY(!link.isNull());
        QVERIFY(view->moveCompareLink(0, true).isNull());   // moved as it was: nothing to compare
        QTest::mouseClick(view->viewport(), Qt::LeftButton, {}, link.center().toPoint());
        QVERIFY(view->textCursor().selectedText().contains(QStringLiteral("compute_something")));
        QCOMPARE(lineFile(), QStringLiteral("b.c"));
        // And back.
        link = view->moveLink(0, false);
        QVERIFY(!link.isNull());
        QTest::mouseClick(view->viewport(), Qt::LeftButton, {}, link.center().toPoint());
        QCOMPARE(lineFile(), QStringLiteral("a.c"));
        bool old = false;
        QCOMPARE(view->moveAt(view->cursorRect().center(), &old), 0);
        QVERIFY(old);
        // The other end in a folded file: the link opens it.
        view->setFolded(QStringLiteral("b.c"), true);
        QVERIFY(view->isFolded(QStringLiteral("b.c")));
        link = view->moveLink(0, true);
        QVERIFY(!link.isNull());
        QTest::mouseClick(view->viewport(), Qt::LeftButton, {}, link.center().toPoint());
        QVERIFY(!view->isFolded(QStringLiteral("b.c")));
        QCOMPARE(lineFile(), QStringLiteral("b.c"));
        QVERIFY(view->textCursor().selectedText().contains(QStringLiteral("compute_something")));

        // Side by side too.
        child<QToolButton>(&w, "viewSplit")->click();
        auto splitRows = [&] {   // a context line shows on both sides of its row
            for (const QString &l : diffText(&w).split(QLatin1Char('\n')))
                if (l.count(QStringLiteral("int second(void)")) == 2) return true;
            return false;
        };
        QTRY_VERIFY(splitRows());
        QCOMPARE(view->moves().size(), 1);
        QVERIFY(!view->moveLink(0, true).isNull());
        QVERIFY(view->goToMoveEnd(0, true));
        QCOMPARE(lineFile(), QStringLiteral("b.c"));
        shot(&w, QStringLiteral("moved-code-split"));
        child<QToolButton>(&w, "viewUnified")->click();

        // The preference turns it off.
        Settings::instance().markMoved = false;
        w.currentTab()->settingsChanged(false);
        QTRY_VERIFY(diffText(&w).contains(QStringLiteral("compute_something")));
        QVERIFY(view->moves().isEmpty());
        Settings::instance().markMoved = true;
        w.close();
    }

    void movedAndEdited() {
        // compute() moves from a.c to b.c, a line in its middle changed on the way.
        const QByteArray before = "int compute(int x)\n{\n    int a = prepare_input(x);\n    int b = transform_value(a, 3);\n"
                                  "    int c = finish_up(b);\n    return combine(a, b, c);\n}\n";
        QByteArray after = before;
        after.replace("transform_value(a, 3)", "transform_value(a, 4)");
        test::TestRepo r;
        r.commit("Base", {{"a.c", "int keep_a;\n" + before}, {"b.c", "int keep_b;\n"}});
        const QString id = r.commit("Move compute() to b.c", {{"a.c", "int keep_a;\n"}, {"b.c", "int keep_b;\n" + after}});
        Settings::instance().markMoved = true;
        MainWindow w(r.path(), {});
        w.resize(1200, 900);
        w.show();
        waitLoaded(&w);
        selectId(&w, id);
        auto *view = child<DiffView>(&w, "diffView");
        QTRY_COMPARE(view->moves().size(), 1);
        QVERIFY(view->moves()[0].edited);
        QCOMPARE(view->moves()[0].newLength, 7);
        // Both ends link to each other, with "compare" after the link.
        for (bool old : {true, false}) {
            const QRectF link = view->moveLink(0, old), compare = view->moveCompareLink(0, old);
            QVERIFY(!link.isNull() && !compare.isNull());
            QVERIFY(compare.left() > link.right());
        }
        // The changed line is part of the run: going to the added end selects it too.
        QVERIFY(view->goToMoveEnd(0, true));
        QVERIFY(view->textCursor().selectedText().contains(QStringLiteral("transform_value(a, 4)")));
        QVERIFY(view->textCursor().selectedText().contains(QStringLiteral("combine(a, b, c)")));
        shot(&w, QStringLiteral("moved-edited"));

        // The diff of the two ends.
        const DiffResult d = view->moveDiff(0);
        QCOMPARE(d.files.size(), 1);
        QCOMPARE(d.files[0].title, QStringLiteral("Moved from a.c:2 to b.c:2"));
        QCOMPARE(d.files[0].lines, (QStringList{QStringLiteral("@@ -2,7 +2,7 @@"), QStringLiteral(" int compute(int x)"),
                                                QStringLiteral(" {"), QStringLiteral("     int a = prepare_input(x);"),
                                                QStringLiteral("-    int b = transform_value(a, 3);"),
                                                QStringLiteral("+    int b = transform_value(a, 4);"),
                                                QStringLiteral("     int c = finish_up(b);"),
                                                QStringLiteral("     return combine(a, b, c);"), QStringLiteral(" }")}));
        // "compare" shows it in a popup.
        QRectF compare = view->moveCompareLink(0, false);
        if (compare.isNull()) {   // scrolled away by goToMoveEnd()
            QVERIFY(view->goToMoveEnd(0, true));
            compare = view->moveCompareLink(0, false);
        }
        QVERIFY(!compare.isNull());
        QTest::mouseClick(view->viewport(), Qt::LeftButton, {}, compare.center().toPoint());
        auto *popup = view->findChild<QFrame *>(QStringLiteral("moveDiff"));
        QVERIFY(popup);
        QTRY_VERIFY(popup->isVisible());
        auto *inner = popup->findChild<DiffView *>(QStringLiteral("moveDiffView"));
        QVERIFY(inner);
        const QString text = inner->toPlainText();
        QVERIFY(text.contains(QStringLiteral("transform_value(a, 3)")));
        QVERIFY(text.contains(QStringLiteral("transform_value(a, 4)")));
        QVERIFY(text.contains(QStringLiteral("return combine(a, b, c);")));
        QVERIFY(inner->moves().isEmpty());
        shot(popup, QStringLiteral("moved-edited-compare"));
        QTest::keyClick(popup, Qt::Key_Escape);
        QTRY_VERIFY(!popup->isVisible());
        w.close();
    }

    void foldFiles() {
        // A commit changing a source file, a generated one, a lock file and 1,600 lines of another.
        auto numbered = [](const char *word) {
            QByteArray t;
            for (int i = 1; i <= 800; ++i) t += word + QByteArray(" ") + QByteArray::number(i) + '\n';
            return t;
        };
        test::TestRepo r;
        r.commit("Base", {{".gitattributes", "gen/* linguist-generated\n"}, {"a.c", "int a = 1;\n"}, {"big.txt", numbered("line")},
                          {"gen/out.c", "int generated_one;\n"}, {"package-lock.json", "{ \"v\": 1 }\n"}});
        const QString id = r.commit("Change", {{"a.c", "int a = 2;\n"}, {"big.txt", numbered("changed")},
                                               {"gen/out.c", "int generated_two;\n"}, {"package-lock.json", "{ \"v\": 2 }\n"}});
        const QString lockOnly = r.commit("Lock file only", {{"package-lock.json", "{ \"v\": 3 }\n"}});
        MainWindow w(r.path(), {});
        w.resize(1200, 900);
        w.show();
        waitLoaded(&w);
        selectId(&w, id);
        auto *view = child<DiffView>(&w, "diffView");
        QTRY_VERIFY(view->files().contains(QStringLiteral("big.txt")));
        const QString a = QStringLiteral("a.c"), big = QStringLiteral("big.txt"), gen = QStringLiteral("gen/out.c"),
                      lock = QStringLiteral("package-lock.json");
        QVERIFY(!view->isFolded(a));
        QVERIFY(view->isFolded(big) && view->isFolded(gen) && view->isFolded(lock));
        QString text = diffText(&w);
        QVERIFY(text.contains(QStringLiteral("int a = 2;")));
        QVERIFY(!text.contains(QStringLiteral("generated_two")) && !text.contains(QStringLiteral("changed 400")));
        QVERIFY(text.contains(QStringLiteral("Generated file · 2 lines changed")));
        QVERIFY(text.contains(QStringLiteral("Large diff · ")));
        shot(&w, QStringLiteral("fold-files"));

        // "Show" opens a folded file.
        auto click = [&](const QRectF &b) {
            QVERIFY(!b.isNull());
            QTest::mouseClick(view->viewport(), Qt::LeftButton, {}, b.center().toPoint());
        };
        click(view->unfoldButton(gen));
        QVERIFY(!view->isFolded(gen));
        QVERIFY(diffText(&w).contains(QStringLiteral("generated_two")));
        // The arrow folds and opens.
        click(view->foldButton(a));
        QVERIFY(view->isFolded(a));
        QVERIFY(!diffText(&w).contains(QStringLiteral("int a = 2;")));
        QVERIFY(diffText(&w).contains(QStringLiteral("2 lines changed")));
        // It stays folded when the diff is shown again (side by side here).
        child<QToolButton>(&w, "viewSplit")->click();
        QTRY_VERIFY(view->sideBySide());
        QVERIFY(view->isFolded(a) && !view->isFolded(gen) && view->isFolded(big));
        child<QToolButton>(&w, "viewUnified")->click();
        QTRY_VERIFY(!view->sideBySide());
        click(view->foldButton(a));
        QVERIFY(!view->isFolded(a));

        // Going to a line of a folded file opens it; folding it from the sticky header keeps its
        // header at the top.
        QVERIFY(view->scrollToLine(big, 400, true));
        QVERIFY(!view->isFolded(big));
        QCOMPARE(view->fileAtTop(), big);
        const QRectF arrow = view->foldButton(big);
        QVERIFY(!arrow.isNull() && arrow.top() < 40);   // the sticky header's
        click(arrow);
        QVERIFY(view->isFolded(big));
        QVERIFY(!view->unfoldButton(big).isNull());   // in view (the rest fits: nothing to scroll)

        // All at once.
        view->setAllFolded(true);
        for (const QString &f : {a, big, gen, lock}) QVERIFY2(view->isFolded(f), qPrintable(f));
        QVERIFY(!view->anyFolded(false));
        view->setAllFolded(false);
        for (const QString &f : {a, big, gen, lock}) QVERIFY2(!view->isFolded(f), qPrintable(f));

        // A file alone isn't folded.
        selectId(&w, lockOnly);
        QTRY_VERIFY(diffText(&w).contains(QStringLiteral("\"v\": 3")));
        QVERIFY(!view->isFolded(lock));
        w.close();
    }

    void expandContext() {
        // A commit changes lines 30 and 70 of 100: 26 unchanged lines before the first hunk, 33
        // between the hunks, 27 after the last one.
        auto numbered = [](QMap<int, QByteArray> changed) {
            QByteArray t;
            for (int i = 1; i <= 100; ++i) t += changed.value(i, "line") + ' ' + QByteArray::number(i) + '\n';
            return t;
        };
        test::TestRepo r;
        r.commit("Base", {{"f.txt", numbered({})}});
        const QString id = r.commit("Change two lines", {{"f.txt", numbered({{30, "changed"}, {70, "changed"}})}});
        // Local changes at lines 10 and 80, for staging below.
        r.write("f.txt", numbered({{10, "local"}, {30, "changed"}, {70, "changed"}, {80, "local"}}));
        const QString f = QStringLiteral("f.txt");
        MainWindow w(r.path(), {});
        w.resize(1200, 1000);
        w.show();
        waitLoaded(&w);
        selectId(&w, id);
        auto *view = child<DiffView>(&w, "diffView");
        auto shown = [&](int line) {   // the unchanged line is shown, in either layout
            const QString text = QStringLiteral("line %1").arg(line);
            for (const QString &l : diffText(&w).split(QLatin1Char('\n')))
                if (l.trimmed() == text || l.trimmed().startsWith(text + QLatin1Char(' '))) return true;
            return false;
        };
        auto button = [&](int gap, int how) { return view->gapButton(f, gap, how); };
        auto click = [&](int gap, int how) {
            const QRectF b = button(gap, how);
            QVERIFY2(!b.isNull(), qPrintable(QStringLiteral("gap %1, button %2").arg(gap).arg(how)));
            QTest::mouseClick(view->viewport(), Qt::LeftButton, {}, b.center().toPoint());
        };
        QTRY_VERIFY(!button(1, DiffView::ExpandAll).isNull());
        // Before the first hunk: lines above it, not below the one above; after the last: the reverse.
        QVERIFY(!button(0, DiffView::ExpandUp).isNull());
        QVERIFY(button(0, DiffView::ExpandDown).isNull());
        QVERIFY(!button(1, DiffView::ExpandUp).isNull());
        QVERIFY(!button(1, DiffView::ExpandDown).isNull());
        QVERIFY(button(2, DiffView::ExpandUp).isNull());
        QVERIFY(!button(2, DiffView::ExpandDown).isNull());
        QVERIFY(!button(2, DiffView::ExpandAll).isNull());
        QVERIFY(view->canExpand(f));
        QVERIFY(!view->hasExpanded(f));
        QVERIFY(!shown(50) && !shown(10));
        const int hunkLines = view->hunkCount(f);
        QCOMPARE(hunkLines, 2);
        shot(&w, QStringLiteral("expand-context"));

        // 20 lines above the second hunk; its buttons then go on a row above them, the 13 left in one.
        click(1, DiffView::ExpandUp);
        QTRY_VERIFY(shown(50));
        QVERIFY(shown(47) && shown(66) && !shown(46));
        QVERIFY(button(1, DiffView::ExpandUp).isNull());
        QVERIFY(!button(1, DiffView::ExpandAll).isNull());
        QVERIFY(view->hasExpanded(f));
        // The lines are numbered and belong to no hunk.
        QVERIFY(view->scrollToLine(f, 50, true));
        const DiffLineInfo info = view->lineInfoAt(view->cursorRect().center());
        QCOMPARE(info.newLine, 50);
        QCOMPARE(info.oldLine, 50);
        QCOMPARE(info.hunk, -1);
        QCOMPARE(view->hunkCount(f), 2);
        view->scrollToTop();
        QTRY_VERIFY(!button(1, DiffView::ExpandAll).isNull());
        shot(&w, QStringLiteral("expand-context-up"));
        click(1, DiffView::ExpandAll);
        QTRY_VERIFY(shown(34) && shown(46));
        QVERIFY(button(1, DiffView::ExpandAll).isNull());

        // After the last hunk: 20 lines, then the 7 left.
        view->verticalScrollBar()->setValue(view->verticalScrollBar()->maximum());
        QTRY_VERIFY(!button(2, DiffView::ExpandDown).isNull());
        click(2, DiffView::ExpandDown);
        QTRY_VERIFY(shown(93));
        QVERIFY(!shown(94));
        view->verticalScrollBar()->setValue(view->verticalScrollBar()->maximum());
        QTRY_VERIFY(!button(2, DiffView::ExpandAll).isNull());
        QVERIFY(button(2, DiffView::ExpandDown).isNull());   // 7 left: one button
        click(2, DiffView::ExpandAll);
        QTRY_VERIFY(shown(100));
        QVERIFY(button(2, DiffView::ExpandAll).isNull());

        // Collapsed, and the whole file.
        view->collapseExpanded(f);
        QVERIFY(!shown(50) && !view->hasExpanded(f));
        QVERIFY(view->expandWholeFile(f));
        for (int i : {1, 26, 34, 66, 74, 100}) QVERIFY2(shown(i), qPrintable(QString::number(i)));
        QVERIFY(!view->canExpand(f));
        QCOMPARE(view->hunkCount(f), 2);

        // Side by side: the lines on both sides; and kept through switching back.
        child<QToolButton>(&w, "viewSplit")->click();
        auto bothSides = [&](int line) {
            const QString text = QStringLiteral("line %1 ").arg(line);
            for (const QString &l : diffText(&w).split(QLatin1Char('\n')))
                if ((l + QLatin1Char(' ')).count(text) == 2) return true;
            return false;
        };
        QTRY_VERIFY(bothSides(50));
        shot(&w, QStringLiteral("expand-context-split"));
        child<QToolButton>(&w, "viewUnified")->click();
        QTRY_VERIFY(!bothSides(50) && shown(50));

        // Another diff of the file (more context) starts over.
        auto *context = child<QSpinBox>(&w, "contextSpin");
        context->setValue(5);
        QTRY_VERIFY(!shown(50));
        QVERIFY(shown(25) && !shown(24));   // the hunks' own context
        QVERIFY(!view->hasExpanded(f));
        context->setValue(3);
        QTRY_VERIFY(!diffText(&w).contains(QStringLiteral("line 25")));
        child<QToolButton>(&w, "viewSplit")->click();
        QTRY_VERIFY(bothSides(27));
        QVERIFY(!button(1, DiffView::ExpandUp).isNull());
        QVERIFY(!button(2, DiffView::ExpandAll).isNull());
        shot(&w, QStringLiteral("expand-context-split-gaps"));
        child<QToolButton>(&w, "viewUnified")->click();
        QTRY_VERIFY(!bothSides(27));

        // Local changes: shown lines don't change what a hunk stages.
        auto *list = child<QTreeView>(&w, "commitList");
        list->setCurrentIndex(model(&w)->index(0, 0));
        QTRY_VERIFY(m_selectedIsWorkdir(&w));
        QTRY_COMPARE(view->hunkCount(f), 2);
        QTRY_VERIFY(!button(1, DiffView::ExpandUp).isNull());
        shot(&w, QStringLiteral("expand-context-local"));
        click(1, DiffView::ExpandUp);
        QTRY_VERIFY(shown(60));
        QMetaObject::invokeMethod(view, "hunkActionRequested", Q_ARG(QString, f), Q_ARG(int, 1),
                                  Q_ARG(int, DiffView::StageAction));
        QTRY_VERIFY(r.git({"diff", "--cached"}).contains(QStringLiteral("+local 80")));
        QVERIFY(!r.git({"diff", "--cached"}).contains(QStringLiteral("local 10")));
        QTRY_COMPARE(view->hunkCount(f), 1);
        QVERIFY(!shown(60));   // that diff of the file changed
        w.close();
    }

    void diffOptionsAndWhitespaceErrors() {
        Settings &st = Settings::instance();
        auto restore = qScopeGuard([&st] {
            st.ignoreAllSpace = st.ignoreSpaceAtEol = st.ignoreBlankLines = st.indentHeuristic = false;
            st.diffAlgorithm = 0;
            st.whitespaceErrors = true;
        });
        test::TestRepo r;
        r.commit("Base", {{"crlf.txt", "one\r\ntwo\r\nthree\r\n"}, {"ws.txt", "a b\nkeep\n4\n"}});
        // Added: trailing spaces, a space before a tab in the indent, a changed CRLF line.
        const QString id = r.commit("Change", {{"crlf.txt", "one\r\nTWO\r\nthree\r\n"},
                                               {"ws.txt", "ab\nkeep\n4  \n \tindented\n"}});
        MainWindow w(r.path(), {});
        w.resize(1200, 900);
        w.show();
        waitLoaded(&w);
        selectId(&w, id);
        auto *view = child<DiffView>(&w, "diffView");
        QTRY_VERIFY(diffText(&w).contains(QStringLiteral("+ab")));
        // The carriage returns are shown, and the rows stay in step with their lines.
        const QChar cr(0x240d);
        QVERIFY(diffText(&w).contains(QStringLiteral("+TWO") + cr + QLatin1Char('\n')));
        QVERIFY(view->scrollToLine(QStringLiteral("crlf.txt"), 3, true));
        QCOMPARE(view->lineInfoAt(view->cursorRect().center()).newLine, 3);
        QVERIFY(view->scrollToLine(QStringLiteral("ws.txt"), 4, true));
        QCOMPARE(view->lineInfoAt(view->cursorRect().center()).newLine, 4);
        auto pointAt = [&](const QString &rowText, int column) {
            for (QTextBlock b = view->document()->begin(); b.isValid(); b = b.next()) {
                if (b.text() != rowText) continue;
                QTextCursor c(b);
                c.setPosition(b.position() + column);
                return view->cursorRect(c).center() + QPoint(2, 0);
            }
            return QPoint(-1, -1);
        };
        view->scrollToTop();
        QCOMPARE(view->whitespaceErrorAt(pointAt(QStringLiteral("+4  "), 3)), QStringLiteral("Trailing white space"));
        QCOMPARE(view->whitespaceErrorAt(pointAt(QStringLiteral("+4  "), 1)), QString());
        QCOMPARE(view->whitespaceErrorAt(pointAt(QStringLiteral("+ \tindented"), 1)),
                 QStringLiteral("Space before a tab in the indent"));
        QCOMPARE(view->whitespaceErrorAt(pointAt(QStringLiteral("+TWO") + cr, 4)),
                 QStringLiteral("Carriage return: the line ends with CRLF"));
        QCOMPARE(view->whitespaceErrorAt(pointAt(QStringLiteral("-a b"), 2)), QString());   // removed lines aren't checked
        shot(&w, QStringLiteral("whitespace-errors"));
        QCOMPARE(DiffView::whitespaceErrorRanges(QStringLiteral("  \t x\t ")), (QList<QPair<int, int>>{{0, 2}, {5, 2}}));
        QCOMPARE(DiffView::whitespaceErrorRanges(QStringLiteral(" \t ")), (QList<QPair<int, int>>{{0, 3}}));

        // The marks can be turned off.
        auto *marks = child<QAction>(&w, "whitespaceErrors");
        marks->trigger();
        QVERIFY(!st.whitespaceErrors && !view->whitespaceErrors());
        QCOMPARE(view->whitespaceErrorAt(pointAt(QStringLiteral("+4  "), 3)), QString());
        marks->trigger();
        QVERIFY(view->whitespaceErrors());

        // White space options in the ⋯ menu, -b also on the toolbar.
        child<QAction>(&w, "ignoreSpaceAtEol")->trigger();
        QTRY_VERIFY(!diffText(&w).contains(QStringLiteral("+4  ")));
        QVERIFY(st.ignoreSpaceAtEol);
        QVERIFY(diffText(&w).contains(QStringLiteral("+ab")));
        child<QAction>(&w, "ignoreAllSpace")->trigger();
        QTRY_VERIFY(!diffText(&w).contains(QStringLiteral("+ab")));
        QVERIFY(st.ignoreAllSpace);
        child<QAction>(&w, "ignoreAllSpace")->trigger();
        child<QAction>(&w, "ignoreSpaceAtEol")->trigger();
        QTRY_VERIFY(diffText(&w).contains(QStringLiteral("+4  ")));
        child<QToolButton>(&w, "ignoreSpace")->click();
        QVERIFY(child<QAction>(&w, "ignoreSpaceAction")->isChecked());
        QTRY_VERIFY(!diffText(&w).contains(QStringLiteral("+4  ")));
        child<QAction>(&w, "ignoreSpaceAction")->trigger();
        QVERIFY(!child<QToolButton>(&w, "ignoreSpace")->isChecked());
        QTRY_VERIFY(diffText(&w).contains(QStringLiteral("+4  ")));

        // The algorithm.
        child<Choice>(&w, "diffAlgorithm")->setCurrentIndex(2);
        QCOMPARE(st.diffAlgorithm, 2);
        child<QAction>(&w, "indentHeuristic")->trigger();
        QVERIFY(st.indentHeuristic);
        QTRY_VERIFY(diffText(&w).contains(QStringLiteral("+ab")));
        child<Choice>(&w, "diffAlgorithm")->setCurrentIndex(0);
        child<QAction>(&w, "indentHeuristic")->trigger();
        w.close();
    }

    void headerChips() {
        test::TestRepo r;
        auto setExec = [&](const QString &file, bool on) {
            const QString path = QDir(r.path()).filePath(file);
            const auto exe = QFileDevice::ExeOwner | QFileDevice::ExeUser | QFileDevice::ExeGroup | QFileDevice::ExeOther;
            QVERIFY(QFile::setPermissions(path, on ? QFile::permissions(path) | exe : QFile::permissions(path) & ~exe));
        };
        r.write("run.sh", "echo hi\n");
        r.write("tool.sh", "x\n");
        r.write("old.txt", textLines("line", 10));
        r.write("same.txt", "same\n");
        setExec("tool.sh", true);
        r.commit("Base");
        // run.sh made executable, tool.sh no longer (and changed), old.txt renamed and changed,
        // same.txt renamed as it is, new.sh added executable.
        setExec("run.sh", true);
        setExec("tool.sh", false);
        r.write("tool.sh", "y\n");
        r.git({"mv", "old.txt", "new.txt"});
        r.write("new.txt", textLines("line", 10).replace("line 5", "line five"));
        r.git({"mv", "same.txt", "moved.txt"});
        r.write("new.sh", "new\n");
        setExec("new.sh", true);
        const QString id = r.commit("Modes and renames");

        MainWindow w(r.path(), {});
        w.resize(1200, 900);
        w.show();
        waitLoaded(&w);
        selectId(&w, id);
        auto *view = child<DiffView>(&w, "diffView");
        QTRY_COMPARE(view->headerChips("run.sh"), QStringList{"+x"});
        QCOMPARE(view->headerChips("tool.sh"), QStringList{QStringLiteral("−x")});
        QCOMPARE(view->headerChips("new.sh"), QStringList{"executable"});
        QCOMPARE(view->headerChips("moved.txt"), QStringList{"renamed 100%"});
        QCOMPARE(view->headerChips("new.txt").size(), 1);
        QVERIFY(view->headerChips("new.txt").first().startsWith("renamed "));
        QVERIFY(view->headerChips("new.txt").first().endsWith("%"));
        // The lines the chips stand for are gone; files with nothing else to show say so.
        const QString text = diffText(&w);
        for (const char *gone : {"old mode", "new mode", "new file mode", "similarity index", "rename from", "rename to"})
            QVERIFY2(!text.contains(QLatin1String(gone)), gone);
        QCOMPARE(text.count(QStringLiteral("No changes to the content")), 2);   // run.sh and moved.txt
        QVERIFY(text.contains(QStringLiteral("+line five")));

        // Each chip's tooltip says what it means.
        view->scrollToFile("run.sh");
        QTRY_VERIFY(!view->headerChip("run.sh", 0).isNull());
        const QPoint at = view->headerChip("run.sh", 0).center().toPoint();
        QHelpEvent help(QEvent::ToolTip, at, view->viewport()->mapToGlobal(at));
        QApplication::sendEvent(view->viewport(), &help);
        QCOMPARE(QToolTip::text(), QStringLiteral("Made executable (mode 100644 → 100755)"));
        QToolTip::hideText();
        view->scrollToFile("moved.txt");
        QTRY_VERIFY(!view->headerChip("moved.txt", 0).isNull());
        shot(&w, QStringLiteral("header-chips"));
        w.close();
    }

    void markWordEverywhere() {
        test::TestRepo r;
        r.commit("Base", {{"a.c", "int m_foo = 1;\nint other;\n"}});
        const QString id = r.commit("Use m_foo", {{"a.c", "int m_foo = 2;\nint other;\nm_foo++;\nint x_m_foo = m_foo;\nfoo();\n"}});
        MainWindow w(r.path(), {});
        w.resize(1200, 900);
        w.show();
        waitLoaded(&w);
        selectId(&w, id);
        auto *view = child<DiffView>(&w, "diffView");
        QTRY_VERIFY(diffText(&w).contains(QStringLiteral("+m_foo++;")));
        auto pointAt = [&](const QString &rowText, int column) {
            for (QTextBlock b = view->document()->begin(); b.isValid(); b = b.next()) {
                if (b.text() != rowText) continue;
                QTextCursor c(b);
                c.setPosition(b.position() + column);
                return view->cursorRect(c).center() + QPoint(2, 0);
            }
            return QPoint(-1, -1);
        };
        // Double-clicking a word marks it as a whole word everywhere: the commit's subject, the
        // removed and added lines; not in x_m_foo, nor foo alone.
        QTest::mouseDClick(view->viewport(), Qt::LeftButton, {}, pointAt(QStringLiteral("+m_foo++;"), 2));
        QCOMPARE(view->markedWord(), QStringLiteral("m_foo"));
        QCOMPARE(view->markedWordCount(), 5);
        QCOMPARE(view->markedWordMarks().size(), 5);   // one per row
        QVERIFY(w.statusBar()->currentMessage().contains(QStringLiteral("5 places")));
        shot(&w, QStringLiteral("mark-word"));
        // Kept through another rendering; side by side, both sides of the changed line.
        child<QToolButton>(&w, "viewSplit")->click();
        QTRY_VERIFY(view->sideBySide() && diffText(&w).contains(QStringLiteral("int m_foo = 2;")));
        QTRY_COMPARE(view->markedWordCount(), 5);
        child<QToolButton>(&w, "viewUnified")->click();
        QTRY_VERIFY(diffText(&w).contains(QStringLiteral("+m_foo++;")));
        // Double-clicking it again clears the marks; Esc too.
        QTest::mouseDClick(view->viewport(), Qt::LeftButton, {}, pointAt(QStringLiteral("+int x_m_foo = m_foo;"), 15));
        QCOMPARE(view->markedWord(), QString());
        QCOMPARE(view->markedWordCount(), 0);
        QVERIFY(view->markedWordMarks().isEmpty());
        QTest::mouseDClick(view->viewport(), Qt::LeftButton, {}, pointAt(QStringLiteral("+foo();"), 2));
        QCOMPARE(view->markedWord(), QStringLiteral("foo"));
        QCOMPARE(view->markedWordCount(), 1);
        QTest::keyClick(view, Qt::Key_Escape);
        QCOMPARE(view->markedWord(), QString());
        w.close();
    }

    void enclosingFunction() {
        // Four functions; a commit changes a line in the middle of add() and of mul(), the line
        // right after main()'s "{" (main()'s function line is in that hunk), and two in pad().
        auto source = [](const QByteArray &mainLine) {
            QByteArray t = "#include <stdio.h>\n\n/* Adds. */\nint add(int a, int b)\n{\n    int s = a + b;\n";   // 1-6
            for (int i = 7; i <= 36; ++i) t += "    s += " + QByteArray::number(i) + ";\n";
            t += "    return s;\n}\n\n";                                                                 // 37-39
            t += "int mul(int a, int b)\n{\n    int p = a * b;\n";                                    // 40-42
            for (int i = 43; i <= 72; ++i) t += "    p *= " + QByteArray::number(i) + ";\n";
            t += "    return p;\n}\n\n";                                                                 // 73-75
            t += "int main(void)\n{\n" + mainLine + "    return add(1, 2) + mul(3, 4);\n}\n";          // 76-80
            t += "\nint pad(void)\n{\n";                                                               // 81-83
            for (int i = 84; i <= 143; ++i) t += "    step(" + QByteArray::number(i) + ");\n";
            t += "    return 0;\n}\n";                                                                 // 144-145
            return t;
        };
        test::TestRepo r;
        r.commit("Base", {{"src.c", source("    puts(\"hi\");\n")}});
        QByteArray changed = source("    puts(\"hello\");\n");
        changed.replace("    s += 20;\n", "    s -= 20;\n");
        changed.replace("    p *= 60;\n", "    p /= 60;\n");
        changed.replace("    step(100);\n", "    step(-100);\n");
        changed.replace("    step(130);\n", "    step(-130);\n");
        const QString id = r.commit("Change three functions", {{"src.c", changed}});
        const QString f = QStringLiteral("src.c");
        MainWindow w(r.path(), {});
        w.resize(1200, 520);
        w.show();
        waitLoaded(&w);
        selectId(&w, id);
        auto *view = child<DiffView>(&w, "diffView");
        QTRY_VERIFY(diffText(&w).contains(QStringLiteral("+    s -= 20;")));
        QCOMPARE(view->hunkCount(f), 5);
        auto rowOf = [&](const QString &text) {
            for (QTextBlock b = view->document()->begin(); b.isValid(); b = b.next())
                if (b.text() == text || (text.startsWith(QLatin1String("@@")) && b.text().startsWith(text))) return b.blockNumber();
            return -1;
        };
        // The row with `text` just below the sticky header (give or take one): the function then shown.
        auto functionAbove = [&](const QString &text) {
            const int row = rowOf(text);
            if (row < 1) return QStringLiteral("<no row %1>").arg(text);
            int line = 0;
            for (QTextBlock b = view->document()->begin(); b.isValid() && b.blockNumber() < row - 1; b = b.next())
                line += b.lineCount();
            view->verticalScrollBar()->setValue(line);
            if (view->verticalScrollBar()->value() != line) return QStringLiteral("<can't scroll to %1>").arg(text);
            return view->stickyFunction();
        };
        // In a hunk: what its "@@" line names, or a function line above in the hunk on the row's side.
        QCOMPARE(functionAbove(QStringLiteral("+    s -= 20;")), QStringLiteral("int add(int a, int b)"));
        QCOMPARE(functionAbove(QStringLiteral("+    p /= 60;")), QStringLiteral("int mul(int a, int b)"));
        QCOMPARE(functionAbove(QStringLiteral("@@ -75,7 +75,7 @@")), QStringLiteral("int mul(int a, int b)"));
        QCOMPARE(functionAbove(QStringLiteral("-    puts(\"hi\");")), QStringLiteral("int main(void)"));
        QCOMPARE(functionAbove(QStringLiteral("+    puts(\"hello\");")), QStringLiteral("int main(void)"));
        QCOMPARE(functionAbove(QStringLiteral("+    step(-100);")), QStringLiteral("int pad(void)"));
        shot(&w, QStringLiteral("sticky-function"));
        view->scrollToTop();
        QVERIFY(view->stickyFunction().isEmpty());   // no sticky header

        // "Whole function": add() from its comment to its "}", not the blank line after it.
        auto shown = [&](const QString &text) { return rowOf(QLatin1Char(' ') + text) >= 0; };
        auto click = [&](int hunk) {
            QVERIFY(view->scrollToHunk(f, hunk, 2));
            QTRY_VERIFY(!view->functionButton(f, hunk).isNull());
            QTest::mouseClick(view->viewport(), Qt::LeftButton, {}, view->functionButton(f, hunk).center().toPoint());
        };
        for (int h : {0, 1, 2}) QVERIFY(view->scrollToHunk(f, h, 2) && !view->functionButton(f, h).isNull());
        QVERIFY(!shown(QStringLiteral("/* Adds. */")));
        click(0);
        QTRY_VERIFY(shown(QStringLiteral("/* Adds. */")));
        for (const char *line : {"int add(int a, int b)", "{", "    s += 7;", "    s += 36;", "    return s;", "}"})
            QVERIFY2(shown(QLatin1String(line)), line);
        QVERIFY(!shown(QStringLiteral("#include <stdio.h>")));
        QVERIFY(!shown(QStringLiteral("int mul(int a, int b)")));
        QVERIFY(!shown(QStringLiteral("    p *= 43;")));
        QVERIFY(view->scrollToHunk(f, 0, 2));
        QTRY_VERIFY(view->functionButton(f, 0).isNull());   // all of it shown
        QCOMPARE(view->hunkCount(f), 5);
        // Read now: main() is all in its hunk, no button; mul() isn't.
        QVERIFY(view->scrollToHunk(f, 2, 2));
        QVERIFY(view->functionButton(f, 2).isNull());
        click(1);
        QTRY_VERIFY(shown(QStringLiteral("int mul(int a, int b)")));
        QVERIFY(shown(QStringLiteral("    p *= 43;")) && shown(QStringLiteral("    p *= 72;")));
        // Between the functions only the blank line is left out.
        QVERIFY(view->scrollToLine(f, 40, true));
        QTRY_VERIFY(!view->gapButton(f, 1, DiffView::ExpandAll).isNull());
        QVERIFY(view->scrollToHunk(f, 1, 2));
        QCOMPARE(view->functionButton(f, 1), QRectF());
        QVERIFY(!view->expandFunction(f, 1));
        // A function line shown above a hunk is what the sticky header names.
        QCOMPARE(functionAbove(QStringLiteral("     p *= 50;")), QStringLiteral("int mul(int a, int b)"));
        QCOMPARE(functionAbove(QStringLiteral("     s += 30;")), QStringLiteral("int add(int a, int b)"));
        shot(&w, QStringLiteral("whole-function"));

        // Side by side: the same, the old side for a removed line.
        child<QToolButton>(&w, "viewSplit")->click();
        QTRY_VERIFY(view->sideBySide());
        auto splitRowOf = [&](const QString &text) {
            for (QTextBlock b = view->document()->begin(); b.isValid(); b = b.next())
                if (b.text().contains(text)) return b.blockNumber();
            return -1;
        };
        QTRY_VERIFY(splitRowOf(QStringLiteral("puts(\"hello\");")) >= 0);
        {
            const int row = splitRowOf(QStringLiteral("puts(\"hello\");"));
            int line = 0;
            for (QTextBlock b = view->document()->begin(); b.isValid() && b.blockNumber() < row - 1; b = b.next())
                line += b.lineCount();
            view->verticalScrollBar()->setValue(line);
            QCOMPARE(view->stickyFunction(), QStringLiteral("int main(void)"));
        }
        child<QToolButton>(&w, "viewUnified")->click();
        QTRY_VERIFY(!view->sideBySide());

        // Card lines inserted above a diff shown (refs found after it) leave the buttons on their rows.
        Repository repo = Repository::open(r.path());
        DiffView v;
        v.resize(1000, 700);
        v.setVersionsReader([&repo](const DiffResult &d, const FileDiff &fd, QStringList *o, QStringList *n) {
            return DiffEngine::fileVersions(repo, d, fd, o, n);
        });
        v.show();
        CommitInfo c;
        c.id = Oid::fromHex(id);
        c.subject = QStringLiteral("Change three functions");
        c.rawMessage = c.subject.toUtf8();
        v.showHeader(c, {}, {}, {}, {}, QString());
        DiffOptions opts;
        opts.context = 3;
        v.appendDiff(DiffEngine::diffCommit(repo, c.id, opts));
        v.showNearby({c.id, {QStringLiteral("main")}, {QStringLiteral("v1.0")}, {QStringLiteral("v2.0")}}, 10);
        QVERIFY(!v.functionButton(f, 0).isNull());
        for (QTextBlock b = v.document()->begin(); b.isValid(); b = b.next()) {
            if (!b.text().startsWith(QLatin1String("@@ -17,"))) continue;
            const QRect row = v.cursorRect(QTextCursor(b));
            QVERIFY(qAbs(v.functionButton(f, 0).center().y() - row.center().y()) < row.height() / 2.0);
        }
        QVERIFY(v.expandFunction(f, 0));
        QVERIFY(v.document()->toPlainText().contains(QStringLiteral("\n /* Adds. */\n")));
        w.close();
    }

    void foldRenames() {
        // What counts as a rename of a line: identifiers swapped one for one, and nothing else.
        using Swaps = QList<QPair<QString, QString>>;
        QCOMPARE(DiffView::wordSwaps(QStringLiteral("a = m_foo + 1;"), QStringLiteral("a = m_bar + 1;")),
                 Swaps({{QStringLiteral("m_foo"), QStringLiteral("m_bar")}}));
        QCOMPARE(DiffView::wordSwaps(QStringLiteral("f(a, b)"), QStringLiteral("f(c, d)")),
                 Swaps({{QStringLiteral("a"), QStringLiteral("c")}, {QStringLiteral("b"), QStringLiteral("d")}}));
        QVERIFY(DiffView::wordSwaps(QStringLiteral("x(1)"), QStringLiteral("x(2)")).isEmpty());   // not words
        QVERIFY(DiffView::wordSwaps(QStringLiteral("foo.bar"), QStringLiteral("foo.baz()")).isEmpty());
        QVERIFY(DiffView::wordSwaps(QStringLiteral("a b"), QStringLiteral("a  b")).isEmpty());
        QVERIFY(DiffView::wordSwaps(QStringLiteral("same"), QStringLiteral("same")).isEmpty());

        // m_count becomes m_total on six lines in two files. On one line something else changes
        // too, and oldName becomes newName on two lines only: those stay changes. Text isn't code:
        // the same swap in notes.txt is a change.
        auto counter = [](const char *count, const char *name, const char *log) {
            QByteArray t = QByteArray("int Counter::get() const {\n    return ") + count + ";\n}\n\n" +
                           "void Counter::add(int n) {\n    " + count + " += n;\n    log(\"" + log + "\");\n}\n";
            for (int i = 9; i <= 28; ++i) t += "// filler " + QByteArray::number(i) + "\n";
            t += QByteArray("void Counter::reset() {\n    ") + count + " = 0;\n    " + name + "();\n}\n";   // 29-32
            for (int i = 33; i <= 52; ++i) t += "// filler " + QByteArray::number(i) + "\n";
            t += QByteArray("void Counter::print() {\n    printf(\"%d\", ") + count + ");\n    " + name + "();\n}\n";
            return t;
        };
        auto users = [](const char *count, const char *one) {
            return QByteArray("int total(const Counter &c) {\n    return c.") + count + ";\n}\n" +
                   "int next(const Counter &c) {\n    return c." + count + " + " + one + ";\n}\n" +
                   "int twice(const Counter &c) {\n    return c." + count + " * 2;\n}\n";
        };
        test::TestRepo r;
        auto notes = [](const char *count) { return QByteArray("a ") + count + "\nb " + count + "\nc " + count + "\n"; };
        r.commit("Base", {{"a.cpp", counter("m_count", "oldName", "add")}, {"b.cpp", users("m_count", "1")},
                          {"notes.txt", notes("m_count")}});
        const QString id = r.commit("Rename m_count", {{"a.cpp", counter("m_total", "newName", "added")},
                                                        {"b.cpp", users("m_total", "2")}, {"notes.txt", notes("m_total")}});
        Settings::instance().foldRenames = true;
        auto restore = qScopeGuard([] { Settings::instance().foldRenames = true; });
        MainWindow w(r.path(), {});
        w.resize(1200, 1000);
        w.show();
        waitLoaded(&w);
        selectId(&w, id);
        auto *view = child<DiffView>(&w, "diffView");
        auto rows = [&] { return diffText(&w).split(QLatin1Char('\n')); };
        QTRY_VERIFY(rows().contains(QStringLiteral("~    m_total = 0;")));
        QCOMPARE(view->renames(), (QList<QPair<QString, int>>{{QStringLiteral("m_count → m_total"), 6}}));
        QCOMPARE(view->renameRows(), 6);
        const QStringList folded = {QStringLiteral("~    return m_total;"), QStringLiteral("~    m_total += n;"),
                                    QStringLiteral("~    m_total = 0;"), QStringLiteral("~    printf(\"%d\", m_total);"),
                                    QStringLiteral("~    return c.m_total;"), QStringLiteral("~    return c.m_total * 2;")};
        const QStringList changes = {QStringLiteral("-    log(\"add\");"), QStringLiteral("+    log(\"added\");"),
                                     QStringLiteral("-    oldName();"), QStringLiteral("+    newName();"),
                                     QStringLiteral("-    return c.m_count + 1;"), QStringLiteral("+    return c.m_total + 2;")};
        for (const QString &row : folded) QVERIFY2(rows().contains(row), qPrintable(row));
        for (const QString &row : changes) QVERIFY2(rows().contains(row), qPrintable(row));
        QVERIFY(rows().contains(QStringLiteral("-b m_count")) && rows().contains(QStringLiteral("+b m_total")));
        QVERIFY(!rows().contains(QStringLiteral("-    m_count = 0;")));
        QVERIFY(!rows().contains(QStringLiteral("+    m_total = 0;")));
        // In order: the folded line where its added line was, the changes after it.
        const int fold = int(rows().indexOf(QStringLiteral("~    m_total += n;")));
        QVERIFY(fold >= 0 && rows().indexOf(QStringLiteral("-    log(\"add\");")) == fold + 1);
        // The banner names the rename; a folded row has both lines' numbers.
        QVERIFY(diffText(&w).contains(QStringLiteral("m_count → m_total on 6 lines")));
        QVERIFY(!view->foldRenamesButton().isNull());
        QVERIFY(view->scrollToLine(QStringLiteral("a.cpp"), 30, true));
        const DiffLineInfo info = view->lineInfoAt(view->cursorRect().center());
        QCOMPARE(info.oldLine, 30);
        QCOMPARE(info.newLine, 30);
        shot(&w, QStringLiteral("fold-renames"));

        // The banner's button shows them as changes, and folds them again.
        view->scrollToTop();
        QTRY_VERIFY(!view->foldRenamesButton().isNull());
        QTest::mouseClick(view->viewport(), Qt::LeftButton, {}, view->foldRenamesButton().center().toPoint());
        QTRY_COMPARE(view->renameRows(), 0);
        QVERIFY(!Settings::instance().foldRenames);
        QVERIFY(rows().contains(QStringLiteral("-    m_count = 0;")) && rows().contains(QStringLiteral("+    m_total = 0;")));
        QVERIFY(!view->foldRenamesButton().isNull());   // the banner stays, to fold them again
        QCOMPARE(view->renames().size(), 1);
        // The ⋯ menu's item, synced with it.
        auto *item = w.findChild<QAction *>(QStringLiteral("foldRenames"));
        QVERIFY(item);
        emit child<QToolButton>(&w, "diffMore")->menu()->aboutToShow();
        QVERIFY(!item->isChecked());
        item->setChecked(true);
        QTRY_COMPARE(view->renameRows(), 6);

        // Side by side: the pairs keep their rows, tinted as renames; the old side is the old line.
        child<QToolButton>(&w, "viewSplit")->click();
        auto both = [&] {
            for (const QString &row : rows())
                if (row.contains(QStringLiteral("m_count = 0;")) && row.contains(QStringLiteral("m_total = 0;"))) return true;
            return false;
        };
        QTRY_VERIFY(view->sideBySide() && both());
        QCOMPARE(view->renameRows(), 6);
        shot(&w, QStringLiteral("fold-renames-split"));
        child<QToolButton>(&w, "viewUnified")->click();
        QTRY_VERIFY(!view->sideBySide());

        // Word diffs show the words anyway: no folding, no banner.
        view->setWordMode(DiffView::ColorWords);
        view->replaceDiff(DiffResult(view->result()));
        QCOMPARE(view->renames().size(), 0);
        QCOMPARE(view->renameRows(), 0);
        view->setWordMode(DiffView::LineDiff);
        view->replaceDiff(DiffResult(view->result()));
        QCOMPARE(view->renameRows(), 6);
        w.close();
    }

    void expandContextMarkdown() {
        // A Markdown file changed at lines 3 and 30 of 40: 20 unchanged lines between the hunks
        // (one with bold text), 7 after the last one.
        auto doc = [](const QByteArray &first, const QByteArray &second) {
            QByteArray t = "# Title\n\n" + first + "\n";
            for (int i = 4; i <= 40; ++i) {
                t += i == 16   ? QByteArray("Some **bold** words.")
                     : i == 30 ? second
                     : i == 38 ? QByteArray("Tail *end*.")
                               : "Filler " + QByteArray::number(i) + '.';
                t += '\n';
            }
            return t;
        };
        test::TestRepo r;
        r.commit("Base", {{"README.md", doc("Change me.", "Second change.")}});
        const QString id = r.commit("Edit", {{"README.md", doc("Changed.", "Second changed.")}});
        const QString md = QStringLiteral("README.md");
        Settings::instance().renderMarkdown = true;
        auto restore = qScopeGuard([] { Settings::instance().renderMarkdown = true; });
        MainWindow w(r.path(), {});
        w.resize(1200, 900);
        w.show();
        waitLoaded(&w);
        selectId(&w, id);
        auto *view = child<DiffView>(&w, "diffView");
        QTRY_VERIFY(view->isRendered(md));
        // 20 lines: one button for all of them; after the last hunk, its length not known yet.
        QTRY_VERIFY(!view->gapButton(md, 1, DiffView::ExpandAll).isNull());
        QVERIFY(view->gapButton(md, 1, DiffView::ExpandUp).isNull());
        QVERIFY(!view->gapButton(md, 2, DiffView::ExpandDown).isNull());
        QVERIFY(!diffText(&w).contains(QStringLiteral("Filler 16")));
        shot(&w, QStringLiteral("expand-context-markdown"));

        QTest::mouseClick(view->viewport(), Qt::LeftButton, {},
                          view->gapButton(md, 1, DiffView::ExpandAll).center().toPoint());
        // Rendered: no markup, one row per line, numbered and in no hunk.
        QTRY_VERIFY(diffText(&w).contains(QStringLiteral("\n  Some bold words.\n")));
        QVERIFY(view->isRendered(md));
        QVERIFY(diffText(&w).contains(QStringLiteral("\n  Filler 7.\n")));
        QVERIFY(diffText(&w).contains(QStringLiteral("\n  Filler 26.\n")));
        QVERIFY(!diffText(&w).contains(QStringLiteral("**")));
        QVERIFY(view->gapButton(md, 1, DiffView::ExpandAll).isNull());
        // The sticky header names the section the line under it is in.
        view->verticalScrollBar()->setValue(view->verticalScrollBar()->maximum());
        QCOMPARE(view->stickyFunction(), QStringLiteral("Title"));
        QVERIFY(view->scrollToLine(md, 16, true));
        const DiffLineInfo info = view->lineInfoAt(view->cursorRect().center());
        QCOMPARE(info.newLine, 16);
        QCOMPARE(info.hunk, -1);
        QCOMPARE(view->hunkCount(md), 2);
        QVERIFY(view->expandWholeFile(md));
        QTRY_VERIFY(diffText(&w).contains(QStringLiteral("\n  Tail end.\n")));
        QVERIFY(diffText(&w).contains(QStringLiteral("\n  Filler 40.")));
        QVERIFY(!view->canExpand(md));
        view->scrollToLine(md, 16, true);
        shot(&w, QStringLiteral("expand-context-markdown-shown"));

        // The source shows the same lines, and so does the rendering again.
        QTRY_VERIFY(!view->markdownModeButton(md, false).isNull());
        QTest::mouseClick(view->viewport(), Qt::LeftButton, {}, view->markdownModeButton(md, false).center().toPoint());
        QTRY_VERIFY(!view->isRendered(md));
        QVERIFY(diffText(&w).contains(QStringLiteral("\n Some **bold** words.\n")));
        QVERIFY(diffText(&w).contains(QStringLiteral("\n Tail *end*.\n")));
        view->setMarkdownRendered(true);
        QTRY_VERIFY(view->isRendered(md));
        QVERIFY(diffText(&w).contains(QStringLiteral("\n  Some bold words.\n")));
        w.close();
    }

    void imageDiff() {
        auto png = [](QSize size, QColor bg, QRect square, QColor fg) {
            QImage im(size, QImage::Format_ARGB32);
            im.fill(bg);
            QPainter p(&im);
            p.fillRect(square, fg);
            p.end();
            QByteArray out;
            QBuffer buf(&out);
            buf.open(QIODevice::WriteOnly);
            im.save(&buf, "PNG");
            return out;
        };
        auto svg = [](const char *fill) {
            return QByteArray("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"24\" height=\"24\">\n"
                              "<circle cx=\"12\" cy=\"12\" r=\"10\" fill=\"") + fill + "\"/>\n</svg>\n";
        };
        test::TestRepo r;
        r.commit("Base", {{"logo.png", png({48, 32}, Qt::white, {4, 4, 16, 16}, QColor(0x2a, 0x6f, 0xdb))},
                          {"z-gone.png", png({16, 16}, Qt::yellow, {4, 4, 8, 8}, Qt::red)},
                          {"z-icon.svg", svg("#2a6fdb")}});
        QFile::remove(r.path() + "/z-gone.png");
        const QString id = r.commit("New logo", {{"logo.png", png({64, 32}, Qt::transparent, {24, 8, 20, 20}, QColor(0xe0, 0x4a, 0x3a))},
                                                 {"z-icon.svg", svg("#e04a3a")}});
        Settings::instance().imageDiffMode = DiffView::ImageSideBySide;
        MainWindow w(r.path(), {});
        w.resize(1200, 900);
        w.show();
        waitLoaded(&w);
        selectId(&w, id);
        auto *view = child<DiffView>(&w, "diffView");
        QTRY_COMPARE(view->imagePaths(), (QStringList{"logo.png", "z-gone.png", "z-icon.svg"}));
        QVERIFY(diffText(&w).contains(QStringLiteral("+<circle")));   // an SVG's text changes show too
        QVERIFY(!diffText(&w).contains(QStringLiteral("Binary files")));
        QTRY_VERIFY(!view->imageModeButton(0, DiffView::ImageOnionSkin).isNull());
        QVERIFY(view->imageSlider(0).isNull());
        shot(&w, QStringLiteral("image-diff"));

        // Onion skin: the slider fades from the old version to the new one.
        QTest::mouseClick(view->viewport(), Qt::LeftButton, {}, view->imageModeButton(0, DiffView::ImageOnionSkin).center().toPoint());
        QCOMPARE(view->imageMode(), int(DiffView::ImageOnionSkin));
        QCOMPARE(Settings::instance().imageDiffMode, int(DiffView::ImageOnionSkin));
        const QRectF slider = view->imageSlider(0);
        QVERIFY(!slider.isNull());
        QTest::mousePress(view->viewport(), Qt::LeftButton, {}, QPoint(int(slider.left()), int(slider.center().y())));
        QCOMPARE(view->onionOpacity(), 0.0);
        QTest::mouseMove(view->viewport(), QPoint(int(slider.left() + slider.width() * 0.75), int(slider.center().y())));
        QVERIFY(qAbs(view->onionOpacity() - 0.75) < 0.02);
        QTest::mouseRelease(view->viewport(), Qt::LeftButton, {}, QPoint(int(slider.left() + slider.width() * 0.75), int(slider.center().y())));
        shot(&w, QStringLiteral("image-diff-onion"));

        // Swipe: dragging across the images moves the divider.
        QTest::mouseClick(view->viewport(), Qt::LeftButton, {}, view->imageModeButton(0, DiffView::ImageSwipe).center().toPoint());
        QCOMPARE(view->imageMode(), int(DiffView::ImageSwipe));
        QVERIFY(view->imageSlider(0).isNull());
        const QRectF area = view->imageArea(0);
        QVERIFY(!area.isNull());
        const QPoint mid = area.center().toPoint();
        QTest::mousePress(view->viewport(), Qt::LeftButton, {}, mid);
        QVERIFY(qAbs(view->swipePosition() - 0.5) < 0.05);
        QTest::mouseMove(view->viewport(), QPoint(int(area.left()) - 50, mid.y()));
        QCOMPARE(view->swipePosition(), 0.0);
        QTest::mouseMove(view->viewport(), mid + QPoint(20, 0));
        QVERIFY(view->swipePosition() > 0.5);
        QTest::mouseRelease(view->viewport(), Qt::LeftButton, {}, mid + QPoint(20, 0));
        shot(&w, QStringLiteral("image-diff-swipe"));

        // A deleted image has one version: no modes.
        QVERIFY(view->imageModeButton(1, DiffView::ImageSwipe).isNull());
        if (QImageReader::supportedImageFormats().contains("svg")) {
            view->scrollToFile(QStringLiteral("z-icon.svg"));
            QTRY_VERIFY(!view->imageModeButton(2, DiffView::ImageSwipe).isNull());
            shot(&w, QStringLiteral("image-diff-svg"));
            view->scrollToFile(QStringLiteral("logo.png"));
            QTRY_VERIFY(!view->imageModeButton(0, DiffView::ImageSideBySide).isNull());
        }
        QTest::mouseClick(view->viewport(), Qt::LeftButton, {}, view->imageModeButton(0, DiffView::ImageSideBySide).center().toPoint());
        QCOMPARE(Settings::instance().imageDiffMode, int(DiffView::ImageSideBySide));

        // Side by side text view: the comparison is there too.
        child<QToolButton>(&w, "viewSplit")->click();
        QTRY_VERIFY(!view->imageModeButton(0, DiffView::ImageSwipe).isNull());
        child<QToolButton>(&w, "viewUnified")->click();
        w.close();
    }

    void markdownDiff() {
        QImage logo(QSize(80, 40), QImage::Format_ARGB32);
        logo.fill(QColor(0x2a, 0x6f, 0xdb));
        QByteArray logoPng;
        {
            QBuffer buf(&logoPng);
            buf.open(QIODevice::WriteOnly);
            logo.save(&buf, "PNG");
        }
        const QByteArray base = "# Guide\n\nIntro with **bold** text.\n\n## Install\n\n- one\n- two\n\n```sh\nmake\n```\n\n"
                                "| a | b |\n|---|--:|\n| 1 | 2 |\n\n" + textLines("Filler", 12) +
                                "\n## Usage\n\nRun it.\nSee [the docs](docs/x.md).\n\n![logo](img/logo.png)\n";
        test::TestRepo r;
        r.commit("Base", {{"docs/README.md", base}, {"docs/img/logo.png", logoPng}});
        QByteArray edited = base;
        edited.replace("Intro with **bold** text.", "Intro with **strong** text.").replace("Run it.", "Run it twice.");
        const QString id = r.commit("Edit README", {{"docs/README.md", edited}});
        // Local changes: one in each section.
        QByteArray local = edited;
        local.replace("Intro with **strong** text.", "Intro, *emphasised*.").replace("Run it twice.", "Run it thrice.");
        r.write("docs/README.md", local);
        const QString md = QStringLiteral("docs/README.md");
        Settings::instance().renderMarkdown = true;
        auto restore = qScopeGuard([] { Settings::instance().renderMarkdown = true; });

        MainWindow w(r.path(), {});
        w.resize(1200, 900);
        w.show();
        waitLoaded(&w);
        selectId(&w, id);
        auto *view = child<DiffView>(&w, "diffView");
        QTRY_VERIFY(view->isRendered(md));
        QString text = diffText(&w);
        QVERIFY(!text.contains(QStringLiteral("**")));
        QVERIFY(!text.contains(QStringLiteral("## ")));
        QVERIFY(text.contains(QStringLiteral("- Intro with bold text.")));
        QVERIFY(text.contains(QStringLiteral("+ Intro with strong text.")));
        QVERIFY(text.contains(QStringLiteral("@@ Guide  ·  lines 1–6")));
        QVERIFY(text.contains(QStringLiteral("@@ Usage  ·  lines")));
        QVERIFY(text.contains(QStringLiteral("  See the docs.")));
        QCOMPARE(view->pictures(), QStringList{QStringLiteral("docs/img/logo.png")});
        shot(&w, QStringLiteral("markdown-diff"));
        // Tooltips: a link's target; a picture's alt text, source and size.
        auto tipAt = [&](const QString &row, int column, const QPoint &shift) {
            QTextBlock block;
            for (QTextBlock b = view->document()->begin(); b.isValid(); b = b.next())
                if (b.text() == row) block = b;
            if (!block.isValid()) return QStringLiteral("no row");
            QTextCursor c(block);
            c.setPosition(block.position() + column);
            const QPoint at = view->cursorRect(c).topLeft() + shift;
            QHelpEvent help(QEvent::ToolTip, at, view->viewport()->mapToGlobal(at));
            QApplication::sendEvent(view->viewport(), &help);
            return QToolTip::text();
        };
        view->scrollToLine(md, 34, true);
        QCOMPARE(tipAt(QStringLiteral("  See the docs."), 8, QPoint(2, 4)), QStringLiteral("docs/x.md"));
        QCOMPARE(tipAt(QStringLiteral("  ") + QChar(QChar::ObjectReplacementCharacter), 2, QPoint(20, 10)),
                 QStringLiteral("logo\nimg/logo.png\n80 × 40"));
        QToolTip::hideText();

        // The switch shows the source, and is remembered; then the rendering again.
        QTRY_VERIFY(!view->markdownModeButton(md, false).isNull());
        QTest::mouseClick(view->viewport(), Qt::LeftButton, {}, view->markdownModeButton(md, false).center().toPoint());
        QVERIFY(!Settings::instance().renderMarkdown);
        QVERIFY(!view->isRendered(md));
        QVERIFY(diffText(&w).contains(QStringLiteral("-Intro with **bold** text.")));
        QVERIFY(diffText(&w).contains(QStringLiteral("@@ -1,6 +1,6 @@")));
        QVERIFY(view->pictures().isEmpty());
        QTest::mouseClick(view->viewport(), Qt::LeftButton, {}, view->markdownModeButton(md, true).center().toPoint());
        QVERIFY(Settings::instance().renderMarkdown);
        QTRY_VERIFY(view->isRendered(md));
        // Rendered unified among side-by-side files.
        child<QToolButton>(&w, "viewSplit")->click();
        QTRY_VERIFY(view->isRendered(md) && view->sideBySide());
        QVERIFY(diffText(&w).contains(QStringLiteral("+ Intro with strong text.")));
        shot(&w, QStringLiteral("markdown-diff-split"));
        child<QToolButton>(&w, "viewUnified")->click();

        // Local changes: the rendered hunk bars stage, unstage and discard their hunks.
        auto *list = child<QTreeView>(&w, "commitList");
        list->setCurrentIndex(model(&w)->index(0, 0));
        QTRY_VERIFY(m_selectedIsWorkdir(&w) && view->isRendered(md) && view->hunkCount(md) == 2);
        QVERIFY(diffText(&w).contains(QStringLiteral("+ Intro, emphasised.")));
        QTRY_VERIFY(!view->hunkButton(md, 0, DiffView::StageAction).isNull());
        shot(&w, QStringLiteral("markdown-local"));
        QTest::mouseClick(view->viewport(), Qt::LeftButton, {}, view->hunkButton(md, 0, DiffView::StageAction).center().toPoint());
        QTRY_VERIFY(r.git({"show", ":docs/README.md"}).contains(QStringLiteral("Intro, *emphasised*.")));
        QVERIFY(r.git({"show", ":docs/README.md"}).contains(QStringLiteral("Run it twice.")));
        QTRY_VERIFY(!view->actionsBusy() && view->hunkCount(md) == 1);
        QVERIFY(diffText(&w).contains(QStringLiteral("+ Run it thrice.")));

        list->setCurrentIndex(model(&w)->index(model(&w)->rowOf(Oid::indexId()), 0));
        QTRY_COMPARE(view->actionSet(), DiffView::IndexActions);
        QTRY_VERIFY(view->isRendered(md) && !view->hunkButton(md, 0, DiffView::UnstageAction).isNull());
        QVERIFY(diffText(&w).contains(QStringLiteral("+ Intro, emphasised.")));
        QTest::mouseClick(view->viewport(), Qt::LeftButton, {}, view->hunkButton(md, 0, DiffView::UnstageAction).center().toPoint());
        QTRY_VERIFY(!r.git({"show", ":docs/README.md"}).contains(QStringLiteral("emphasised")));
        QTRY_VERIFY(!view->actionsBusy());

        list->setCurrentIndex(model(&w)->index(0, 0));
        QTRY_VERIFY(m_selectedIsWorkdir(&w) && view->isRendered(md) && view->hunkCount(md) == 2);
        QTRY_VERIFY(!view->hunkButton(md, 1, DiffView::DiscardAction).isNull());
        QTest::mouseClick(view->viewport(), Qt::LeftButton, {}, view->hunkButton(md, 1, DiffView::DiscardAction).center().toPoint());
        auto workTree = [&] {
            QFile f(QDir(r.path()).filePath(md));
            return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString();
        };
        QTRY_VERIFY(!workTree().contains(QStringLiteral("thrice")));
        QVERIFY(workTree().contains(QStringLiteral("Intro, *emphasised*.")));
        QTRY_VERIFY(!view->actionsBusy() && view->hunkCount(md) == 1);

        // Full tree: the file's contents, rendered, with its picture.
        selectId(&w, id);
        child<QToolButton>(&w, "fullTreeMode")->setChecked(true);
        auto *files = child<QTreeView>(&w, "fileList");
        auto *fm = files->model();
        QTRY_COMPARE(fm->index(0, 0).data(FileListModel::FolderPathRole).toString(), QStringLiteral("docs"));
        const QModelIndex docs = fm->index(0, 0);
        files->expand(docs);
        QModelIndex readme;
        for (int i = 0; i < fm->rowCount(docs); ++i)
            if (fm->index(i, 0, docs).data(FileListModel::PathRole).toString() == md) readme = fm->index(i, 0, docs);
        QVERIFY(readme.isValid());
        emit files->clicked(readme);
        QTRY_VERIFY(view->isRendered(md));
        QVERIFY(diffText(&w).contains(QStringLiteral("Intro with strong text.")));
        QCOMPARE(view->pictures(), QStringList{QStringLiteral("docs/img/logo.png")});
        shot(&w, QStringLiteral("markdown-tree"));
        QTest::mouseClick(view->viewport(), Qt::LeftButton, {}, view->markdownModeButton(md, false).center().toPoint());
        QTRY_VERIFY(diffText(&w).contains(QStringLiteral("Intro with **strong** text.")));
        QTest::mouseClick(view->viewport(), Qt::LeftButton, {}, view->markdownModeButton(md, true).center().toPoint());
        QTRY_VERIFY(view->isRendered(md));
        child<QToolButton>(&w, "fullTreeMode")->setChecked(false);

        // The review window renders Markdown too.
        r.git({"checkout", "-q", "-b", "topic"});
        r.commit("Notes", {{"docs/NOTES.md", "# Notes\n\n- *first* note\n"}});
        w.currentTab()->startLoad(true);
        QTRY_VERIFY(model(&w)->rowOf(Oid::fromHex(r.rev("HEAD"))) >= 0);
        w.currentTab()->reviewBranch();
        auto *win = w.currentTab()->reviewWindow();
        QVERIFY(win);
        QTRY_VERIFY(!win->isComputing() && win->files().contains(QStringLiteral("docs/NOTES.md")));
        auto *review = child<DiffView>(win, "reviewDiff");
        QTRY_VERIFY(review->isRendered(QStringLiteral("docs/NOTES.md")));
        QVERIFY(review->toPlainText().contains(QStringLiteral("+ •  first note")));
        win->close();
        w.close();
    }

    void reviewBranch() {
        // topic changes a.c and adds b.c; master moves on meanwhile (m.c), which the review leaves out.
        test::TestRepo r;
        r.commit("Base", {{"a.c", textLines("a", 30)}, {"m.c", "m\n"}});
        r.git({"checkout", "-q", "-b", "topic"});
        r.commit("Change a", {{"a.c", textLines("a", 30).replace("a 20\n", "a twenty\n")}});
        r.commit("Add b", {{"b.c", textLines("b", 5)}});
        r.git({"checkout", "-q", "master"});
        r.commit("Master moves on", {{"m.c", "m2\n"}});
        r.git({"checkout", "-q", "topic"});
        MainWindow w(r.path(), {});
        w.resize(1200, 900);
        w.show();
        waitLoaded(&w);

        // The branch label's menu starts the review.
        RefInfo topic;
        topic.kind = RefInfo::LocalBranch;
        topic.fullName = QStringLiteral("refs/heads/topic");
        topic.name = QStringLiteral("topic");
        topic.commit = Oid::fromHex(r.rev("topic"));
        QTimer::singleShot(100, this, [] {
            auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            if (!menu) return;
            for (QAction *a : menu->actions())
                if (a->text() == QStringLiteral("Review this branch")) menu->setActiveAction(a);
            QTest::keyClick(menu, Qt::Key_Return);
        });
        emit child<CommitListView>(&w, "commitList")->refContextMenu(0, topic, w.mapToGlobal(QPoint(200, 200)));
        auto *win = w.findChild<ReviewWindow *>(QStringLiteral("reviewWindow"));
        QVERIFY(win);
        QVERIFY(win->isVisible());
        QCOMPARE(win->topic(), QStringLiteral("refs/heads/topic"));
        QCOMPARE(win->base(), QStringLiteral("refs/heads/master"));   // picked: there is nothing else
        QTRY_VERIFY(!win->isComputing() && win->files() == QStringList({"a.c", "b.c"}));
        auto *view = child<DiffView>(win, "reviewDiff");
        auto *files = child<QTreeView>(win, "reviewFiles");
        auto *progress = child<QLabel>(win, "reviewProgress");
        QCOMPARE(view->files(), QStringList({"a.c", "b.c"}));
        QVERIFY(view->toPlainText().contains(QStringLiteral("2 commits")));
        QVERIFY(view->toPlainText().contains(QStringLiteral("Add b")));
        QCOMPARE(progress->text(), QStringLiteral("0 of 2 files viewed"));
        QCOMPARE(child<QComboBox>(win, "reviewBase")->currentText(), QStringLiteral("master"));

        // The checkbox in a.c's header bar marks it viewed.
        view->scrollToFile(QStringLiteral("a.c"));
        QTRY_VERIFY(!view->viewedButton(QStringLiteral("a.c")).isNull());
        QTest::mouseClick(view->viewport(), Qt::LeftButton, {}, view->viewedButton(QStringLiteral("a.c")).center().toPoint());
        QCOMPARE(win->viewState(QStringLiteral("a.c")), int(DiffView::Viewed));
        QCOMPARE(files->model()->index(0, 0).data(FileListModel::ViewedRole).toInt(), int(DiffView::Viewed));
        QCOMPARE(progress->text(), QStringLiteral("1 of 2 files viewed"));
        QVERIFY(QFile::exists(r.path() + "/.git/gitq/reviews.json"));
        shot(win, QStringLiteral("review"));

        // The one in the file list marks b.c.
        const QModelIndex bIdx = files->model()->index(1, 0);
        QStyleOptionViewItem opt;
        opt.rect = files->visualRect(bIdx);
        opt.font = files->font();
        const QRectF box = FileListDelegate::checkRect(opt, bIdx);
        QVERIFY(!box.isNull());
        QTest::mouseClick(files->viewport(), Qt::LeftButton, {}, box.center().toPoint());
        QCOMPARE(win->viewState(QStringLiteral("b.c")), int(DiffView::Viewed));
        QCOMPARE(progress->text(), QStringLiteral("All 2 files viewed"));
        QVERIFY(!child<QPushButton>(win, "reviewNext")->isEnabled());
        // Space in the list unmarks the current file.
        files->setFocus();
        files->setCurrentIndex(bIdx);
        QTest::keyClick(files, Qt::Key_Space);
        QCOMPARE(win->viewState(QStringLiteral("b.c")), int(DiffView::NotViewed));
        QVERIFY(child<QPushButton>(win, "reviewNext")->isEnabled());

        // Hiding the viewed files leaves a.c out of the diff.
        child<QCheckBox>(win, "reviewHideViewed")->setChecked(true);
        QCOMPARE(view->files(), QStringList({"b.c"}));
        // Choosing it in the list shows it anyway.
        files->setCurrentIndex(files->model()->index(0, 0));
        QCOMPARE(view->files(), QStringList({"a.c", "b.c"}));
        child<QCheckBox>(win, "reviewHideViewed")->setChecked(false);

        // Next unviewed: b.c.
        files->setCurrentIndex(files->model()->index(0, 0));
        QTest::mouseClick(child<QPushButton>(win, "reviewNext"), Qt::LeftButton);
        QCOMPARE(files->currentIndex().data(FileListModel::PathRole).toString(), QStringLiteral("b.c"));
        win->setViewed(QStringLiteral("b.c"), true);

        // The branch is rebased onto master: the changes are the same, the marks stay.
        r.m_tick++;
        r.git({"rebase", "-q", "master"});
        w.currentTab()->startLoad(true);
        QTRY_VERIFY(!win->isComputing() && win->viewedCount() == 2 && view->toPlainText().contains(r.rev("master").left(10)));
        QCOMPARE(win->files(), QStringList({"a.c", "b.c"}));

        // A new commit changes a.c: it is unchecked, marked changed since it was viewed.
        r.commit("Change a again", {{"a.c", textLines("a", 30).replace("a 20\n", "a twenty\n").replace("a 3\n", "a three\n")}});
        w.currentTab()->startLoad(true);
        QTRY_COMPARE(win->viewState(QStringLiteral("a.c")), int(DiffView::ChangedSinceViewed));
        QCOMPARE(win->viewState(QStringLiteral("b.c")), int(DiffView::Viewed));
        QCOMPARE(progress->text(), QStringLiteral("1 of 2 files viewed, 1 changed since viewed"));
        view->scrollToFile(QStringLiteral("a.c"));
        shot(win, QStringLiteral("review-changed"));

        // Closed and opened again (as a new window): the marks were kept.
        win->close();
        QTRY_VERIFY(!w.currentTab()->reviewWindow());
        w.currentTab()->reviewBranch();   // the branch checked out
        win = w.currentTab()->reviewWindow();
        QVERIFY(win);
        QCOMPARE(win->topic(), QStringLiteral("refs/heads/topic"));
        QTRY_VERIFY(!win->isComputing() && win->files().size() == 2);
        QCOMPARE(win->viewState(QStringLiteral("b.c")), int(DiffView::Viewed));
        QCOMPARE(win->viewState(QStringLiteral("a.c")), int(DiffView::ChangedSinceViewed));

        // Another base: compared with what master was at first, master's own change shows too.
        r.git({"branch", "old-master", "master~1"});
        w.currentTab()->startLoad(true);
        auto *base = child<QComboBox>(win, "reviewBase");
        QTRY_VERIFY(base->findText(QStringLiteral("old-master")) >= 0);
        base->setCurrentIndex(base->findText(QStringLiteral("old-master")));
        QTRY_VERIFY(!win->isComputing() && win->files() == QStringList({"a.c", "b.c", "m.c"}));
        QCOMPARE(win->base(), QStringLiteral("refs/heads/old-master"));
        win->close();
        w.close();
    }

    void compareVersions() {
        // topic (A, B, C) rebased onto master, B changed on the way and C dropped.
        test::TestRepo r;
        r.commit("Base", {{"f", "1\n"}, {"README", "readme\n"}});
        r.git({"checkout", "-q", "-b", "topic"});
        r.commit("A: add a", {{"a", "a\n"}});
        r.commit("B: add b", {{"b", textLines("line", 20)}});
        r.commit("C: debug", {{"debug", "debug\n"}});
        r.git({"checkout", "-q", "master"});
        r.commit("Master moves on", {{"README", "readme 2\n"}});
        r.git({"checkout", "-q", "topic"});
        r.m_tick++;
        r.git({"rebase", "-q", "master"});
        r.m_tick++;
        r.git({"reset", "-q", "--hard", "HEAD~1"});
        r.write("b", textLines("line", 20).replace("line 3\n", "LINE 3\n"));
        r.m_tick++;
        r.git({"commit", "-q", "-a", "--amend", "--no-edit"});
        const QString oldTip = r.rev("topic@{3}");   // before the rebase
        MainWindow w(r.path(), {});
        w.resize(1200, 900);
        w.show();
        waitLoaded(&w);

        // The branch label's menu compares with the previous version.
        RefInfo topic;
        topic.kind = RefInfo::LocalBranch;
        topic.fullName = QStringLiteral("refs/heads/topic");
        topic.name = QStringLiteral("topic");
        topic.commit = Oid::fromHex(r.rev("topic"));
        auto pick = [this](const QString &text) {
            QTimer::singleShot(100, this, [text] {
                auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
                if (!menu) return;
                for (QAction *a : menu->actions())
                    if (a->text() == text) menu->setActiveAction(a);
                QTest::keyClick(menu, Qt::Key_Return);
            });
        };
        pick(QStringLiteral("Compare with previous version"));
        emit child<CommitListView>(&w, "commitList")->refContextMenu(0, topic, w.mapToGlobal(QPoint(200, 200)));
        auto *win = w.findChild<RangeDiffWindow *>(QStringLiteral("rangeDiffWindow"));
        QVERIFY(win);
        QVERIFY(win->isVisible());
        QCOMPARE(win->ref(), QStringLiteral("refs/heads/topic"));
        auto *pairs = child<QTreeWidget>(win, "rangeDiffPairs");
        // The previous position is the rebase's last step, which has B as it was: B is the change.
        QTRY_VERIFY(!win->isComputing() && pairs->topLevelItemCount() > 0);
        auto *old = child<QComboBox>(win, "rangeDiffOld");
        QVERIFY2(old->currentText().startsWith(QStringLiteral("topic@{1}  ")), qPrintable(old->currentText()));
        QCOMPARE(pairs->topLevelItemCount(), 2);
        QCOMPARE(pairs->topLevelItem(0)->text(1), QStringLiteral("="));
        QCOMPARE(pairs->topLevelItem(1)->text(1), QStringLiteral("!"));
        QCOMPARE(pairs->topLevelItem(1)->text(3), QStringLiteral("B: add b"));

        // The version before the rebase: C was dropped, master's commit is the base.
        int before = -1;
        for (int i = 0; i < old->count(); ++i)
            if (old->itemText(i).contains(oldTip.left(10))) before = i;
        QVERIFY(before >= 0);
        old->setCurrentIndex(before);
        QTRY_VERIFY(!win->isComputing() && pairs->topLevelItemCount() == 3);
        QCOMPARE(pairs->topLevelItem(0)->text(1), QStringLiteral("="));
        QCOMPARE(pairs->topLevelItem(0)->text(3), QStringLiteral("A: add a"));
        QCOMPARE(pairs->topLevelItem(1)->text(1), QStringLiteral("!"));
        QCOMPARE(pairs->topLevelItem(2)->text(1), QStringLiteral("<"));
        QCOMPARE(pairs->topLevelItem(2)->text(2), QStringLiteral("-"));
        QCOMPARE(pairs->topLevelItem(2)->text(3), QStringLiteral("C: debug"));
        auto *view = child<DiffView>(win, "rangeDiffView");
        QCOMPARE(view->files(), QStringList({"range-diff/2", "range-diff/3"}));
        const QString text = view->toPlainText();
        QVERIFY2(text.contains(QStringLiteral("Leaving out what master contains.")), qPrintable(text));
        QVERIFY(text.contains(QStringLiteral("3 commits → 2 commits: 1 unchanged, 1 changed, 1 removed")));
        QVERIFY(text.contains(QStringLiteral("2: ")) && text.contains(QStringLiteral(" ! 2: ")));
        QVERIFY(text.contains(QStringLiteral("-+line 3")));
        QVERIFY(text.contains(QStringLiteral("++LINE 3")));
        QVERIFY(text.contains(QStringLiteral("-+debug")));
        shot(win, QStringLiteral("range-diff"));

        // Side by side: the old patch on the left.
        child<QCheckBox>(win, "rangeDiffSideBySide")->setChecked(true);
        QVERIFY(view->sideBySide());
        QCOMPARE(view->files(), QStringList({"range-diff/2", "range-diff/3"}));
        shot(win, QStringLiteral("range-diff-split"));
        child<QCheckBox>(win, "rangeDiffSideBySide")->setChecked(false);

        // What is left out can be chosen.
        auto *base = child<QComboBox>(win, "rangeDiffBase");
        QCOMPARE(base->currentText(), QStringLiteral("Automatic"));
        QVERIFY(base->findText(QStringLiteral("master")) > 0);

        // The dropped commit goes to the commit list, labelled.
        pairs->setCurrentItem(pairs->topLevelItem(2));
        const QString cId = r.rev(oldTip);
        emit pairs->itemActivated(pairs->topLevelItem(2), 0);
        QTRY_COMPARE(selectedId(&w), cId);
        const QList<RefInfo> labels = model(&w)->refsFor(Oid::fromHex(cId));
        QCOMPARE(labels.size(), 1);
        QCOMPARE(labels[0].name, QStringLiteral("topic@{3}"));

        // The reflog window compares the entry chosen.
        w.currentTab()->showReflog(QStringLiteral("refs/heads/topic"));
        auto *rw = w.findChild<ReflogWindow *>(QStringLiteral("reflogWindow"));
        auto *table = child<QTreeWidget>(rw, "reflogTable");
        QTRY_VERIFY(table->topLevelItemCount() >= 4);
        QVERIFY(!child<QPushButton>(rw, "reflogCompare")->isEnabled());   // topic@{0} is the version now
        table->setCurrentItem(table->topLevelItem(1));
        QCOMPARE(table->currentItem()->text(0), QStringLiteral("topic@{1}"));
        QVERIFY(child<QPushButton>(rw, "reflogCompare")->isEnabled());
        QTest::mouseClick(child<QPushButton>(rw, "reflogCompare"), Qt::LeftButton);
        QTRY_VERIFY(!win->isComputing() && pairs->topLevelItemCount() == 2);
        QVERIFY(old->currentText().startsWith(QStringLiteral("topic@{1}  ")));

        // The branch moves: the window compares again, the old version now one more entry back.
        r.m_tick++;
        r.git({"reset", "-q", "--hard", "HEAD~1"});
        w.currentTab()->rereadRefs();
        QTRY_VERIFY(!win->isComputing() && pairs->topLevelItemCount() == 2 &&
                    pairs->topLevelItem(1)->text(1) == QStringLiteral("<"));
        QVERIFY2(old->currentText().startsWith(QStringLiteral("topic@{2}  ")), qPrintable(old->currentText()));
        w.close();
    }

    void onlySelectedFilesHidesMessage() {
        test::TestRepo r;
        r.commit("Base", {{"a.txt", "a\n"}});
        r.commit("Change\n\nThe body of the message.", {{"a.txt", "a2\n"}, {"b.txt", "b\n"}});
        MainWindow w(r.path(), {});
        w.resize(1200, 900);
        w.show();
        waitLoaded(&w);
        child<QTreeView>(&w, "commitList")->setCurrentIndex(model(&w)->index(0, 0));
        const QString body = QStringLiteral("The body of the message.");
        QTRY_VERIFY(diffText(&w).contains(body));
        QTRY_COMPARE(diffFiles(&w).size(), 2);

        auto *only = child<QCheckBox>(&w, "onlySelectedFiles");
        only->setChecked(true);
        QVERIFY(!diffText(&w).contains(body));
        QVERIFY(diffText(&w).contains(QStringLiteral("Change")));   // the card stays
        QCOMPARE(diffFiles(&w).size(), 2);

        // Another commit while on: no message either.
        child<QTreeView>(&w, "commitList")->setCurrentIndex(model(&w)->index(1, 0));
        QTRY_COMPARE(diffFiles(&w), QStringList({QStringLiteral("a.txt")}));
        child<QTreeView>(&w, "commitList")->setCurrentIndex(model(&w)->index(0, 0));
        QTRY_COMPARE(diffFiles(&w).size(), 2);
        QVERIFY(!diffText(&w).contains(body));

        only->setChecked(false);
        QVERIFY(diffText(&w).contains(body));
        QCOMPARE(diffFiles(&w).size(), 2);
        Settings::instance().onlySelectedFiles = false;
    }

    void commitPaneDocked() {
        MainWindow w(repo->path(), {});
        w.resize(1200, 900);
        w.show();
        waitLoaded(&w);
        auto *commitPane = child<ads::CDockWidget>(&w, "commitPane");
        QVERIFY(commitPane->dockAreaWidget() != child<ads::CDockWidget>(&w, "diffPane")->dockAreaWidget());
        QVERIFY(commitPane->dockAreaWidget() != child<ads::CDockWidget>(&w, "filesPane")->dockAreaWidget());
        QVERIFY(child<QPlainTextEdit>(&w, "commitMessage")->isVisible());
        QVERIFY(child<QLabel>(&w, "commitBranch")->text().contains(QStringLiteral("master")));
    }

    void multilineCommitList() {
        MainWindow w(repo->path(), {});
        w.resize(1200, 900);
        w.show();
        waitLoaded(&w);
        auto *list = child<QTreeView>(&w, "commitList");
        QAction *toggle = nullptr;
        for (QAction *a : w.findChildren<QAction *>())
            if (a->text() == QStringLiteral("&Multi-line commit list")) toggle = a;
        QVERIFY(toggle);
        QVERIFY(!toggle->isChecked());
        const int singleHeight = list->sizeHintForRow(0);
        QVERIFY(list->header()->isVisible());
        shot(&w, QStringLiteral("05-table-list"));

        toggle->trigger();
        QVERIFY(Settings::instance().commitListMultiline);
        QVERIFY(list->sizeHintForRow(0) > singleHeight * 2 - 1);
        QVERIFY(list->header()->isSectionHidden(CommitModel::AuthorColumn));
        QVERIFY(list->header()->isSectionHidden(CommitModel::DateColumn));
        QVERIFY(!list->header()->isVisible());
        QCOMPARE(list->visualRect(model(&w)->index(1, 0)).top(), list->sizeHintForRow(0));
        shot(&w, QStringLiteral("06-multiline-list"));
        w.resize(480, 900);   // commit ids get shortened
        QTest::qWait(100);
        shot(&w, QStringLiteral("06b-multiline-narrow"));
        w.resize(1200, 900);

        toggle->trigger();
        QVERIFY(!Settings::instance().commitListMultiline);
        QCOMPARE(list->sizeHintForRow(0), singleHeight);
        QVERIFY(!list->header()->isSectionHidden(CommitModel::AuthorColumn));
        QVERIFY(!list->header()->isSectionHidden(CommitModel::DateColumn));
        QVERIFY(list->header()->isVisible());
        QVERIFY(list->header()->sectionSize(CommitModel::AuthorColumn) > 0);
    }

    void fileHeaders() {
        test::TestRepo r;
        QByteArray big;
        for (int i = 0; i < 200; ++i) big += "line " + QByteArray::number(i) + "\n";
        r.commit("Two files", {{"a/long.txt", big}, {"b.txt", "b\n"}});
        MainWindow w(r.path(), {});
        w.resize(1200, 900);
        w.show();
        waitLoaded(&w);
        auto *diff = child<DiffView>(&w, "diffView");
        QTRY_COMPARE(diffFiles(&w), (QStringList{"a/long.txt", "b.txt"}));
        // The scroll bar marks the added lines (most of this diff) in green.
        const QImage marks = diff->verticalScrollBar()->grab().toImage();
        const QColor mid = marks.pixelColor(marks.width() / 2, marks.height() / 2);
        QVERIFY2(mid.green() > mid.red() + 40, qPrintable(mid.name()));
        const QColor bar = Settings::instance().fileSepBgColor;
        auto topPixel = [&] { return diff->viewport()->grab().toImage().pixelColor(diff->viewport()->width() / 2, 2); };
        QVERIFY(topPixel() != bar);   // the header card is at the top
        // Scrolled into the middle of the first file, its header stays at the top.
        QVERIFY(diff->scrollToLine("a/long.txt", 100, true));
        QTRY_COMPARE(diff->fileAtTop(), QStringLiteral("a/long.txt"));
        QCOMPARE(topPixel(), bar);
        shot(&w, QStringLiteral("10-sticky-header"));
        // A click on it goes back to the top of the file.
        QTest::mouseClick(diff->viewport(), Qt::LeftButton, {}, QPoint(diff->viewport()->width() / 2, 4));
        QTRY_VERIFY(diff->verticalScrollBar()->value() < 20);
    }

    void sideBySide() {
        MainWindow w(repo->path(), {});
        w.resize(1200, 900);
        w.show();
        waitLoaded(&w);
        selectId(&w, fixId);
        auto *diff = child<DiffView>(&w, "diffView");
        child<QToolButton>(&w, "viewSplit")->click();
        QVERIFY(Settings::instance().sideBySide);
        // The old and new versions of the changed line share a row.
        auto row = [&] {
            for (const QString &l : diffText(&w).split(QLatin1Char('\n')))
                if (l.contains(QStringLiteral("int x = 1;")) && l.contains(QStringLiteral("int x = 3;"))) return l;
            return QString();
        };
        QTRY_VERIFY(!row().isEmpty());
        QTest::qWait(300);   // a re-layout for the final width, if any
        QCOMPARE(diff->horizontalScrollBar()->maximum(), 0);
        QVERIFY(row().indexOf(QStringLiteral("int x = 3;")) > row().indexOf(QStringLiteral("int x = 1;")));
        // Each side's line: right-clicking the left half gives the old line, the right half the new one.
        const QTextBlock block = diff->document()->find(QStringLiteral("int x = 1;")).block();
        const QRect r = diff->cursorRect(QTextCursor(block));
        const DiffLineInfo left = diff->lineInfoAt(QPoint(r.left() + 20, r.center().y()));
        QCOMPARE(left.kind, QLatin1Char('-'));
        QCOMPARE(left.oldLine, 2);
        const DiffLineInfo right = diff->lineInfoAt(QPoint(diff->viewport()->width() - 20, r.center().y()));
        QCOMPARE(right.kind, QLatin1Char('+'));
        QCOMPARE(right.newLine, 2);
        shot(&w, QStringLiteral("11-side-by-side"));
        // Narrower: the rows are laid out again for the new width.
        w.resize(900, 900);
        QTRY_COMPARE(diff->horizontalScrollBar()->maximum(), 0);
        child<QToolButton>(&w, "viewUnified")->click();
        QTRY_VERIFY(diffText(&w).contains(QStringLiteral("+int x = 3;")));
        QVERIFY(!Settings::instance().sideBySide);
    }

    // The font settings can carry another DPI than the screen the diff is on (seen with fractional
    // display scaling): side by side, the new side's text still starts right after its numbers.
    void sideBySideFontDpi() {
        Settings &st = Settings::instance();
        const QFont textFont = st.textFont, uiFont = st.uiFont;
        auto restore = qScopeGuard([&] {
            st.textFont = textFont;
            st.uiFont = uiFont;
            st.sideBySide = false;
        });
        QImage dpi120(1, 1, QImage::Format_RGB32);
        dpi120.setDotsPerMeterX(qRound(120 / 0.0254));
        dpi120.setDotsPerMeterY(qRound(120 / 0.0254));
        st.textFont = QFont(textFont, &dpi120);
        st.uiFont = QFont(uiFont, &dpi120);

        MainWindow w(repo->path(), {});
        w.resize(1200, 900);
        w.show();
        waitLoaded(&w);
        selectId(&w, fixId);
        auto *diff = child<DiffView>(&w, "diffView");
        QVERIFY(QFontMetricsF(st.textFont).horizontalAdvance(QLatin1Char(' ')) !=
                QFontMetricsF(st.textFont, diff->viewport()).horizontalAdvance(QLatin1Char(' ')));
        child<QToolButton>(&w, "viewSplit")->click();
        // Empty if the row of "int x = 3;" lines up, else what is wrong.
        auto misaligned = [&]() -> QString {
            const QTextBlock block = diff->document()->find(QStringLiteral("int x = 3;")).block();
            if (!block.isValid() || !block.text().contains(QStringLiteral("int x = 1;")))
                return QStringLiteral("no row");
            QTextCursor c(block);
            c.setPosition(block.position() + int(block.text().indexOf(QStringLiteral("int x = 3;"))));
            const QRect r = diff->cursorRect(c);
            const int x = r.left(), y = r.top() + 1;
            if (diff->lineInfoAt(QPoint(x + 2, r.center().y())).kind != QLatin1Char('+'))
                return QStringLiteral("text at %1 is not the new side").arg(x);
            const double cw = QFontMetricsF(diff->font()).horizontalAdvance(QLatin1Char(' '));
            const QImage img = diff->viewport()->grab().toImage();
            const double dpr = img.devicePixelRatio();
            auto at = [&](double px) { return QColor(img.pixel(int(px * dpr), int(y * dpr))); };
            // Just left of the text: the new side; a character further left: the numbers' strip.
            if (at(x - 2) != QColor(st.diffNewBg.rgb()))
                return QStringLiteral("left of the text (%1) is %2").arg(x).arg(at(x - 2).name());
            if (at(x - cw - 2) != QColor(Settings::mix(st.diffNewBg, st.diffNewColor, 0.22).rgb()))
                return QStringLiteral("a character left of the text (%1) is %2").arg(x).arg(at(x - cw - 2).name());
            if (diff->horizontalScrollBar()->maximum() != 0) return QStringLiteral("scrolls sideways");
            return {};
        };
        QTRY_COMPARE(misaligned(), QString());
        shot(&w, QStringLiteral("11-side-by-side-dpi"));
        // Zoomed out (Ctrl+wheel): laid out again for the smaller text.
        const int width = diff->document()->find(QStringLiteral("int x = 3;")).block().text().size();
        diff->zoomOut(2);
        QTRY_VERIFY(diff->document()->find(QStringLiteral("int x = 3;")).block().text().size() > width);
        QTRY_COMPARE(misaligned(), QString());
        child<QToolButton>(&w, "viewUnified")->click();
        QTRY_VERIFY(diffText(&w).contains(QStringLiteral("+int x = 3;")));
    }

    void changedWords() {
        QList<DiffView::WordRange> o, n;
        const double sim = DiffView::changedWords("int x = 1;", "int x = 23;", 1, &o, &n);
        QVERIFY(sim > 0.5);
        QCOMPARE(o.size(), 1);
        QCOMPARE(n.size(), 1);
        QCOMPARE(o[0].start, 9);   // after the mark and "int x = "
        QCOMPARE(o[0].len, 1);
        QCOMPARE(n[0].len, 2);
        QVERIFY(DiffView::changedWords("import os", "def greet(name):", 1, &o, &n) < 0.4);
    }

    void hoverRow() {
        MainWindow w(repo->path(), {});
        w.resize(1200, 900);
        w.show();
        QVERIFY(QTest::qWaitForWindowActive(&w));
        waitLoaded(&w);
        auto *list = child<CommitListView>(&w, "commitList");
        QCOMPARE(list->hoverRow(), -1);
        const QRect r = list->visualRect(model(&w)->index(2, 0));
        QTest::mouseMove(list->viewport(), r.center());
        QTRY_COMPARE(list->hoverRow(), 2);
        QEvent leave(QEvent::Leave);
        QApplication::sendEvent(list, &leave);
        QCOMPARE(list->hoverRow(), -1);
    }

    void viewDialogRoundTrip() {
        ViewDef v;
        v.name = QStringLiteral("My view");
        v.remember = true;
        v.args = QStringList{"--all", "--author=bob", "--since=2 weeks ago", "--max-count=50", "--first-parent",
                             "--topo-order", "master", "^v1", "--", "src", "doc"};
        ViewDialog dlg(v, false);
        dlg.show();
        shot(&dlg, QStringLiteral("06-viewdialog"));
        ViewDef out = dlg.view();
        QCOMPARE(out.name, v.name);
        QVERIFY(out.remember);
        QCOMPARE(QSet<QString>(out.args.cbegin(), out.args.cend()), QSet<QString>(v.args.cbegin(), v.args.cend()));
        QCOMPARE(out.args.mid(out.args.indexOf("--")), (QStringList{"--", "src", "doc"}));
        PrefsDialog prefs;
        prefs.show();
        shot(&prefs, QStringLiteral("07-prefs"));
    }

    void pathLimitedView() {
        QString old = QDir::currentPath();
        QDir::setCurrent(repo->path());
        MainWindow w(repo->path(), {QStringLiteral("--"), QStringLiteral("README")});
        QDir::setCurrent(old);
        w.resize(1200, 900);
        w.show();
        QTRY_VERIFY_WITH_TIMEOUT(model(&w)->rowCount() > 0, 10000);
        QTest::qWait(200);
        QCOMPARE(model(&w)->rowCount(), 2);
    }

    void branchPicker() {
        QSettings().remove(QStringLiteral("session"));
        test::TestRepo r;
        r.commit("Initial commit", {{"README", "hello\n"}});
        r.git({"tag", "v0.1"});
        r.git({"checkout", "-q", "-b", "feature"});
        r.commit("Add feature", {{"feature.c", "feature\n"}});
        r.git({"checkout", "-q", "master"});
        r.commit("Fix main", {{"README", "hello world\n"}});
        r.git({"update-ref", "refs/remotes/origin/main", r.rev("feature")});
        r.write("README", "edited\n");   // a local changes row, while HEAD is in the view

        auto *w = new MainWindow(r.path(), {});
        auto closeWindow = qScopeGuard([&] { delete w; });
        w->resize(1200, 900);
        w->show();
        waitLoaded(w);
        QCOMPARE(model(w)->rowCount(), 3);
        auto *picker = child<BranchPicker>(w, "branchPicker");
        auto *list = child<QListWidget>(w, "branchList");
        auto *filter = child<QLineEdit>(w, "branchFilter");
        QCOMPARE(picker->text(), QStringLiteral("master"));
        // The chip sits at the left of the find bar.
        QVERIFY(picker->mapTo(w, QPoint()).x() < child<QLineEdit>(w, "findEdit")->mapTo(w, QPoint()).x());
        auto shown = [&] {
            QStringList out;
            for (int i = 0; i < list->count(); ++i)
                if (!list->isRowHidden(i)) out << list->item(i)->text();
            return out;
        };
        auto open = [&] {
            QTest::mouseClick(picker, Qt::LeftButton);
            QTRY_VERIFY(picker->isPopupVisible());
        };

        // Fixed choices, then local branches, remote branches and tags; the current choice highlighted.
        open();
        QCOMPARE(shown(), (QStringList{"Current branch (master)", "All branches", "All refs", "Local branches", "feature",
                                       "master", "Remote branches", "origin/main", "Tags", "v0.1"}));
        QCOMPARE(list->currentItem()->text(), QStringLiteral("Current branch (master)"));
        shot(child<QFrame>(w, "branchPopup"), QStringLiteral("23-branch-picker"));

        // Typing filters, Return takes the first match.
        QTest::keyClicks(filter, QStringLiteral("FEAT"));
        QCOMPARE(shown(), (QStringList{"Local branches", "feature"}));
        QTest::keyClick(filter, Qt::Key_Return);
        QVERIFY(!picker->isPopupVisible());
        QCOMPARE(w->currentTab()->branch(), QStringLiteral("refs/heads/feature"));
        QCOMPARE(picker->text(), QStringLiteral("feature"));
        QTRY_COMPARE(selectedId(w), r.rev("feature"));   // the branch's tip
        QCOMPARE(model(w)->rowCount(), 2);                // no local changes row: HEAD isn't shown
        QCOMPARE(model(w)->commitAt(0)->subject, QStringLiteral("Add feature"));

        // A tag.
        open();
        QCOMPARE(filter->text(), QString());   // a fresh filter each time
        QCOMPARE(list->currentItem()->text(), QStringLiteral("feature"));
        QTest::keyClicks(filter, QStringLiteral("v0"));
        QCOMPARE(shown(), (QStringList{"Tags", "v0.1"}));
        QTest::keyClick(filter, Qt::Key_Enter);
        QTRY_COMPARE(selectedId(w), r.rev("v0.1"));
        QCOMPARE(model(w)->rowCount(), 1);
        QCOMPARE(picker->text(), QStringLiteral("v0.1"));

        // Up and Down skip the group headings; Escape closes without a change.
        open();
        QCOMPARE(list->currentItem()->text(), QStringLiteral("v0.1"));
        QTest::keyClick(filter, Qt::Key_Up);
        QCOMPARE(list->currentItem()->text(), QStringLiteral("origin/main"));
        QTest::keyClick(filter, Qt::Key_Up);
        QCOMPARE(list->currentItem()->text(), QStringLiteral("master"));
        QTest::keyClick(filter, Qt::Key_Down);
        QCOMPARE(list->currentItem()->text(), QStringLiteral("origin/main"));
        QTest::keyClick(filter, Qt::Key_Escape);
        QVERIFY(!picker->isPopupVisible());
        QCOMPARE(w->currentTab()->branch(), QStringLiteral("refs/tags/v0.1"));

        // A click on an entry: all branches (master among them, so the local changes row is back).
        open();
        QListWidgetItem *all = list->findItems(QStringLiteral("All branches"), Qt::MatchExactly).value(0);
        QVERIFY(all);
        QTest::mouseClick(list->viewport(), Qt::LeftButton, {}, list->visualItemRect(all).center());
        QVERIFY(!picker->isPopupVisible());
        QTRY_COMPARE(model(w)->rowCount(), 4);
        QCOMPARE(picker->text(), QStringLiteral("All branches"));

        // A ref label's menu shows that branch.
        RefInfo feature;
        feature.kind = RefInfo::LocalBranch;
        feature.fullName = QStringLiteral("refs/heads/feature");
        feature.name = QStringLiteral("feature");
        QTimer::singleShot(100, this, [] {
            auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            if (!menu) return;
            for (QAction *a : menu->actions())
                if (a->text() == QStringLiteral("Show this branch's commits")) menu->setActiveAction(a);
            QTest::keyClick(menu, Qt::Key_Return);
        });
        emit child<CommitListView>(w, "commitList")->refContextMenu(0, feature, w->mapToGlobal(QPoint(200, 200)));
        QCOMPARE(w->currentTab()->branch(), QStringLiteral("refs/heads/feature"));
        QTRY_COMPARE(selectedId(w), r.rev("feature"));
        QCOMPARE(model(w)->rowCount(), 2);

        // The choice is part of the session.
        w->close();
        delete w;
        w = new MainWindow;
        w->restoreSession();
        w->resize(1200, 900);
        w->show();
        QCOMPARE(w->tabCount(), 1);
        QCOMPARE(w->currentTab()->branch(), QStringLiteral("refs/heads/feature"));
        waitLoaded(w);
        QCOMPARE(model(w)->rowCount(), 2);
        QCOMPARE(child<BranchPicker>(w, "branchPicker")->text(), QStringLiteral("feature"));

        // The branch shown is removed: the list goes back to the view's commits.
        r.git({"branch", "-q", "-D", "feature"});
        w->currentTab()->startLoad(true);
        QCOMPARE(w->currentTab()->branch(), QString());
        QVERIFY(w->statusBar()->currentMessage().contains(QStringLiteral("feature no longer exists")));
        QTRY_COMPARE(model(w)->rowCount(), 3);
        QCOMPARE(child<BranchPicker>(w, "branchPicker")->text(), QStringLiteral("master"));
        w->close();
        delete w;
        w = nullptr;

        // With revisions of the view's own, they are the first choice; "Current branch" is HEAD.
        w = new MainWindow(r.path(), {QStringLiteral("--all")});
        w->resize(1200, 900);
        w->show();
        waitLoaded(w);
        picker = child<BranchPicker>(w, "branchPicker");
        list = child<QListWidget>(w, "branchList");
        filter = child<QLineEdit>(w, "branchFilter");
        QCOMPARE(picker->text(), QStringLiteral("--all"));
        QCOMPARE(model(w)->rowCount(), 4);   // origin/main keeps "Add feature"
        open();
        QCOMPARE(list->item(0)->text(), QStringLiteral("The view's revisions: --all"));
        QCOMPARE(list->currentItem(), list->item(0));
        QTest::keyClicks(filter, QStringLiteral("current"));
        QTest::keyClick(filter, Qt::Key_Return);
        QCOMPARE(w->currentTab()->branch(), QStringLiteral("HEAD"));
        QTRY_COMPARE(model(w)->rowCount(), 3);
        QSettings().remove(QStringLiteral("session"));
    }

    // The local changes rows go with the branch checked out: not with another branch or a tag
    // chosen in the branch picker, even one with HEAD among its commits.
    void branchPickerLocalChanges() {
        QSettings().remove(QStringLiteral("session"));
        test::TestRepo r;
        r.commit("Initial commit", {{"README", "hello\n"}});
        r.git({"tag", "v1"});
        r.git({"branch", "other"});
        r.git({"checkout", "-q", "-b", "topic"});
        r.commit("Add topic", {{"topic.c", "topic\n"}});   // HEAD (master) is among topic's commits
        r.git({"checkout", "-q", "master"});
        r.write("README", "edited\n");

        MainWindow w(r.path(), {});
        w.resize(1200, 900);
        w.show();
        waitLoaded(&w);
        QCOMPARE(model(&w)->rowCount(), 2);
        QVERIFY(model(&w)->commitAt(0)->id.isWorkdir());
        RepoTab *tab = w.currentTab();
        // Chooses `spec`; the list shows `commits` commits, with the local changes row if `local`.
        auto choose = [&](const QString &spec, const QString &tip, int commits, bool local) {
            tab->setBranch(spec);
            QTRY_COMPARE(selectedId(&w), tip);   // the local changes rows come first, if any
            QTRY_COMPARE(model(&w)->rowCount(), commits + (local ? 1 : 0));
            QCOMPARE(model(&w)->rowOf(Oid::workdirId()) >= 0, local);
        };
        choose(QStringLiteral("refs/heads/topic"), r.rev("topic"), 2, false);
        choose(QStringLiteral("refs/tags/v1"), r.rev("master"), 1, false);
        choose(QStringLiteral("refs/heads/other"), r.rev("master"), 1, false);
        // The current branch by name, all branches, all refs.
        choose(QStringLiteral("refs/heads/master"), r.rev("master"), 1, true);
        choose(BranchPicker::branchesSpec(), r.rev("master"), 2, true);
        choose(BranchPicker::allSpec(), r.rev("master"), 2, true);

        // The branch shown is checked out outside gitq, at the same commit: the rows come back.
        choose(QStringLiteral("refs/heads/other"), r.rev("master"), 1, false);
        r.git({"checkout", "-q", "other"});
        tab->refreshLocalChanges();
        QTRY_COMPARE(model(&w)->rowCount(), 2);
        QVERIFY(model(&w)->commitAt(0)->id.isWorkdir());
        QSettings().remove(QStringLiteral("session"));
    }

    // "Stashes" in the branch picker: the stashes instead of the commits, each in two sections.
    void stashes() {
        QSettings().remove(QStringLiteral("session"));
        test::TestRepo r;
        const QString base = r.commit("Initial commit", {{"both.txt", textLines("both", 60)}, {"keep.txt", "keep\n"},
                                                          {"staged.txt", textLines("staged", 5)}});
        // stash@{1} (-u): staged.txt staged, both.txt staged and changed again further down, an
        // untracked file. stash@{0}: keep.txt.
        QByteArray both = textLines("both", 60);
        both.replace("both 3\n", "both three\n");
        r.write("both.txt", both);
        QByteArray staged = textLines("staged", 5);
        staged.replace("staged 1\n", "staged one\n");
        r.write("staged.txt", staged);
        r.git({"add", "both.txt", "staged.txt"});
        both.replace("both 50\n", "both fifty\n");
        r.write("both.txt", both);
        r.write("new.txt", textLines("untracked", 80));   // room below both.txt's second copy
        r.git({"stash", "push", "-q", "-u", "-m", "two parts"});
        r.write("keep.txt", "kept\n");
        r.git({"stash", "-q"});
        const QString s0 = r.rev("stash@{0}"), s1 = r.rev("stash@{1}");

        MainWindow w(r.path(), {});
        w.resize(1200, 900);
        w.show();
        waitLoaded(&w);
        RepoTab *tab = w.currentTab();
        auto *picker = child<BranchPicker>(&w, "branchPicker");
        auto *list = child<QListWidget>(&w, "branchList");
        auto *filter = child<QLineEdit>(&w, "branchFilter");
        auto *view = child<DiffView>(&w, "diffView");
        QCOMPARE(model(&w)->rowCount(), 1);

        // The entry follows "All refs", with the number of stashes.
        QTest::mouseClick(picker, Qt::LeftButton);
        QTRY_VERIFY(picker->isPopupVisible());
        QList<QListWidgetItem *> found = list->findItems(QStringLiteral("Stashes (2)"), Qt::MatchExactly);
        QCOMPARE(found.size(), 1);
        QCOMPARE(list->row(found[0]), list->row(list->findItems(QStringLiteral("All refs"), Qt::MatchExactly).value(0)) + 1);
        shot(child<QFrame>(&w, "branchPopup"), QStringLiteral("stash-picker"));
        QTest::keyClicks(filter, QStringLiteral("stash"));
        QTest::keyClick(filter, Qt::Key_Return);
        QVERIFY(!picker->isPopupVisible());
        QVERIFY(tab->showingStashes());
        QCOMPARE(tab->branch(), BranchPicker::stashesSpec());
        QCOMPARE(picker->text(), QStringLiteral("Stashes"));

        // One row each, newest first, with its stash@{n} label and no lanes; no local changes row.
        QTRY_COMPARE(model(&w)->rowCount(), 2);
        QCOMPARE(model(&w)->commitAt(0)->id.hex(), s0);
        QCOMPARE(model(&w)->commitAt(1)->id.hex(), s1);
        QCOMPARE(model(&w)->commitAt(1)->subject, QStringLiteral("On master: two parts"));
        QVERIFY(model(&w)->commitAt(1)->parents.isEmpty());
        for (int i = 0; i < 2; ++i) {
            const QList<RefInfo> refs = model(&w)->refsFor(model(&w)->commitAt(i)->id);
            QCOMPARE(refs.size(), 1);
            QCOMPARE(refs[0].kind, RefInfo::Stash);
            QCOMPARE(refs[0].name, QStringLiteral("stash@{%1}").arg(i));
        }
        QTRY_COMPARE(selectedId(&w), s0);

        // Its two sections: both.txt is in each, as two files.
        selectId(&w, s1);
        const QString again = FileDiff::sectionKey(1, QStringLiteral("both.txt"));
        QTRY_COMPARE(diffFiles(&w), (QStringList{"both.txt", "staged.txt", again, "new.txt"}));
        QString text = diffText(&w);
        QVERIFY2(text.contains(QStringLiteral("Staged · 2 files")), qPrintable(text));
        QVERIFY(text.contains(QStringLiteral("Unstaged and untracked · 2 files")));
        QVERIFY(text.indexOf(QStringLiteral("Staged · ")) < text.indexOf(QStringLiteral("both three")));
        QVERIFY(text.indexOf(QStringLiteral("both three")) < text.indexOf(QStringLiteral("Unstaged and untracked · ")));
        QVERIFY(text.indexOf(QStringLiteral("Unstaged and untracked · ")) < text.indexOf(QStringLiteral("both fifty")));
        QVERIFY(!text.contains(QChar(0)));
        QCOMPARE(text.count(QStringLiteral("both 2\n")), 1);   // only around the staged change
        QVERIFY(text.contains(QStringLiteral("Parent: ") + Oid::fromHex(base).shortHex(10)));
        shot(&w, QStringLiteral("stash"));

        // Folding one copy leaves the other; so does showing the lines a hunk leaves out.
        auto click = [&](const QRectF &b) {
            QVERIFY(!b.isNull());
            QTest::mouseClick(view->viewport(), Qt::LeftButton, {}, b.center().toPoint());
        };
        view->scrollToFile(again);
        QTRY_VERIFY(!view->foldButton(again).isNull());
        click(view->foldButton(again));
        QVERIFY(view->isFolded(again));
        QVERIFY(!view->isFolded(QStringLiteral("both.txt")));
        QVERIFY(diffText(&w).contains(QStringLiteral("both three")));
        QVERIFY(!diffText(&w).contains(QStringLiteral("both fifty")));
        click(view->foldButton(again));
        QVERIFY(!view->isFolded(again));
        QVERIFY(view->expandGap(QStringLiteral("both.txt"), 1, DiffView::ExpandAll));
        QTRY_VERIFY(view->hasExpanded(QStringLiteral("both.txt")));
        QVERIFY(!view->hasExpanded(again));
        QCOMPARE(diffText(&w).count(QStringLiteral("both 30\n")), 1);   // the staged copy, shown whole

        // The file list: a node for each section.
        Files files(child<QTreeView>(&w, "fileList"));
        QModelIndexList sections;
        for (int i = 0; i < files.model->rowCount(); ++i)
            if (files.model->index(i, 0).data(FileListModel::IsSectionRole).toBool()) sections << files.model->index(i, 0);
        QCOMPARE(sections.size(), 2);
        QCOMPARE(sections[0].data(Qt::DisplayRole).toString(), QStringLiteral("Staged"));
        QCOMPARE(sections[1].data(Qt::DisplayRole).toString(), QStringLiteral("Unstaged and untracked"));
        const QModelIndex first = files.file("both.txt"), second = files.model->indexOfPath(again);
        QVERIFY(first.isValid() && second.isValid());
        QCOMPARE(first.parent(), sections[0]);
        QCOMPARE(second.parent(), sections[1]);
        QCOMPARE(second.data(Qt::DisplayRole).toString(), QStringLiteral("both.txt"));
        files.click(second);
        QTRY_COMPARE(view->fileAtTop(), again);
        files.click(first);
        QTRY_COMPARE(view->fileAtTop(), QStringLiteral("both.txt"));

        // A label's menu: the stash's name.
        RefInfo label = model(&w)->refsFor(Oid::fromHex(s1)).value(0);
        QTimer::singleShot(100, this, [] {
            auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            if (!menu) return;
            for (QAction *a : menu->actions())
                if (a->text() == QStringLiteral("Copy stash name")) menu->setActiveAction(a);
            QTest::keyClick(menu, Qt::Key_Return);
        });
        emit child<CommitListView>(&w, "commitList")->refContextMenu(1, label, w.mapToGlobal(QPoint(200, 200)));
        QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("stash@{1}"));

        // A stash made outside gitq shows up.
        r.write("keep.txt", "again\n");
        r.git({"stash", "-q"});
        tab->refreshLocalChanges();
        QTRY_COMPARE(model(&w)->rowCount(), 3);
        QVERIFY(tab->showingStashes());

        // Two stashes selected: from the older one's work tree to the newer one's, no sections.
        auto *commits = child<QTreeView>(&w, "commitList");
        commits->setCurrentIndex(model(&w)->index(0, 0));
        QTRY_COMPARE(selectedId(&w), r.rev("stash@{0}"));
        commits->selectionModel()->select(model(&w)->index(1, 0), QItemSelectionModel::Select | QItemSelectionModel::Rows);
        QTRY_VERIFY(diffText(&w).contains(QStringLiteral("untracked files are left out")));
        QTRY_COMPARE(diffFiles(&w), QStringList{QStringLiteral("keep.txt")});
        text = diffText(&w);
        QVERIFY(text.indexOf(QStringLiteral("stash@{1}")) >= 0 &&
                text.indexOf(QStringLiteral("stash@{1}")) < text.indexOf(QStringLiteral("stash@{0}")));
        QVERIFY(text.contains(QStringLiteral("-kept")) && text.contains(QStringLiteral("+again")));
        QVERIFY(!text.contains(QStringLiteral("Staged · ")));

        // The base commit's link: back to the commits, with it selected.
        selectId(&w, r.rev("stash@{2}"));
        emit view->commitLinkActivated(Oid::fromHex(base));
        QTRY_VERIFY(!tab->showingStashes());
        QTRY_COMPARE(selectedId(&w), base);
        QCOMPARE(picker->text(), QStringLiteral("master"));
        QCOMPARE(model(&w)->rowCount(), 1);

        // No stashes any more: back to the commits.
        tab->setBranch(BranchPicker::stashesSpec());
        QTRY_COMPARE(model(&w)->rowCount(), 3);
        r.git({"stash", "clear"});
        tab->startLoad(true);
        QVERIFY(!tab->showingStashes());
        QVERIFY(w.statusBar()->currentMessage().contains(QStringLiteral("no stashes any more")));
        QTRY_COMPARE(selectedId(&w), base);
        QCOMPARE(picker->text(), QStringLiteral("master"));
        // ... and the entry is gone.
        QTest::mouseClick(picker, Qt::LeftButton);
        QTRY_VERIFY(picker->isPopupVisible());
        QVERIFY(list->findItems(QStringLiteral("Stashes"), Qt::MatchStartsWith).isEmpty());
        QTest::keyClick(filter, Qt::Key_Escape);
        QSettings().remove(QStringLiteral("session"));
    }

    void dockablePanes() {
        auto reset = [](QWidget *w) {
            for (QAction *a : w->findChildren<QAction *>())
                if (a->text() == QStringLiteral("&Reset layout")) return a->trigger();
            qFatal("no Reset layout action");
        };
        {
            MainWindow w(repo->path(), {});
            w.resize(1200, 900);
            w.show();
            QVERIFY(QTest::qWaitForWindowActive(&w));
            waitLoaded(&w);
            auto *commits = child<ads::CDockWidget>(&w, "commitsPane");
            auto *diffPane = child<ads::CDockWidget>(&w, "diffPane");
            auto *files = child<ads::CDockWidget>(&w, "filesPane");
            QVERIFY(commits->dockAreaWidget() != files->dockAreaWidget());
            QVERIFY(diffPane->dockAreaWidget() != files->dockAreaWidget());

            // Closing a pane hides it; the View menu brings it back.
            diffPane->toggleViewAction()->trigger();
            QVERIFY(!child<DiffView>(&w, "diffView")->isVisible());
            reset(&w);
            QTRY_VERIFY(child<DiffView>(&w, "diffView")->isVisible());

            // Window shortcuts still work with focus in a floating pane.
            diffPane->setFloating();
            QVERIFY(diffPane->isFloating());
            QWidget *floating = diffPane->window();
            QVERIFY(floating != &w);
            floating->activateWindow();
            QVERIFY(QTest::qWaitForWindowActive(floating));
            auto *diff = child<DiffView>(floating, "diffView");
            diff->setFocus();
            QString before = selectedId(&w);
            QTest::keyClick(diff, Qt::Key_N);
            QTRY_VERIFY(selectedId(&w) != before);

            // Tab the file list with the commit list; the layout is saved on close.
            reset(&w);
            w.findChild<ads::CDockManager *>()->addDockWidgetTabToArea(files, commits->dockAreaWidget());
            QCOMPARE(files->dockAreaWidget(), commits->dockAreaWidget());
            w.close();
        }
        {
            // A pane hidden behind another tab is detached from the widget tree, so look it up globally.
            auto pane = [](const char *name) {
                for (QWidget *x : QApplication::allWidgets())
                    if (x->objectName() == QLatin1String(name)) return static_cast<ads::CDockWidget *>(x);
                qFatal("no pane %s", name);
            };
            MainWindow w(repo->path(), {});
            w.resize(1200, 900);
            w.show();
            auto *commits = pane("commitsPane");
            auto *files = pane("filesPane");
            QCOMPARE(files->dockAreaWidget(), commits->dockAreaWidget());
            reset(&w);
            QVERIFY(files->dockAreaWidget() != commits->dockAreaWidget());
            w.close();
        }
    }

    void tabsAndSession() {
        QSettings().remove(QStringLiteral("session"));
        test::TestRepo other;
        other.commit("Other repository", {{"a.txt", "a\n"}});
        auto canon = [](const QString &p) { return QFileInfo(p).canonicalFilePath(); };
        auto tabModel = [](RepoTab *t) {
            return static_cast<CommitModel *>(t->findChild<QTreeView *>(QStringLiteral("commitList"))->model());
        };
        {
            MainWindow w(repo->path(), {});
            w.resize(1200, 900);
            w.show();
            waitLoaded(&w);
            RepoTab *first = w.currentTab();
            w.openRepository(other.path());
            QCOMPARE(w.tabCount(), 2);
            QCOMPARE(canon(w.currentTab()->displayPath()), canon(other.path()));
            QTRY_COMPARE(tabModel(w.currentTab())->rowCount(), 1);
            QCOMPARE(child<QTabBar>(&w, "repoTabs")->tabText(1), QFileInfo(other.path()).fileName());

            // Opening an open repository switches to its tab; new arguments reopen it in place.
            w.openRepository(repo->path());
            QCOMPARE(w.tabCount(), 2);
            QCOMPARE(w.currentTab(), first);
            w.openRepository(other.path(), {QStringLiteral("--"), QStringLiteral("a.txt")});
            QCOMPARE(w.tabCount(), 2);
            QCOMPARE(w.tab(0), first);
            QCOMPARE(w.currentTab(), w.tab(1));
            QCOMPARE(w.tab(1)->args(), (QStringList{"--", "a.txt"}));
            QCOMPARE(w.tab(1)->views().size(), 2);   // "All files" + "Command line"
            w.setCurrentTab(0);
            w.close();   // saves the session
        }
        {
            // The previous tabs come back; only the current one loads.
            MainWindow w;
            w.restoreSession();
            w.resize(1200, 900);
            w.show();
            QCOMPARE(w.tabCount(), 2);
            QCOMPARE(w.currentTab(), w.tab(0));
            QCOMPARE(canon(w.tab(0)->displayPath()), canon(repo->path()));
            QCOMPARE(w.tab(1)->args(), (QStringList{"--", "a.txt"}));
            QTRY_COMPARE(tabModel(w.tab(0))->rowCount(), 5);
            QVERIFY(!w.tab(1)->isActivated());
            w.setCurrentTab(1);
            QTRY_COMPARE(tabModel(w.tab(1))->rowCount(), 1);

            // Without tabs the welcome page lists the recent repositories, most recent first.
            w.closeTab(0);
            w.closeTab(0);
            QCOMPARE(w.tabCount(), 0);
            QCOMPARE(w.windowTitle(), QStringLiteral("gitq"));
            auto *recent = child<QListWidget>(&w, "recentList");
            QTRY_VERIFY(recent->isVisible());
            QCOMPARE(recent->count(), 2);
            QCOMPARE(canon(recent->item(0)->data(Qt::UserRole).toString()), canon(other.path()));
            QCOMPARE(canon(recent->item(1)->data(Qt::UserRole).toString()), canon(repo->path()));
            shot(&w, QStringLiteral("08-welcome"));
            emit recent->itemClicked(recent->item(1));
            QTRY_COMPARE(w.tabCount(), 1);
            QCOMPARE(canon(w.currentTab()->displayPath()), canon(repo->path()));
            QTRY_COMPARE(tabModel(w.currentTab())->rowCount(), 5);
            w.close();
        }
        {
            // All tabs were closed but one: the next run restores just that.
            MainWindow w;
            w.restoreSession();
            QCOMPARE(w.tabCount(), 1);
            w.close();
        }
    }
};

QTEST_MAIN(TestMainWindow)
#include "tst_mainwindow.moc"
