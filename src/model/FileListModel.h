// The file list to the right of the diff, as a tree:
// - Flat: the files the commit changes, one row each; a submodule is a node holding its own changed files.
// - Grouped: the same, with a node for each folder holding the files directly in it.
// - Tree: nested folder nodes (the changed files, or all files of the commit).
// A diff in sections (a stash's staged and unstaged changes) has a node for each section at the
// top, holding its files in the mode's layout.
#pragma once

#include <QAbstractItemModel>
#include <QHash>
#include <QSet>
#include <QStringList>

#include <memory>
#include <vector>

namespace gitq {

class FileListModel : public QAbstractItemModel {
    Q_OBJECT
public:
    enum Role {
        PathRole = Qt::UserRole + 1,   // a file's or submodule's Entry::path, its id (empty for "Comments" and folders)
        IsCommentsRole,
        StatusRole,
        IsFolderRole,   // a folder node
        AddedRole,      // lines added, -1 if unknown; a folder: its files' together
        RemovedRole,    // lines removed, -1 if unknown; a folder: its files' together
        BinaryRole,
        NameRole,       // what to show: the path relative to its parent node, or the name
        IsSubmoduleRole,
        ExpandableRole,   // a submodule whose file changes can be shown
        FolderPathRole,   // a folder node's path; in a list with sections, qualified by its section (folderKey())
        ViewedRole,       // reviewing: a file's DiffView::ViewedState (none when not reviewing)
        IsSectionRole,    // a section's node (also a folder node: IsFolderRole)
    };

    enum Mode { Flat, Grouped, Tree };

    struct Entry {
        // The file's FileDiff::id(): its path, or a key of its own for a file in more than one
        // section (FileDiff::pathOfId() gives its path). Empty for the "Comments" entry.
        QString path;
        QChar status;       // A/M/D/R... for changes, null in tree mode
        int added = -1, removed = -1;
        bool binary = false;
        QString inSubmodule;      // innermost submodule containing the file (empty: none)
        bool submodule = false;   // the entry is a submodule
        bool expandable = false;  // ... whose file changes can be shown
        int section = -1;         // a diff in sections: the section the file is in (-1: no sections)
        QString sectionTitle;     // ... and its title
    };
    // A list with sections: the FolderPathRole of the folder `folder` in section `section` (empty
    // folder: the section's own node).
    static QString folderKey(int section, const QString &folder);

    explicit FileListModel(QObject *parent = nullptr);
    ~FileListModel() override;

    void setEntries(const QList<Entry> &entries, bool withComments);
    void setMode(Mode m);
    Mode mode() const { return m_mode; }
    void setHighlightedPaths(const QSet<QString> &paths);
    // Reviewing: each file's state (path -> DiffView::ViewedState; files not in it are not viewed).
    void setReviewing(bool on);
    void setViewed(const QHash<QString, int> &states);

    QModelIndex indexOfPath(const QString &path) const;      // a file or submodule
    QModelIndex indexOfFolder(const QString &path) const;    // a folder node
    QModelIndex commentsIndex() const;
    // The paths of the files (not submodules) under `idx`, in order.
    QStringList filesUnder(const QModelIndex &idx) const;
    // Every node, depth first.
    QList<QModelIndex> allIndexes() const;

    QModelIndex index(int row, int column, const QModelIndex &parent = {}) const override;
    QModelIndex parent(const QModelIndex &child) const override;
    int rowCount(const QModelIndex &parent = {}) const override;
    int columnCount(const QModelIndex &parent = {}) const override;
    bool hasChildren(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;

private:
    struct Node;
    void rebuild();
    Node *nodeOf(const QModelIndex &idx) const;
    QModelIndex indexOf(const Node *n) const;

    QList<Entry> m_files;   // as given
    bool m_withComments = false;
    Mode m_mode = Flat;
    std::unique_ptr<Node> m_root;
    QHash<QString, Node *> m_byPath, m_byFolder;
    QSet<QString> m_highlighted;
    bool m_reviewing = false;
    QHash<QString, int> m_viewed;
};

} // namespace gitq
