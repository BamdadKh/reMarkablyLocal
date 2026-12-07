#include "librarystore.h"
#include "libraryqml.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QJsonDocument>
#include <QLoggingCategory>
#include <QQmlEngine>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUuid>

#include <algorithm>

Q_LOGGING_CATEGORY(lcLib, "rm.library")

namespace backend {

QStringList pageIdsOf(const QJsonObject &content)
{
    QStringList ids;
    const QJsonObject cPages = content.value(QLatin1String("cPages")).toObject();
    if (!cPages.isEmpty()) {
        QList<QPair<QString, QString>> ordered;
        for (const QJsonValue &v : cPages.value(QLatin1String("pages")).toArray()) {
            const QJsonObject p = v.toObject();
            if (p.contains(QLatin1String("deleted")))
                continue;
            ordered.append({p.value(QLatin1String("idx")).toObject().value(QLatin1String("value")).toString(),
                            p.value(QLatin1String("id")).toString()});
        }
        std::stable_sort(ordered.begin(), ordered.end(),
                         [](const auto &a, const auto &b) { return a.first < b.first; });
        for (const auto &p : ordered)
            ids.append(p.second);
        return ids;
    }
    for (const QJsonValue &v : content.value(QLatin1String("pages")).toArray())
        ids.append(v.toString());
    return ids;
}

namespace {
QString newUuid() { return QUuid::createUuid().toString(QUuid::WithoutBraces); }
qint64 nowMs() { return QDateTime::currentMSecsSinceEpoch(); }

QJsonObject readJson(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return QJsonDocument::fromJson(f.readAll()).object();
}

bool writeJson(const QString &path, const QJsonObject &o)
{
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly))
        return false;
    f.write(QJsonDocument(o).toJson(QJsonDocument::Indented));
    return f.commit();
}

qint64 dirSize(const QString &path)
{
    qint64 total = 0;
    QFileInfo fi(path);
    if (fi.isFile())
        return fi.size();
    QDirIterator it(path, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        total += it.fileInfo().size();
    }
    return total;
}

// Page ids in display order. formatVersion 2 ("cPages", CRDT sequence ordered by idx) or the older
// plain "pages" array.
// fractional index between two CRDT positions (strings compared lexicographically)
QString idxAfter(const QString &prev)
{
    if (prev.isEmpty())
        return QStringLiteral("ba");
    QString s = prev;
    const QChar last = s.back();
    if (last < QLatin1Char('z'))
        s.back() = QChar(last.unicode() + 1);
    else
        s.append(QLatin1Char('n'));
    return s;
}

QJsonObject crdt(const QJsonValue &v) { return {{QStringLiteral("timestamp"), QStringLiteral("1:1")}, {QStringLiteral("value"), v}}; }
} // namespace

LibraryStore *LibraryStore::instance()
{
    static LibraryStore *s = new LibraryStore(QCoreApplication::instance());
    return s;
}

LibraryStore::LibraryStore(QObject *parent) : QObject(parent)
{
    // RM_LIBRARY_DIR overrides the store (tests, or pointing at another xochitl tree).
    m_root = qEnvironmentVariable("RM_LIBRARY_DIR");
    if (m_root.isEmpty())
        m_root = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/library");
    QDir().mkpath(m_root);
    m_root = QDir(m_root).absolutePath();
    qCInfo(lcLib) << "library at" << m_root;

    m_reloadTimer.setSingleShot(true);
    m_reloadTimer.setInterval(500);
    connect(&m_reloadTimer, &QTimer::timeout, this, &LibraryStore::reload);
    m_watcher = new QFileSystemWatcher(this);
    m_watcher->addPath(m_root);
    connect(m_watcher, &QFileSystemWatcher::directoryChanged, this, [this] {
        if (nowMs() > m_ignoreWatcherUntil)
            scheduleReload();
    });
    reload();
    m_ready = true;
}

void LibraryStore::scheduleReload() { m_reloadTimer.start(); }

