#include "model/FileListModel.h"

#include "git/DiffEngine.h"

#include <QFont>
#include <QMap>

#include <algorithm>
#include <functional>

namespace gitq {

struct FileListModel::Node {
    enum Kind { Root, Comments, File, Folder, Submodule, Section };
    Kind kind = Root;
    Entry e;
    QString name;     // NameRole
    QString folder;   // folder and section nodes: the folder's full path (folderKey() with sections)
    int section = -1; // a list with sections: the section the node is in
    Node *parent = nullptr;
    int row = 0;
    std::vector<std::unique_ptr<Node>> children;

    Node *add(Node *n) {
        n->parent = this;
        children.emplace_back(n);
        return n;
    }
};

FileListModel::FileListModel(QObject *parent) : QAbstractItemModel(parent), m_root(std::make_unique<Node>()) {}

FileListModel::~FileListModel() = default;

QString FileListModel::folderKey(int section, const QString &folder) { return FileDiff::sectionKey(section, folder); }

void FileListModel::setEntries(const QList<Entry> &entries, bool withComments) {
    m_files = entries;
    m_withComments = withComments;
    rebuild();
}

void FileListModel::setMode(Mode m) {
    if (m == m_mode) return;
    m_mode = m;
    rebuild();
}

void FileListModel::rebuild() {
    beginResetModel();
    m_root = std::make_unique<Node>();
    m_byPath.clear();
    m_byFolder.clear();
    if (m_withComments) {
        auto *c = new Node;
        c->kind = Node::Comments;
        c->name = tr("Comments");
        m_root->add(c);
    }

    // A node for each entry; the submodules are the containers of the files inside them.
    QList<Node *> nodes;
    QHash<QString, Node *> subs;
    for (const Entry &e : std::as_const(m_files)) {
        auto *n = new Node;
        n->kind = e.submodule ? Node::Submodule : Node::File;
        n->e = e;
        nodes.append(n);
        if (e.submodule) subs.insert(FileDiff::sectionKey(e.section, FileDiff::pathOfId(e.path)), n);   // by section and path
    }
    // The top containers: the root, or with sections a node for each section (in their order).
    QHash<int, Node *> sections;
    for (Node *n : std::as_const(nodes)) {
        n->section = n->e.section;
        if (n->e.section < 0 || sections.contains(n->e.section)) continue;
        auto *sn = m_root->add(new Node);
        sn->kind = Node::Section;
        sn->section = n->e.section;
        sn->name = n->e.sectionTitle;
        sn->folder = folderKey(n->e.section, QString());
        sections.insert(n->e.section, sn);
    }
    QList<Node *> containers;
    if (sections.isEmpty()) containers.append(m_root.get());
    for (const auto &c : m_root->children)
        if (c->kind == Node::Section) containers.append(c.get());
    QHash<Node *, QList<Node *>> members;
    for (Node *n : std::as_const(nodes)) {
        Node *c = sections.value(n->e.section, m_root.get());
        if (!n->e.inSubmodule.isEmpty() && n->e.inSubmodule != FileDiff::pathOfId(n->e.path))
            c = subs.value(FileDiff::sectionKey(n->section, n->e.inSubmodule), c);
        members[c].append(n);
        if (n->kind == Node::Submodule) containers.append(n);
    }

    for (Node *c : std::as_const(containers)) {
        const bool top = c == m_root.get() || c->kind == Node::Section;
        const QString prefix = top ? QString() : FileDiff::pathOfId(c->e.path) + QLatin1Char('/');
        auto rel = [&](const QString &p) { return p.startsWith(prefix) ? p.mid(prefix.size()) : p; };
        // A folder's FolderPathRole: its path, qualified by its section in a list with sections.
        auto folderPath = [&](const QString &folder) { return c->section < 0 ? folder : folderKey(c->section, folder); };
        const QList<Node *> list = members.value(c);
        if (m_mode == Flat) {
            for (Node *n : list) {
                n->name = rel(FileDiff::pathOfId(n->e.path));
                c->add(n);
            }
        } else if (m_mode == Grouped) {
            // Files at the top first, then a node per folder (sorted) with the files directly in it.
            QMap<QString, QList<Node *>> folders;
            for (Node *n : list) {
                const QString r = rel(FileDiff::pathOfId(n->e.path));
                const int slash = int(r.lastIndexOf(QLatin1Char('/')));
                n->name = r.mid(slash + 1);
                if (slash < 0) c->add(n);
                else folders[r.left(slash)].append(n);
            }
            for (auto it = folders.cbegin(); it != folders.cend(); ++it) {
                auto *f = c->add(new Node);
                f->kind = Node::Folder;
                f->section = c->section;
                f->folder = folderPath(prefix + it.key());
                f->name = it.key() + QLatin1Char('/');
                for (Node *n : it.value()) f->add(n);
            }
        } else {
            // Nested folders.
            QHash<QString, Node *> dirs;
            std::function<Node *(const QString &)> dirNode = [&](const QString &d) -> Node * {
                if (d.isEmpty()) return c;
                if (Node *f = dirs.value(d)) return f;
                const int slash = int(d.lastIndexOf(QLatin1Char('/')));
                Node *parent = dirNode(slash < 0 ? QString() : d.left(slash));
                auto *f = parent->add(new Node);
                f->kind = Node::Folder;
                f->section = c->section;
                f->folder = folderPath(prefix + d);
                f->name = d.mid(slash + 1);
                dirs.insert(d, f);
                return f;
            };
            for (Node *n : list) {
                const QString r = rel(FileDiff::pathOfId(n->e.path));
                const int slash = int(r.lastIndexOf(QLatin1Char('/')));
                n->name = r.mid(slash + 1);
                dirNode(slash < 0 ? QString() : r.left(slash))->add(n);
            }
        }
    }

    // Tree: folders first, then by name. Then rows, lookups and the folders' line counts.
    std::function<void(Node *)> finish = [&](Node *p) {
        if (m_mode == Tree) {
            std::stable_sort(p->children.begin(), p->children.end(), [](const auto &a, const auto &b) {
                // "Comments" first, then the sections in their order, then folders, then files.
                auto rank = [](const Node &n) {
                    return n.kind == Node::Comments ? 0 : n.kind == Node::Section ? 1 : n.kind == Node::Folder ? 2 : 3;
                };
                if (rank(*a) != rank(*b)) return rank(*a) < rank(*b);
                if (a->kind == Node::Section) return false;
                return a->name.compare(b->name, Qt::CaseInsensitive) < 0;
            });
        }
        for (int i = 0; i < int(p->children.size()); ++i) {
            Node *n = p->children[i].get();
            n->row = i;
            if (n->kind == Node::Folder || n->kind == Node::Section) m_byFolder.insert(n->folder, n);
            else if (n->kind == Node::File || n->kind == Node::Submodule) m_byPath.insert(n->e.path, n);
            finish(n);
        }
        // A folder's line counts are its files' and subfolders' together. A submodule's files count
        // for the submodule, not for the folder holding it, and binary files have no lines: a folder
        // with no file counted (only binary files, or the full tree's files) has none.
        if (p->kind != Node::Folder && p->kind != Node::Section) return;
        int added = 0, removed = 0;
        bool counted = false;
        for (const auto &c : p->children) {
            if (c->kind == Node::Submodule || (c->kind == Node::File && c->e.binary) || c->e.added < 0 || c->e.removed < 0)
                continue;
            added += c->e.added;
            removed += c->e.removed;
            counted = true;
        }
        if (counted) {
            p->e.added = added;
            p->e.removed = removed;
        }
    };
    finish(m_root.get());
    endResetModel();
}

void FileListModel::setHighlightedPaths(const QSet<QString> &paths) {
    m_highlighted = paths;
    std::function<void(Node *)> walk = [&](Node *p) {
        if (p->children.empty()) return;
        const QModelIndex par = indexOf(p);
        emit dataChanged(index(0, 0, par), index(int(p->children.size()) - 1, 0, par));
        for (const auto &c : p->children) walk(c.get());
    };
    walk(m_root.get());
}

FileListModel::Node *FileListModel::nodeOf(const QModelIndex &idx) const {
    return idx.isValid() ? static_cast<Node *>(idx.internalPointer()) : m_root.get();
}

QModelIndex FileListModel::indexOf(const Node *n) const {
    if (!n || n == m_root.get()) return {};
    return createIndex(n->row, 0, const_cast<Node *>(n));
}

QModelIndex FileListModel::indexOfPath(const QString &path) const {
    return path.isEmpty() ? QModelIndex() : indexOf(m_byPath.value(path));
}

QModelIndex FileListModel::indexOfFolder(const QString &path) const { return indexOf(m_byFolder.value(path)); }

QModelIndex FileListModel::commentsIndex() const {
    if (!m_root->children.empty() && m_root->children.front()->kind == Node::Comments) return index(0, 0);
    return {};
}

QStringList FileListModel::filesUnder(const QModelIndex &idx) const {
    QStringList out;
    std::function<void(const Node *)> walk = [&](const Node *n) {
        if (n->kind == Node::File) out << n->e.path;
        for (const auto &c : n->children) walk(c.get());
    };
    walk(nodeOf(idx));
    return out;
}

QList<QModelIndex> FileListModel::allIndexes() const {
    QList<QModelIndex> out;
    std::function<void(const Node *)> walk = [&](const Node *n) {
        for (const auto &c : n->children) {
            out << indexOf(c.get());
            walk(c.get());
        }
    };
    walk(m_root.get());
    return out;
}

QModelIndex FileListModel::index(int row, int column, const QModelIndex &parent) const {
    const Node *p = nodeOf(parent);
    if (column != 0 || row < 0 || row >= int(p->children.size())) return {};
    return createIndex(row, 0, p->children[row].get());
}

QModelIndex FileListModel::parent(const QModelIndex &child) const {
    if (!child.isValid()) return {};
    return indexOf(nodeOf(child)->parent);
}

int FileListModel::rowCount(const QModelIndex &parent) const {
    if (parent.isValid() && parent.column() != 0) return 0;
    return int(nodeOf(parent)->children.size());
}

int FileListModel::columnCount(const QModelIndex &) const { return 1; }

bool FileListModel::hasChildren(const QModelIndex &parent) const {
    const Node *n = nodeOf(parent);
    // A submodule whose files can be shown can be expanded before they are there.
    return !n->children.empty() || (n->kind == Node::Submodule && n->e.expandable);
}

QVariant FileListModel::data(const QModelIndex &idx, int role) const {
    if (!idx.isValid()) return {};
    const Node *n = nodeOf(idx);
    const Entry &e = n->e;
    const bool section = n->kind == Node::Section;
    const bool folder = n->kind == Node::Folder || section;
    const QString path = FileDiff::pathOfId(e.path);   // the file's, as shown
    switch (role) {
    case Qt::DisplayRole:
        if (section) return n->name;
        if (folder) return FileDiff::pathOfId(n->folder);
        return n->kind == Node::Comments ? tr("Comments") : path;
    case NameRole: return n->name;
    case Qt::ToolTipRole:
        if (section) return n->name;
        if (folder) return FileDiff::pathOfId(n->folder);
        if (m_reviewing && n->kind == Node::File) {
            const int v = m_viewed.value(e.path, 0);
            if (v == 1) return tr("%1\nViewed").arg(path);
            if (v == 2) return tr("%1\nChanged since you viewed it").arg(path);
        }
        return path;
    case PathRole: return e.path;
    case IsCommentsRole: return n->kind == Node::Comments;
    case IsFolderRole: return folder;
    case IsSectionRole: return section;
    case IsSubmoduleRole: return n->kind == Node::Submodule;
    case ExpandableRole: return n->kind == Node::Submodule && e.expandable;
    case FolderPathRole: return n->folder;
    case StatusRole: return e.status.isNull() ? QString() : QString(e.status);
    case AddedRole: return e.added;
    case RemovedRole: return e.removed;
    case BinaryRole: return e.binary;
    case ViewedRole:
        if (!m_reviewing || n->kind != Node::File) return {};
        return m_viewed.value(e.path, 0);
    case Qt::FontRole:
        if (!e.path.isEmpty() && m_highlighted.contains(e.path)) {
            QFont f;
            f.setBold(true);
            return f;
        }
        break;
    }
    return {};
}

void FileListModel::setReviewing(bool on) {
    if (on == m_reviewing) return;
    m_reviewing = on;
    rebuild();
}

void FileListModel::setViewed(const QHash<QString, int> &states) {
    if (states == m_viewed) return;
    m_viewed = states;
    for (const QModelIndex &idx : allIndexes()) emit dataChanged(idx, idx, {ViewedRole, Qt::ToolTipRole});
}

} // namespace gitq
