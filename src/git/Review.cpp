#include "git/Review.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>

#include <git2.h>

namespace gitq {

namespace {

constexpr int kFormat = 1;   // of reviews.json

QJsonObject readStore(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    return doc.isObject() ? doc.object() : QJsonObject();
}

} // namespace

QString Reviews::fingerprint(const FileDiff &f) {
    QCryptographicHash h(QCryptographicHash::Sha1);
    auto add = [&](const QString &s) {
        h.addData(s.toUtf8());
        h.addData(QByteArrayView("\n", 1));
    };
    add(QString(f.status));
    add(f.oldPath);
    add(f.newPath);
    bool inHunks = false;
    for (const QString &line : f.lines) {
        if (line.startsWith(QLatin1String("@@"))) {
            // Where the hunk is doesn't matter, only what it changes.
            inHunks = true;
            add(QStringLiteral("@@"));
            continue;
        }
        if (inHunks) {
            add(line);
            continue;
        }
        // The lines about the file: its modes count; its blobs only for a binary file (a text
        // file's base side may change in a rebase while its changes stay the same).
        if (line.startsWith(QLatin1String("diff ")) || line.startsWith(QLatin1String("--- ")) ||
            line.startsWith(QLatin1String("+++ ")) || line.startsWith(QLatin1String("similarity index")) ||
            line.startsWith(QLatin1String("dissimilarity index")))
            continue;
        if (line.startsWith(QLatin1String("index ")) && !f.binary) continue;
        add(line);
    }
    return QString::fromLatin1(h.result().toHex());
}

DiffOptions Reviews::fingerprintOptions() { return DiffOptions(); }

QString Reviews::defaultBase(const Repository &repo, const RefSet &refs, const QString &topic) {
    auto exists = [&](const QString &full) {
        if (full.isEmpty() || full == topic) return false;
        for (const RefInfo &r : refs.refs)
            if (r.fullName == full) return true;
        return false;
    };
    QStringList candidates;
    // The remote's default branch.
    git_reference *ref = nullptr;
    if (git_reference_lookup(&ref, repo.raw(), "refs/remotes/origin/HEAD") == 0) {
        if (git_reference_type(ref) == GIT_REFERENCE_SYMBOLIC)
            candidates << QString::fromUtf8(git_reference_symbolic_target(ref));
        git_reference_free(ref);
    }
    git_error_clear();
    const QStringList names{QStringLiteral("main"), QStringLiteral("master"), QStringLiteral("trunk"), QStringLiteral("develop")};
    for (const QString &n : names) candidates << QStringLiteral("refs/heads/") + n;
    for (const QString &n : names) candidates << QStringLiteral("refs/remotes/origin/") + n;
    for (const QString &c : std::as_const(candidates))
        if (exists(c)) return c;
    return {};
}

QString Reviews::storePath(const Repository &repo) {
    const char *common = git_repository_commondir(repo.raw());
    const QString dir = common ? QString::fromUtf8(common) : repo.path();
    return QDir(dir).filePath(QStringLiteral("gitq/reviews.json"));
}

ReviewState Reviews::load(const Repository &repo, const QString &topic) {
    ReviewState s;
    const QJsonObject review = readStore(storePath(repo)).value(QLatin1String("reviews")).toObject().value(topic).toObject();
    s.base = review.value(QLatin1String("base")).toString();
    const QJsonObject viewed = review.value(QLatin1String("viewed")).toObject();
    for (auto it = viewed.begin(); it != viewed.end(); ++it) s.viewed.insert(it.key(), it.value().toString());
    return s;
}

bool Reviews::save(const Repository &repo, const QString &topic, const ReviewState &state, QString *error) {
    const QString path = storePath(repo);
    QJsonObject root = readStore(path);
    QJsonObject reviews = root.value(QLatin1String("reviews")).toObject();
    if (state.base.isEmpty() && state.viewed.isEmpty()) {
        reviews.remove(topic);
    } else {
        QJsonObject viewed;
        for (auto it = state.viewed.cbegin(); it != state.viewed.cend(); ++it) viewed.insert(it.key(), it.value());
        QJsonObject review;
        review.insert(QLatin1String("base"), state.base);
        review.insert(QLatin1String("viewed"), viewed);
        reviews.insert(topic, review);
    }
    root.insert(QLatin1String("format"), kFormat);
    root.insert(QLatin1String("reviews"), reviews);
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
        if (error) *error = QObject::tr("Can't create %1").arg(QFileInfo(path).absolutePath());
        return false;
    }
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(QJsonDocument(root).toJson(QJsonDocument::Indented)) < 0 || !f.commit()) {
        if (error) *error = QObject::tr("Can't write %1: %2").arg(path, f.errorString());
        return false;
    }
    return true;
}

} // namespace gitq