qint64 LibraryStore::jsonMs(const QJsonValue &v)
{
    if (v.isString())
        return v.toString().toLongLong();
    if (v.isDouble())
        return qint64(v.toDouble());
    return 0;
}

bool LibraryStore::load(const QString &id, EntryData &e) const
{
    const QJsonObject md = readJson(filePath(id, QStringLiteral(".metadata")));
    if (md.isEmpty())
        return false;
    e = {};
    e.id = id;
    e.metadata = md;
    e.content = readJson(filePath(id, QStringLiteral(".content")));
    e.parent = md.value(QLatin1String("parent")).toString();
    e.isCollection = md.value(QLatin1String("type")).toString() == QLatin1String("CollectionType");
    e.visibleName = md.value(QLatin1String("visibleName")).toString();
    e.lastModified = jsonMs(md.value(QLatin1String("lastModified")));
    e.createdTime = jsonMs(md.value(QLatin1String("createdTime")));
    if (!e.createdTime)
        e.createdTime = e.lastModified;
    e.lastOpened = jsonMs(md.value(QLatin1String("lastOpened")));
    e.lastOpenedPage = md.value(QLatin1String("lastOpenedPage")).toInt();
    e.pinned = md.value(QLatin1String("pinned")).toBool();
    e.deleted = md.value(QLatin1String("deleted")).toBool();
    e.isNew = md.value(QLatin1String("new")).toBool();
    e.source = md.value(QLatin1String("source")).toString();
    if (!e.isCollection) {
        const QJsonObject &c = e.content;
        e.fileType = c.value(QLatin1String("fileType")).toString(QStringLiteral("notebook"));
        if (e.fileType.isEmpty())
            e.fileType = QStringLiteral("notebook");
        e.pageIds = pageIdsOf(c);
        e.coverPageNumber = c.value(QLatin1String("coverPageNumber")).toInt(-1);
        e.orientation = c.value(QLatin1String("orientation")).toString(QStringLiteral("portrait"));
        e.documentMetadata = c.value(QLatin1String("documentMetadata")).toObject();
        for (const QJsonValue &v : c.value(QLatin1String("pageTags")).toArray()) {
            const QJsonObject t = v.toObject();
            e.pageTags.append({t.value(QLatin1String("pageId")).toString(), t.value(QLatin1String("name")).toString(),
                               jsonMs(t.value(QLatin1String("timestamp")))});
        }
        e.sizeInBytes = dirSize(filePath(id, QString())) + QFileInfo(filePath(id, QStringLiteral(".pdf"))).size()
                        + QFileInfo(filePath(id, QStringLiteral(".epub"))).size();
    }
    for (const QJsonValue &v : e.content.value(QLatin1String("tags")).toArray()) {
        const QString name = v.isObject() ? v.toObject().value(QLatin1String("name")).toString() : v.toString();
        if (!name.isEmpty())
            e.tags.append(name);
    }
    return true;
}

void LibraryStore::reload()
{
    QHash<QString, EntryData> fresh;
    const QStringList files = QDir(m_root).entryList({QStringLiteral("*.metadata")}, QDir::Files);
    for (const QString &f : files) {
        const QString id = f.chopped(9);
        EntryData e;
        if (load(id, e))
            fresh.insert(id, e);
    }
    QStringList changedIds;
    for (auto it = fresh.cbegin(); it != fresh.cend(); ++it) {
        auto old = m_entries.constFind(it.key());
        if (old == m_entries.cend() || old->metadata != it->metadata || old->content != it->content)
            changedIds.append(it.key());
    }
    const bool any = !changedIds.isEmpty() || fresh.size() != m_entries.size();
    m_entries = std::move(fresh);
    qCInfo(lcLib) << "loaded" << m_entries.size() << "entries";
    for (const QString &id : changedIds)
        if (auto *w = m_wrappers.value(id))
            w->refresh();
    if (any)
        Q_EMIT changed();
}

