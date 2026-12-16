// File list model: folder nodes and their line counts.
#include "model/FileListModel.h"

#include <QTest>

using namespace gitq;

namespace {

FileListModel::Entry file(const QString &path, int added, int removed, bool binary = false) {
    FileListModel::Entry e;
    e.path = path;
    e.status = QLatin1Char('M');
    e.added = added;
    e.removed = removed;
    e.binary = binary;
    return e;
}

QPair<int, int> counts(const QModelIndex &idx) {
    return {idx.data(FileListModel::AddedRole).toInt(), idx.data(FileListModel::RemovedRole).toInt()};
}

} // namespace

class TestFileListModel : public QObject {
    Q_OBJECT
private slots:
    void groupedFolderCounts() {
        FileListModel m;
        m.setMode(FileListModel::Grouped);
        m.setEntries({file("README", 1, 0), file("src/a.c", 3, 1), file("src/b.c", 2, 5), file("src/ui/c.c", 7, 0)}, true);
        // Grouped: a folder holds the files directly in it, and counts them alone.
        const QModelIndex src = m.indexOfFolder("src"), ui = m.indexOfFolder("src/ui");
        QVERIFY(src.isValid() && ui.isValid());
        QCOMPARE(counts(src), qMakePair(5, 6));
        QCOMPARE(counts(ui), qMakePair(7, 0));
        // Files keep their own; "Comments" has none.
        QCOMPARE(counts(m.indexOfPath("src/a.c")), qMakePair(3, 1));
        QCOMPARE(counts(m.commentsIndex()), qMakePair(-1, -1));
    }

    void treeFolderCounts() {
        FileListModel m;
        m.setMode(FileListModel::Tree);
        m.setEntries({file("src/a.c", 3, 1), file("src/ui/c.c", 7, 0), file("src/ui/deep/d.c", 0, 4), file("doc/x.md", 1, 1)},
                     false);
        // Tree: a folder counts everything below it.
        QCOMPARE(counts(m.indexOfFolder("src/ui/deep")), qMakePair(0, 4));
        QCOMPARE(counts(m.indexOfFolder("src/ui")), qMakePair(7, 4));
        QCOMPARE(counts(m.indexOfFolder("src")), qMakePair(10, 5));
        QCOMPARE(counts(m.indexOfFolder("doc")), qMakePair(1, 1));
        // Changing modes recounts.
        m.setMode(FileListModel::Grouped);
        QCOMPARE(counts(m.indexOfFolder("src")), qMakePair(3, 1));
        QCOMPARE(counts(m.indexOfFolder("src/ui")), qMakePair(7, 0));
    }

    void folderCountsLeaveOut() {
        FileListModel m;
        m.setMode(FileListModel::Tree);
        FileListModel::Entry sub;
        sub.path = "lib/sub";
        sub.status = QLatin1Char('M');
        sub.submodule = sub.expandable = true;
        sub.inSubmodule = "lib/sub";
        FileListModel::Entry inSub = file("lib/sub/x/y.c", 9, 9);
        inSub.inSubmodule = "lib/sub";
        m.setEntries({file("img/logo.png", 0, 0, true), file("img/notes.txt", 2, 0), file("bin/tool", 0, 0, true), sub,
                      inSub, file("lib/z.c", 1, 2)},
                     false);
        // Binary files have no lines: a folder holding only binary files has no counts.
        QCOMPARE(counts(m.indexOfFolder("img")), qMakePair(2, 0));
        QCOMPARE(counts(m.indexOfFolder("bin")), qMakePair(-1, -1));
        // A submodule's files count inside the submodule (its folders), not for the folder holding it.
        QCOMPARE(counts(m.indexOfFolder("lib")), qMakePair(1, 2));
        QCOMPARE(counts(m.indexOfFolder("lib/sub/x")), qMakePair(9, 9));
        QCOMPARE(counts(m.indexOfPath("lib/sub")), qMakePair(-1, -1));
    }

    void fullTreeFoldersHaveNoCounts() {
        // The full tree lists files without changes: their folders have no counts either.
        FileListModel m;
        m.setMode(FileListModel::Tree);
        FileListModel::Entry a, b;
        a.path = "src/a.c";
        b.path = "src/ui/b.c";
        m.setEntries({a, b}, false);
        QCOMPARE(counts(m.indexOfFolder("src")), qMakePair(-1, -1));
        QCOMPARE(counts(m.indexOfFolder("src/ui")), qMakePair(-1, -1));
    }

    void zeroCountsAreCounts() {
        // A rename without changes: +0 −0, and so is its folder.
        FileListModel m;
        m.setMode(FileListModel::Grouped);
        m.setEntries({file("src/moved.c", 0, 0)}, false);
        QCOMPARE(counts(m.indexOfFolder("src")), qMakePair(0, 0));
    }
};

QTEST_MAIN(TestFileListModel)
#include "tst_filelistmodel.moc"