const EntryData *LibraryStore::entry(const QString &id) const
{
    auto it = m_entries.constFind(id);
    return (it == m_entries.cend() || it->deleted) ? nullptr : &*it;
}

QList<const EntryData *> LibraryStore::entries() const
{
    QList<const EntryData *> out;
    for (const EntryData &e : m_entries)
        if (!e.deleted)
            out.append(&e);
    return out;
}

QStringList LibraryStore::childIds(const QString &parentId) const
{
    QStringList out;
    for (const EntryData &e : m_entries)
        if (!e.deleted && e.parent == parentId)
            out.append(e.id);
    return out;
}

bool LibraryStore::isAncestor(const QString &ancestor, const QString &id) const
{
    QString cur = id;
    for (int guard = 0; guard < 256; ++guard) {
        const EntryData *e = entry(cur);
        if (!e)
            return false;
        if (e->parent == ancestor)
            return true;
        cur = e->parent;
    }
    return false;
}

QString LibraryStore::topLevelOf(const QString &id) const
{
    QString cur = id;
    for (int guard = 0; guard < 256; ++guard) {
        if (cur.isEmpty() || cur == trashId())
            return cur;
        const EntryData *e = entry(cur);
        if (!e)
            return QString();
        cur = e->parent;
    }
    return QString();
}

bool LibraryStore::isInTrash(const QString &id) const { return topLevelOf(id) == trashId(); }

QString LibraryStore::filePath(const QString &id, const QString &suffix) const
{
    return m_root + QLatin1Char('/') + id + suffix;
}

QString LibraryStore::thumbnailPath(const QString &id, int page) const
{
    const EntryData *e = entry(id);
    if (!e || e->isCollection)
        return {};
    const QString dir = filePath(id, QStringLiteral(".thumbnails/"));
    if (page >= 0 && page < e->pageIds.size()) {
        for (const char *ext : {".png", ".jpg"}) {
            const QString p = dir + e->pageIds.at(page) + QLatin1String(ext);
            if (QFileInfo::exists(p))
                return p;
        }
    }
    // older stores name thumbnails by page index
    const QString byIndex = dir + QString::number(page) + QStringLiteral(".jpg");
    return QFileInfo::exists(byIndex) ? byIndex : QString();
}

QmlEntryWrapper *LibraryStore::wrapper(const QString &id)
{
    if (id == trashId()) {
        if (!m_wrappers.contains(id)) {
            auto *w = new QmlCollectionWrapper(id, this);
            QQmlEngine::setObjectOwnership(w, QQmlEngine::CppOwnership);
            m_wrappers.insert(id, w);
        }
        return m_wrappers.value(id);
    }
    const EntryData *e = entry(id);
    if (!e)
        return nullptr;
    QmlEntryWrapper *w = m_wrappers.value(id);
    if (!w) {
        if (e->isCollection)
            w = new QmlCollectionWrapper(id, this);
        else
            w = new QmlDocumentWrapper(id, this);
        QQmlEngine::setObjectOwnership(w, QQmlEngine::CppOwnership);
        m_wrappers.insert(id, w);
    }
    return w;
}

bool LibraryStore::write(EntryData &e, bool contentToo, bool touch)
{
    if (touch)
        e.lastModified = nowMs();
    QJsonObject &md = e.metadata;
    md[QStringLiteral("visibleName")] = e.visibleName;
    md[QStringLiteral("parent")] = e.parent;
    md[QStringLiteral("type")] = e.isCollection ? QStringLiteral("CollectionType") : QStringLiteral("DocumentType");
    md[QStringLiteral("pinned")] = e.pinned;
    md[QStringLiteral("deleted")] = e.deleted;
    md[QStringLiteral("lastModified")] = QString::number(e.lastModified);
    md[QStringLiteral("createdTime")] = QString::number(e.createdTime);
    md[QStringLiteral("lastOpened")] = e.lastOpened ? QString::number(e.lastOpened) : QString();
    md[QStringLiteral("lastOpenedPage")] = e.lastOpenedPage;
    md[QStringLiteral("metadatamodified")] = true;
    md[QStringLiteral("modified")] = true;
    md[QStringLiteral("synced")] = false;
    if (!md.contains(QLatin1String("version")))
        md[QStringLiteral("version")] = 0;
    if (e.isNew)
        md[QStringLiteral("new")] = true;
    else
        md.remove(QStringLiteral("new"));

    QJsonArray tags;
    for (const QString &t : e.tags)
        tags.append(QJsonObject{{QStringLiteral("name"), t}, {QStringLiteral("timestamp"), nowMs()}});
    e.content[QStringLiteral("tags")] = tags;
    if (!e.isCollection) {
        e.content[QStringLiteral("coverPageNumber")] = e.coverPageNumber;
        e.content[QStringLiteral("orientation")] = e.orientation;
        QJsonArray pt;
        for (const PageTag &t : e.pageTags)
            pt.append(QJsonObject{{QStringLiteral("pageId"), t.pageId}, {QStringLiteral("name"), t.name},
                                  {QStringLiteral("timestamp"), t.timestamp}});
        e.content[QStringLiteral("pageTags")] = pt;
    }

    m_ignoreWatcherUntil = nowMs() + 1500;
    bool ok = writeJson(filePath(e.id, QStringLiteral(".metadata")), md);
    if (contentToo || !QFileInfo::exists(filePath(e.id, QStringLiteral(".content"))))
        ok = writeJson(filePath(e.id, QStringLiteral(".content")), e.content) && ok;
    if (!ok)
        qCWarning(lcLib) << "failed to write" << e.id;
    return ok;
}

void LibraryStore::notify(const QString &id)
{
    if (auto *w = m_wrappers.value(id))
        w->refresh();
    Q_EMIT entryChanged(id);
    Q_EMIT changed();
}

QString LibraryStore::createCollection(const QString &parentId, const QString &name)
{
    EntryData e;
    e.id = newUuid();
    e.parent = parentId;
    e.isCollection = true;
    e.visibleName = name;
    e.createdTime = nowMs();
    if (!write(e, true))
        return {};
    m_entries.insert(e.id, e);
    Q_EMIT entryAdded(e.id);
    Q_EMIT changed();
    return e.id;
}

QString LibraryStore::createNotebook(const QString &parentId, const QString &name, const QString &id,
                                     const QString &firstPageId)
{
    EntryData e;
    e.id = id.isEmpty() ? newUuid() : id;
    if (m_entries.contains(e.id))
        return {};
    e.parent = parentId;
    e.visibleName = name;
    e.fileType = QStringLiteral("notebook");
    e.createdTime = nowMs();
    e.lastOpened = e.createdTime;
    e.orientation = QStringLiteral("portrait");
    const QString pageId = firstPageId.isEmpty() ? newUuid() : firstPageId;
    e.pageIds = {pageId};
    e.content = QJsonObject{
        {QStringLiteral("fileType"), QStringLiteral("notebook")},
        {QStringLiteral("formatVersion"), 2},
        {QStringLiteral("pageCount"), 1},
        {QStringLiteral("originalPageCount"), -1},
        {QStringLiteral("documentMetadata"), QJsonObject()},
        {QStringLiteral("extraMetadata"), QJsonObject()},
        {QStringLiteral("fontName"), QString()},
        {QStringLiteral("lineHeight"), -1},
        {QStringLiteral("sizeInBytes"), QStringLiteral("0")},
        {QStringLiteral("cPages"), QJsonObject{
            {QStringLiteral("lastOpened"), crdt(pageId)},
            {QStringLiteral("original"), crdt(-1)},
            {QStringLiteral("pages"), QJsonArray{QJsonObject{
                {QStringLiteral("id"), pageId},
                {QStringLiteral("idx"), crdt(idxAfter({}))},
                {QStringLiteral("template"), crdt(QStringLiteral("Blank"))}}}},
            {QStringLiteral("uuids"), QJsonArray()}}},
    };
    QDir().mkpath(filePath(e.id, QString()));
    writeJson(filePath(e.id, QStringLiteral(".local")), QJsonObject{{QStringLiteral("contentFormatVersion"), 2}});
    if (!write(e, true))
        return {};
    m_entries.insert(e.id, e);
    Q_EMIT entryAdded(e.id);
    Q_EMIT changed();
    return e.id;
}

QString LibraryStore::importFile(const QString &path, const QString &parentId)
{
    const QFileInfo fi(path);
    const QString ext = fi.suffix().toLower();
    if (ext != QLatin1String("pdf") && ext != QLatin1String("epub"))
        return {};
    EntryData e;
    e.id = newUuid();
    e.parent = parentId;
    e.visibleName = fi.completeBaseName();
    e.fileType = ext;
    e.createdTime = nowMs();
    e.orientation = QStringLiteral("portrait");
    e.isNew = true;
    m_ignoreWatcherUntil = nowMs() + 5000;
    if (!QFile::copy(path, filePath(e.id, QLatin1Char('.') + ext)))
        return {};
    e.content = QJsonObject{
        {QStringLiteral("fileType"), ext},
        {QStringLiteral("formatVersion"), 2},
        {QStringLiteral("pageCount"), 0},
        {QStringLiteral("originalPageCount"), 0},
        {QStringLiteral("documentMetadata"), QJsonObject()},
        {QStringLiteral("extraMetadata"), QJsonObject()},
        {QStringLiteral("fontName"), QString()},
        {QStringLiteral("lineHeight"), -1},
        {QStringLiteral("cPages"), QJsonObject{{QStringLiteral("pages"), QJsonArray()}}},
    };
    e.sizeInBytes = fi.size();
    QDir().mkpath(filePath(e.id, QString()));
    writeJson(filePath(e.id, QStringLiteral(".local")), QJsonObject{{QStringLiteral("contentFormatVersion"), 2}});
    if (!write(e, true))
        return {};
    m_entries.insert(e.id, e);
    Q_EMIT entryAdded(e.id);
    Q_EMIT changed();
    return e.id;
}

QString LibraryStore::cloneEntry(const QString &id, const QString &parentId)
{
    const EntryData *src = entry(id);
    if (!src)
        return {};
    if (src->isCollection) {
        const QString newId = createCollection(parentId, src->visibleName);
        for (const QString &child : childIds(id))
            cloneEntry(child, newId);
        return newId;
    }
    EntryData e = *src;
    e.id = newUuid();
    e.parent = parentId;
    if (parentId == src->parent)
        e.visibleName = QStringLiteral("%1 copy").arg(src->visibleName);
    e.createdTime = nowMs();
    e.pinned = false;
    m_ignoreWatcherUntil = nowMs() + 5000;
    for (const QString &suffix : {QStringLiteral(".pdf"), QStringLiteral(".epub"), QStringLiteral(".pagedata"),
                                  QStringLiteral(".local")})
        if (QFileInfo::exists(filePath(id, suffix)))
            QFile::copy(filePath(id, suffix), filePath(e.id, suffix));
    for (const QString &dirSuffix : {QString(), QStringLiteral(".thumbnails"), QStringLiteral(".highlights"),
                                     QStringLiteral(".textconversion")}) {
        const QString from = filePath(id, dirSuffix);
        if (!QFileInfo(from).isDir())
            continue;
        const QString to = filePath(e.id, dirSuffix);
        QDir().mkpath(to);
        QDirIterator files(from, QDir::Files, QDirIterator::Subdirectories); // includes page image folders
        while (files.hasNext()) {
            const QString f = files.next();
            const QString target = to + QLatin1Char('/') + QDir(from).relativeFilePath(f);
            QDir().mkpath(QFileInfo(target).absolutePath());
            QFile::copy(f, target);
        }
    }
    if (!write(e, true))
        return {};
    m_entries.insert(e.id, e);
    Q_EMIT entryAdded(e.id);
    Q_EMIT changed();
    return e.id;
}

bool LibraryStore::setParent(const QString &id, const QString &parentId)
{
    auto it = m_entries.find(id);
    if (it == m_entries.end() || it->deleted || id == parentId)
        return false;
    if (it->isCollection && isAncestor(id, parentId)) // no folder into its own subtree
        return false;
    if (it->parent == parentId)
        return true;
    const bool wasTrashed = isInTrash(id);
    it->parent = parentId;
    write(*it, false);
    notify(id);
    const bool trashed = isInTrash(id);
    if (trashed && !wasTrashed)
        Q_EMIT entriesTrashed({id});
    else if (!trashed && wasTrashed)
        Q_EMIT entriesRestored({id});
    return true;
}

bool LibraryStore::markDeleted(const QString &id)
{
    auto it = m_entries.find(id);
    if (it == m_entries.end() || it->deleted)
        return false;
    const QStringList children = childIds(id);
    for (const QString &c : children)
        markDeleted(c);
    it->deleted = true;
    write(*it, false);
    if (auto *w = m_wrappers.value(id))
        w->refresh();
    Q_EMIT entriesDeleted({id});
    Q_EMIT changed();
    return true;
}

#define RM_MUTATE(field, value, content)                                    \
    auto it = m_entries.find(id);                                           \
    if (it == m_entries.end() || it->deleted)                               \
        return false;                                                       \
    if (it->field == (value))                                               \
        return true;                                                        \
    it->field = (value);                                                    \
    write(*it, content);                                                    \
    notify(id);                                                             \
    return true;

bool LibraryStore::setVisibleName(const QString &id, const QString &name) { RM_MUTATE(visibleName, name, false) }
bool LibraryStore::setPinned(const QString &id, bool pinned) { RM_MUTATE(pinned, pinned, false) }
bool LibraryStore::clearIsNew(const QString &id) { RM_MUTATE(isNew, false, false) }
bool LibraryStore::setCoverPageNumber(const QString &id, int page) { RM_MUTATE(coverPageNumber, page, true) }
bool LibraryStore::setOrientation(const QString &id, const QString &o) { RM_MUTATE(orientation, o, true) }
bool LibraryStore::setTags(const QString &id, const QStringList &tags) { RM_MUTATE(tags, tags, true) }
#undef RM_MUTATE

bool LibraryStore::setLastOpenedPage(const QString &id, int page)
{
    auto it = m_entries.find(id);
    if (it == m_entries.end() || it->deleted)
        return false;
    if (it->lastOpenedPage == page)
        return true;
    it->lastOpenedPage = page;
    write(*it, false, false);
    notify(id);
    return true;
}

bool LibraryStore::markOpened(const QString &id)
{
    auto it = m_entries.find(id);
    if (it == m_entries.end() || it->deleted)
        return false;
    it->lastOpened = nowMs();
    it->isNew = false;
    write(*it, false, false);
    notify(id);
    return true;
}

bool LibraryStore::setPageTags(const QString &id, int page, const QStringList &tags)
{
    auto it = m_entries.find(id);
    if (it == m_entries.end() || it->deleted || page < 0 || page >= it->pageIds.size())
        return false;
    const QString pageId = it->pageIds.at(page);
    QList<PageTag> kept;
    for (const PageTag &t : it->pageTags)
        if (t.pageId != pageId)
            kept.append(t);
    for (const QString &name : tags)
        kept.append({pageId, name, nowMs()});
    it->pageTags = kept;
    write(*it, true);
    notify(id);
    return true;
}


bool LibraryStore::touchDocument(const QString &id)
{
    auto it = m_entries.find(id);
    if (it == m_entries.end() || it->deleted)
        return false;
    write(*it, false, true);
    notify(id);
    return true;
}

} // namespace backend
