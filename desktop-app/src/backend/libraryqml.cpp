#include "libraryqml.h"
#include "librarystore.h"
#include "scenerender.h"

#include <QCollator>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJSEngine>
#include <QJsonObject>
#include <QLocale>
#include <QLoggingCategory>
#include <QQmlEngine>
#include <QSet>
#include <QTimer>
#include <QPointer>

#include <algorithm>

Q_DECLARE_LOGGING_CATEGORY(lcLib)

using backend::EntryData;
using backend::LibraryStore;

static LibraryStore *store() { return LibraryStore::instance(); }

QString entryIdString(const QVariant &v)
{
    if (!v.isValid() || v.isNull())
        return {};
    if (auto *o = v.value<QObject *>())
        if (auto *w = qobject_cast<QmlEntryWrapper *>(o))
            return w->id();
    return v.toString();
}

static QString dateText(qint64 ms)
{
    if (ms <= 0)
        return {};
    const QDateTime dt = QDateTime::fromMSecsSinceEpoch(ms);
    const QDate today = QDate::currentDate();
    if (dt.date() == today)
        return QLocale().toString(dt.time(), QLocale::ShortFormat);
    return QLocale().toString(dt.date(), QLocale::ShortFormat);
}

// ---------------------------------------------------------------------------------------------
// QmlEntryWrapper

QmlEntryWrapper::QmlEntryWrapper(const QString &id, QObject *parent) : Entry(parent), m_id(id) {}

const EntryData *QmlEntryWrapper::data() const { return store()->entry(m_id); }

QString QmlEntryWrapper::parentId() const
{
    const EntryData *e = data();
    return e ? e->parent : QString();
}

int QmlEntryWrapper::status() const
{
    return m_exporting ? int(Entry::Ok | Entry::Exporting) : int(Entry::Ok);
}

QString QmlEntryWrapper::lastModifiedText() const { return dateText(lastModified()); }
QString QmlEntryWrapper::createdText() const { return dateText(createdTime()); }

qlonglong QmlEntryWrapper::createdTime() const
{
    const EntryData *e = data();
    return e ? e->createdTime : 0;
}

QString QmlEntryWrapper::source() const
{
    const EntryData *e = data();
    return e ? e->source : QString();
}

qlonglong QmlEntryWrapper::lastModified() const
{
    const EntryData *e = data();
    return e ? e->lastModified : 0;
}

QString QmlEntryWrapper::visibleName() const
{
    if (m_id == LibraryStore::trashId())
        return QCoreApplication::translate("Values", "Trash");
    const EntryData *e = data();
    return e ? e->visibleName : QString();
}

bool QmlEntryWrapper::isPinned() const
{
    const EntryData *e = data();
    return e && e->pinned;
}

bool QmlEntryWrapper::isTrashed() const { return m_id != LibraryStore::trashId() && store()->isInTrash(m_id); }

QStringList QmlEntryWrapper::tags() const
{
    const EntryData *e = data();
    return e ? e->tags : QStringList();
}

bool QmlEntryWrapper::isNew() const
{
    const EntryData *e = data();
    return e && e->isNew;
}

void QmlEntryWrapper::abortExport() { setExporting(false); }

QString QmlEntryWrapper::fullPathName() const
{
    QStringList parts;
    QString cur = m_id;
    for (int guard = 0; guard < 256 && !cur.isEmpty() && cur != LibraryStore::trashId(); ++guard) {
        const EntryData *e = store()->entry(cur);
        if (!e)
            break;
        parts.prepend(e->visibleName);
        cur = e->parent;
    }
    return parts.join(QLatin1Char('/'));
}

QString QmlEntryWrapper::baseFilePath() const { return store()->filePath(m_id, QString()); }

void QmlEntryWrapper::setExporting(bool on, double progress)
{
    m_exporting = on;
    m_exportProgress = progress;
    Q_EMIT exportProgressChanged();
    Q_EMIT statusChanged();
}

void QmlEntryWrapper::refresh()
{
    Q_EMIT parentIdChanged();
    Q_EMIT visibleNameChanged();
    Q_EMIT isPinnedChanged();
    Q_EMIT isTrashedChanged();
    Q_EMIT lastModifiedChanged();
    Q_EMIT lastModifiedTextChanged();
    Q_EMIT createdTimeChanged();
    Q_EMIT createdTextChanged();
    Q_EMIT entryTagsChanged();
    Q_EMIT subtextChanged();
    Q_EMIT isNewChanged(isNew());
    Q_EMIT statusChanged();
}

// ---------------------------------------------------------------------------------------------
// QmlDocumentWrapper

QString QmlDocumentWrapper::subtext() const
{
    const EntryData *e = data();
    if (!e)
        return {};
    const int count = e->pageIds.size();
    if (e->fileType == QLatin1String("epub")) {
        const int pct = count > 0 ? qRound(100.0 * (e->lastOpenedPage + 1) / count) : 0;
        return QCoreApplication::translate("QmlDocumentWrapper", "%1% read").arg(pct);
    }
    if (count <= 0)
        return {};
    return QCoreApplication::translate("QmlDocumentWrapper", "Page %1 of %2")
        .arg(qBound(1, e->lastOpenedPage + 1, count)).arg(count);
}

int QmlDocumentWrapper::pageCount() const
{
    const EntryData *e = data();
    if (!e)
        return 0;
    if (!e->pageIds.isEmpty())
        return e->pageIds.size();
    return e->content.value(QLatin1String("pageCount")).toInt();
}

Document::FileType QmlDocumentWrapper::fileType() const
{
    const EntryData *e = data();
    if (!e)
        return FileType::Undefined;
    if (e->fileType == QLatin1String("pdf"))
        return FileType::Pdf;
    if (e->fileType == QLatin1String("epub"))
        return FileType::Ebook;
    return FileType::Notebook;
}

bool QmlDocumentWrapper::lockedByPassword() const
{
    const EntryData *e = data();
    return e && e->fileType == QLatin1String("pdf")
        && render::PdfCache::instance().locked(LibraryStore::instance()->filePath(e->id, QStringLiteral(".pdf")));
}

int QmlDocumentWrapper::lastOpenedPage() const
{
    const EntryData *e = data();
    return e ? e->lastOpenedPage : 0;
}

qlonglong QmlDocumentWrapper::lastOpened() const
{
    const EntryData *e = data();
    return e ? e->lastOpened : 0;
}

double QmlDocumentWrapper::lineHeight() const
{
    const EntryData *e = data();
    return e ? e->content.value(QLatin1String("lineHeight")).toDouble(-1) : -1;
}

QString QmlDocumentWrapper::fontName() const
{
    const EntryData *e = data();
    return e ? e->content.value(QLatin1String("fontName")).toString() : QString();
}

int QmlDocumentWrapper::coverPageNumber() const
{
    const EntryData *e = data();
    return e ? e->coverPageNumber : -1;
}

Qt::Orientation QmlDocumentWrapper::orientation() const
{
    const EntryData *e = data();
    return e && e->orientation == QLatin1String("landscape") ? Qt::Horizontal : Qt::Vertical;
}

QStringList QmlDocumentWrapper::authors() const
{
    const EntryData *e = data();
    QStringList out;
    if (e)
        for (const QJsonValue &v : e->documentMetadata.value(QLatin1String("authors")).toArray())
            out.append(v.toString());
    return out;
}

QString QmlDocumentWrapper::publisher() const
{
    const EntryData *e = data();
    return e ? e->documentMetadata.value(QLatin1String("publisher")).toString() : QString();
}

QString QmlDocumentWrapper::publicationDate() const
{
    const EntryData *e = data();
    return e ? e->documentMetadata.value(QLatin1String("publicationDate")).toString() : QString();
}

QString QmlDocumentWrapper::language() const
{
    const EntryData *e = data();
    return e ? e->documentMetadata.value(QLatin1String("language")).toString() : QString();
}

qlonglong QmlDocumentWrapper::sizeInBytes() const
{
    const EntryData *e = data();
    return e ? e->sizeInBytes : 0;
}

QList<int> QmlDocumentWrapper::redirectionPageMap() const
{
    // cPages.pages[].redir: index into the original PDF/EPUB page, -1 for inserted note pages
    QList<int> map;
    const EntryData *e = data();
    if (!e)
        return map;
    const QJsonObject cPages = e->content.value(QLatin1String("cPages")).toObject();
    if (cPages.isEmpty()) {
        // legacy content: "redirectionPageMap", or identity for imported files
        const QJsonArray legacy = e->content.value(QLatin1String("redirectionPageMap")).toArray();
        const bool imported = e->fileType != QLatin1String("notebook");
        for (int i = 0; i < e->pageIds.size(); ++i)
            map.append(!legacy.isEmpty() ? (i < legacy.size() ? legacy.at(i).toInt(-1) : -1) : (imported ? i : -1));
        return map;
    }
    QHash<QString, int> redir;
    for (const QJsonValue &v : cPages.value(QLatin1String("pages")).toArray()) {
        const QJsonObject p = v.toObject();
        const QJsonObject r = p.value(QLatin1String("redir")).toObject();
        redir.insert(p.value(QLatin1String("id")).toString(), r.isEmpty() ? -1 : r.value(QLatin1String("value")).toInt(-1));
    }
    for (const QString &id : e->pageIds)
        map.append(redir.value(id, -1));
    return map;
}

QJsonArray QmlDocumentWrapper::pageTags() const
{
    QJsonArray out;
    const EntryData *e = data();
    if (!e)
        return out;
    for (const backend::PageTag &t : e->pageTags)
        out.append(QJsonObject{{QStringLiteral("pageId"), t.pageId}, {QStringLiteral("name"), t.name},
                               {QStringLiteral("timestamp"), double(t.timestamp)},
                               {QStringLiteral("page"), pageForId(t.pageId)}});
    return out;
}

bool QmlDocumentWrapper::isImported() const
{
    const FileType t = fileType();
    return t == FileType::Pdf || t == FileType::Ebook;
}

void QmlDocumentWrapper::updateLastOpened() { store()->markOpened(m_id); }
void QmlDocumentWrapper::markOpened() { store()->markOpened(m_id); }

bool QmlDocumentWrapper::isNotepage(int pageNumber)
{
    const QList<int> map = redirectionPageMap();
    if (pageNumber < 0 || pageNumber >= pageCount())
        return false;
    if (!isImported())
        return true;
    return pageNumber < map.size() && map.at(pageNumber) < 0;
}

QStringList QmlDocumentWrapper::tagLabels(bool includeDocumentTags, const QStringList &selection) const
{
    QSet<QString> set;
    const EntryData *e = data();
    if (!e)
        return {};
    QSet<QString> selectedIds;
    for (const QString &s : selection)
        selectedIds.insert(s);
    for (const backend::PageTag &t : e->pageTags)
        if (selectedIds.isEmpty() || selectedIds.contains(t.pageId))
            set.insert(t.name);
    if (includeDocumentTags)
        for (const QString &t : e->tags)
            set.insert(t);
    QStringList out(set.cbegin(), set.cend());
    out.sort(Qt::CaseInsensitive);
    return out;
}

QStringList QmlDocumentWrapper::tagsForPage(int pageNumber) const
{
    QStringList out;
    const QString pid = idForPage(pageNumber);
    const EntryData *e = data();
    if (!e || pid.isEmpty())
        return out;
    for (const backend::PageTag &t : e->pageTags)
        if (t.pageId == pid)
            out.append(t.name);
    return out;
}

QJSValue QmlDocumentWrapper::scrollPosition(int) const { return QJSValue(0.0); }

bool QmlDocumentWrapper::hasContentsOnPage(int pageNumber) const
{
    const QString pid = idForPage(pageNumber);
    return !pid.isEmpty() && QFileInfo::exists(store()->filePath(m_id, QLatin1Char('/') + pid + QStringLiteral(".rm")));
}

bool QmlDocumentWrapper::hasContentsOnAnyPage() const
{
    const QDir dir(store()->filePath(m_id, QString()));
    return !dir.entryList({QStringLiteral("*.rm")}, QDir::Files).isEmpty();
}

QString QmlDocumentWrapper::templateForPage(int page)
{
    const EntryData *e = data();
    const QString pid = idForPage(page);
    if (!e || pid.isEmpty())
        return {};
    for (const QJsonValue &v : e->content.value(QLatin1String("cPages")).toObject().value(QLatin1String("pages")).toArray()) {
        const QJsonObject p = v.toObject();
        if (p.value(QLatin1String("id")).toString() == pid)
            return p.value(QLatin1String("template")).toObject().value(QLatin1String("value")).toString();
    }
    return {};
}

QString QmlDocumentWrapper::idForPage(int page) const
{
    const EntryData *e = data();
    return e && page >= 0 && page < e->pageIds.size() ? e->pageIds.at(page) : QString();
}

int QmlDocumentWrapper::pageForId(const QString &id) const
{
    const EntryData *e = data();
    return e ? int(e->pageIds.indexOf(id)) : -1;
}

bool QmlDocumentWrapper::isQuickSheet() const
{
    const EntryData *e = data();
    return e && e->visibleName == QLatin1String("Quick sheets") && e->parent.isEmpty();
}

void QmlDocumentWrapper::refresh()
{
    QmlEntryWrapper::refresh();
    const int count = pageCount();
    if (count != m_lastPageCount) {
        Q_EMIT pageCountChanged(count, m_lastPageCount);
        m_lastPageCount = count;
    }
    Q_EMIT lastOpenedPageChanged(lastOpenedPage());
    Q_EMIT lastOpenedChanged();
    Q_EMIT coverPageNumberChanged(coverPageNumber());
    Q_EMIT orientationChanged();
    Q_EMIT pageTagsChanged();
    Q_EMIT sizeInBytesChanged();
    Q_EMIT documentMetadataChanged();
    Q_EMIT thumbnailChanged();
}

// ---------------------------------------------------------------------------------------------
// QmlCollectionWrapper

QmlCollectionWrapper::QmlCollectionWrapper(const QString &id, QObject *parent) : Collection(id, parent)
{
    connect(store(), &LibraryStore::changed, this, &QmlCollectionWrapper::childrenChanged);
}

QStringList QmlCollectionWrapper::childIds() const { return store()->childIds(m_id); }

QString QmlCollectionWrapper::subtext() const
{
    const int n = size();
    return n == 1 ? QCoreApplication::translate("ContentEntriesBase", "1 item")
                  : QCoreApplication::translate("ContentEntriesBase", "%1 items").arg(n);
}

// ---------------------------------------------------------------------------------------------
// LibraryFacade

namespace xofm::libs::library::qml {

LibraryFacade::LibraryFacade(QObject *parent) : QObject(parent)
{
    auto *s = store();
    connect(s, &LibraryStore::changed, this, &LibraryFacade::changed);
    connect(s, &LibraryStore::readyChanged, this, &LibraryFacade::readyChanged);
    connect(s, &LibraryStore::entryAdded, this, &LibraryFacade::entryAdded);
    connect(s, &LibraryStore::entryChanged, this, &LibraryFacade::statusChanged);
    connect(s, &LibraryStore::entriesDeleted, this, &LibraryFacade::entriesDeleted);
    connect(s, &LibraryStore::entriesTrashed, this, &LibraryFacade::entriesTrashed);
    connect(s, &LibraryStore::entriesRestored, this, &LibraryFacade::entriesRestored);
}

bool LibraryFacade::isReady() const { return store()->isReady(); }
QString LibraryFacade::trashId() const { return LibraryStore::trashId(); }

QmlEntryWrapper *LibraryFacade::entryForId(const QVariant &id) const
{
    const QString s = entryIdString(id);
    if (s.isEmpty())
        return nullptr;
    return store()->wrapper(s);
}

QString LibraryFacade::parentIdForId(const QVariant &id) const
{
    const EntryData *e = store()->entry(entryIdString(id));
    return e ? e->parent : QString();
}

QStringList LibraryFacade::tagLabels(bool includeEntryTags) const
{
    QSet<QString> set;
    for (const EntryData *e : store()->entries()) {
        if (store()->isInTrash(e->id))
            continue;
        for (const backend::PageTag &t : e->pageTags)
            set.insert(t.name);
        if (includeEntryTags)
            for (const QString &t : e->tags)
                set.insert(t);
    }
    QStringList out(set.cbegin(), set.cend());
    out.sort(Qt::CaseInsensitive);
    return out;
}

QJsonArray LibraryFacade::taggedPages() const
{
    // one item per tagged page: {documentId, page, pageId, tags, timestamp, isPage}
    QJsonArray out;
    for (const EntryData *e : store()->entries()) {
        if (e->isCollection || store()->isInTrash(e->id))
            continue;
        QHash<QString, QPair<QStringList, qint64>> byPage;
        for (const backend::PageTag &t : e->pageTags) {
            auto &p = byPage[t.pageId];
            p.first.append(t.name);
            p.second = qMax(p.second, t.timestamp);
        }
        for (auto it = byPage.cbegin(); it != byPage.cend(); ++it) {
            const int page = int(e->pageIds.indexOf(it.key()));
            if (page < 0)
                continue;
            out.append(QJsonObject{{QStringLiteral("documentId"), e->id}, {QStringLiteral("page"), page},
                                   {QStringLiteral("pageId"), it.key()},
                                   {QStringLiteral("tags"), QJsonArray::fromStringList(it->first)},
                                   {QStringLiteral("timestamp"), double(it->second)},
                                   {QStringLiteral("isPage"), true}});
        }
    }
    return out;
}

QString LibraryFacade::uniqueVisibleName(const QString &visibleName) const
{
    QSet<QString> names;
    for (const EntryData *e : store()->entries())
        names.insert(e->visibleName);
    if (!names.contains(visibleName))
        return visibleName;
    for (int i = 1;; ++i) {
        const QString candidate = QStringLiteral("%1 %2").arg(visibleName).arg(i);
        if (!names.contains(candidate))
            return candidate;
    }
}

QVariant LibraryFacade::entityIdForEntry(QObject *entryWrapper) const
{
    auto *w = qobject_cast<QmlEntryWrapper *>(entryWrapper);
    return w ? QVariant(w->id()) : QVariant();
}

} // namespace xofm::libs::library::qml

// ---------------------------------------------------------------------------------------------
// LibraryView

LibraryView::LibraryView(QObject *parent) : QObject(parent)
{
    m_updateTimer.setSingleShot(true);
    m_updateTimer.setInterval(0);
    connect(&m_updateTimer, &QTimer::timeout, this, &LibraryView::updateNow);
    connect(store(), &LibraryStore::changed, this, &LibraryView::onStoreChanged);
}

void LibraryView::onStoreChanged()
{
    updateRoot();
    scheduleUpdateEntries();
}

void LibraryView::setLibrary(xofm::libs::library::qml::LibraryFacade *library)
{
    if (m_library == library)
        return;
    m_library = library;
    Q_EMIT libraryChanged();
    scheduleUpdateEntries();
}

void LibraryView::setFilter(int filter)
{
    if (m_filter == filter)
        return;
    m_filter = filter;
    Q_EMIT filterChanged();
    scheduleUpdateEntries();
}

void LibraryView::setSortOrder(int sortOrder)
{
    if (m_sortOrder == sortOrder)
        return;
    m_sortOrder = sortOrder;
    Q_EMIT sortOrderChanged();
    scheduleUpdateEntries();
}

QObject *LibraryView::currentDirectory() const
{
    if (m_currentDirectoryId.isEmpty())
        return nullptr;
    return store()->wrapper(m_currentDirectoryId);
}

void LibraryView::setUpdateInterval(int ms)
{
    if (m_updateTimer.interval() == ms)
        return;
    m_updateTimer.setInterval(ms);
    Q_EMIT updateIntervalChanged();
}

void LibraryView::setIgnoreParent(bool on)
{
    if (m_ignoreParent == on)
        return;
    m_ignoreParent = on;
    Q_EMIT ignoreParentChanged();
    scheduleUpdateEntries();
}

void LibraryView::setCurrentDirectoryId(const QString &id)
{
    if (m_currentDirectoryId == id)
        return;
    m_currentDirectoryId = id;
    updateRoot();
    Q_EMIT currentDirectoryChanged();
    scheduleUpdateEntries();
}

void LibraryView::setFilterTags(const QStringList &tags)
{
    if (m_filterTags == tags)
        return;
    m_filterTags = tags;
    Q_EMIT filterTagsChanged(tags);
    scheduleUpdateEntries();
}

void LibraryView::updateRoot()
{
    const QString root = store()->topLevelOf(m_currentDirectoryId);
    if (root != m_rootDirectoryId) {
        m_rootDirectoryId = root;
        Q_EMIT rootDirectoryChanged();
    }
}

void LibraryView::scheduleUpdateEntries()
{
    m_dirty = true;
    m_updateTimer.start();
}

QStringList LibraryView::entryIds()
{
    // never emits from here: the list changes via the (debounced) timer, as bindings expect
    if (m_dirty && !m_updateTimer.isActive() && m_entryIds.isEmpty() && m_library)
        m_entryIds = compute();
    return m_entryIds;
}

void LibraryView::updateNow()
{
    m_updateTimer.stop();
    m_dirty = false;
    QStringList ids = m_library ? compute() : QStringList();
    if (ids != m_entryIds) {
        m_entryIds = ids;
        Q_EMIT entryIdsChanged();
    }
}

bool LibraryView::accepts(const EntryData &e) const
{
    const int f = m_filter;
    if (f == None)
        return false;
    // type bits
    bool typeOk = false;
    if (e.isCollection)
        typeOk = f & Collections;
    else if (e.fileType == QLatin1String("pdf"))
        typeOk = f & PDFs;
    else if (e.fileType == QLatin1String("epub"))
        typeOk = f & Ebooks;
    else
        typeOk = f & NativeDocuments;
    if (!typeOk)
        return false;
    if ((f & Pinned) && !e.pinned)
        return false;
    if (f & Tags) {
        QSet<QString> have(e.tags.cbegin(), e.tags.cend());
        if (have.isEmpty())
            return false;
        for (const QString &t : m_filterTags)
            if (!have.contains(t))
                return false;
    }
    const bool trashed = store()->isInTrash(e.id);
    if (m_ignoreParent)
        return !trashed;
    return e.parent == m_currentDirectoryId;
}

QStringList LibraryView::compute() const
{
    QStringList ids;
    for (const EntryData *e : store()->entries())
        if (accepts(*e))
            ids.append(e->id);
    sortIds(ids);
    return ids;
}

void LibraryView::sortIds(QStringList &ids) const
{
    QCollator collator;
    collator.setNumericMode(true);
    collator.setCaseSensitivity(Qt::CaseInsensitive);
    auto *s = store();
    auto name = [s](const QString &id) { return s->entry(id)->visibleName; };
    std::stable_sort(ids.begin(), ids.end(), [&](const QString &a, const QString &b) {
        const EntryData *ea = s->entry(a), *eb = s->entry(b);
        switch (SortOrder(m_sortOrder)) {
        case SortOrder::Alphabetically:
            return collator.compare(name(a), name(b)) < 0;
        case SortOrder::RecentlyOpenedDate:
            return ea->lastOpened > eb->lastOpened;
        case SortOrder::DateCreated:
            return ea->createdTime > eb->createdTime;
        case SortOrder::FileSize:
            return ea->sizeInBytes > eb->sizeInBytes;
        case SortOrder::Size:
            return ea->pageIds.size() > eb->pageIds.size();
        case SortOrder::LastModifiedDate:
        default:
            return ea->lastModified > eb->lastModified;
        }
    });
}

QJsonArray LibraryView::entryIdsWithExtraInfo() const
{
    QJsonArray out;
    for (const QString &id : m_entryIds.isEmpty() && m_dirty ? compute() : m_entryIds) {
        const EntryData *e = store()->entry(id);
        if (!e)
            continue;
        out.append(QJsonObject{{QStringLiteral("documentId"), id},
                               {QStringLiteral("tags"), QJsonArray::fromStringList(e->tags)},
                               {QStringLiteral("timestamp"), double(e->lastModified)},
                               {QStringLiteral("isPage"), false}});
    }
    return out;
}

// ---------------------------------------------------------------------------------------------
// LibraryNavigator

LibraryNavigator::LibraryNavigator(QObject *parent) : LibraryView(parent)
{
    connect(this, &LibraryView::currentDirectoryChanged, this, &LibraryNavigator::updatePath);
    connect(store(), &LibraryStore::changed, this, &LibraryNavigator::updatePath);
    updatePath();
}

void LibraryNavigator::updatePath()
{
    // [root, ..., current]; root is "" (My files) or "trash"
    QStringList path;
    QString cur = m_currentDirectoryId;
    for (int guard = 0; guard < 256; ++guard) {
        if (cur.isEmpty() || cur == LibraryStore::trashId())
            break;
        const EntryData *e = store()->entry(cur);
        if (!e) {
            // the directory vanished (deleted, or a sync removed it): fall back to its root
            path.clear();
            break;
        }
        path.prepend(cur);
        cur = e->parent;
    }
    path.prepend(store()->topLevelOf(m_currentDirectoryId));
    if (path != m_pathIds) {
        m_pathIds = path;
        Q_EMIT pathChanged();
    }
}

QStringList LibraryNavigator::pathNames() const
{
    QStringList names;
    for (const QString &id : m_pathIds) {
        if (id.isEmpty())
            names.append(QCoreApplication::translate("Values", "My files"));
        else if (id == LibraryStore::trashId())
            names.append(QCoreApplication::translate("Values", "Trash"));
        else if (const EntryData *e = store()->entry(id))
            names.append(e->visibleName);
        else
            names.append(QString());
    }
    return names;
}

void LibraryNavigator::navigateUp()
{
    if (m_pathIds.size() > 1)
        setCurrentDirectoryId(m_pathIds.at(m_pathIds.size() - 2));
}

void LibraryNavigator::navigateTo(const QString &id) { setCurrentDirectoryId(id); }

void LibraryNavigator::setIsMoving(bool isMoving)
{
    if (m_isMoving == isMoving)
        return;
    m_isMoving = isMoving;
    Q_EMIT isMovingChanged();
}

// ---------------------------------------------------------------------------------------------
// LibrarySearch

void LibrarySearch::setSearchTerm(const QString &term)
{
    if (m_term == term)
        return;
    m_term = term;
    Q_EMIT searchTermChanged();
    scheduleUpdateEntries();
}

void LibrarySearch::setShowRecentsIfTermEmpty(bool on)
{
    if (m_showRecents == on)
        return;
    m_showRecents = on;
    Q_EMIT showRecentsIfTermEmptyChanged(on);
    scheduleUpdateEntries();
}

void LibrarySearch::setMaximumResults(int max)
{
    if (m_max == max)
        return;
    m_max = max;
    Q_EMIT maximumResultsChanged(max);
    scheduleUpdateEntries();
}

bool LibrarySearch::accepts(const EntryData &e) const
{
    const int f = m_filter;
    if (f == None)
        return false;
    bool typeOk = e.isCollection ? (f & Collections)
                  : e.fileType == QLatin1String("pdf") ? (f & PDFs)
                  : e.fileType == QLatin1String("epub") ? (f & Ebooks) : (f & NativeDocuments);
    if (!typeOk || ((f & Pinned) && !e.pinned))
        return false;
    // search the whole subtree of the current directory ("" = My files without trash, "trash" = trash)
    const QString top = store()->topLevelOf(e.id);
    if (m_currentDirectoryId.isEmpty() || m_currentDirectoryId == LibraryStore::trashId()) {
        if (top != m_currentDirectoryId)
            return false;
    } else if (!store()->isAncestor(m_currentDirectoryId, e.id)) {
        return false;
    }
    if (m_term.isEmpty())
        return m_showRecents && !e.isCollection;
    return e.visibleName.contains(m_term, Qt::CaseInsensitive);
}

QStringList LibrarySearch::compute() const
{
    QStringList ids;
    for (const EntryData *e : store()->entries())
        if (accepts(*e))
            ids.append(e->id);
    if (m_term.isEmpty() && m_showRecents) {
        auto *s = store();
        std::stable_sort(ids.begin(), ids.end(), [s](const QString &a, const QString &b) {
            return s->entry(a)->lastOpened > s->entry(b)->lastOpened;
        });
    } else {
        sortIds(ids);
    }
    if (m_max >= 0 && ids.size() > m_max)
        ids = ids.mid(0, m_max);
    return ids;
}

// ---------------------------------------------------------------------------------------------
// DocumentSelection

namespace xofm::libs::library {

DocumentSelection::DocumentSelection(QObject *parent) : QObject(parent)
{
    connect(store(), &LibraryStore::entriesDeleted, this, &DocumentSelection::updateSelection);
}

bool DocumentSelection::isSelected(const QVariant &id) const { return m_ids.contains(entryIdString(id)); }

bool DocumentSelection::includesExporting() const
{
    for (const QString &id : m_ids)
        if (auto *w = store()->wrapper(id); w && w->isExporting())
            return true;
    return false;
}

bool DocumentSelection::includesFolders() const
{
    for (const QString &id : m_ids)
        if (const EntryData *e = store()->entry(id); e && e->isCollection)
            return true;
    return false;
}

bool DocumentSelection::includesOnlyPinned() const
{
    if (m_ids.isEmpty())
        return false;
    for (const QString &id : m_ids)
        if (const EntryData *e = store()->entry(id); !e || !e->pinned)
            return false;
    return true;
}

bool DocumentSelection::includesDocuments() const
{
    for (const QString &id : m_ids)
        if (const EntryData *e = store()->entry(id); e && !e->isCollection)
            return true;
    return false;
}

void DocumentSelection::shareSelected(const QString &email, const QString &format)
{
    Q_EMIT requestShareSelected(m_ids, email, format);
}

void DocumentSelection::add(const QVariant &idOrIds)
{
    bool changed = false;
    QStringList list;
    if (idOrIds.canConvert<QVariantList>() && idOrIds.typeId() != QMetaType::QString) {
        for (const QVariant &v : idOrIds.toList())
            list.append(entryIdString(v));
    } else {
        list.append(entryIdString(idOrIds));
    }
    for (const QString &id : list)
        if (!id.isEmpty() && !m_ids.contains(id)) {
            m_ids.append(id);
            changed = true;
        }
    if (changed)
        Q_EMIT selectionChanged();
}

void DocumentSelection::replace(const QStringList &ids)
{
    QStringList clean;
    for (const QString &id : ids)
        if (!id.isEmpty() && !clean.contains(id))
            clean.append(id);
    if (clean == m_ids)
        return;
    m_ids = clean;
    Q_EMIT selectionChanged();
}

void DocumentSelection::remove(const QVariant &id)
{
    if (m_ids.removeAll(entryIdString(id)))
        Q_EMIT selectionChanged();
}

void DocumentSelection::toggle(const QVariant &id)
{
    const QString s = entryIdString(id);
    if (!m_ids.removeAll(s))
        m_ids.append(s);
    Q_EMIT selectionChanged();
}

void DocumentSelection::clear()
{
    if (m_ids.isEmpty())
        return;
    m_ids.clear();
    Q_EMIT selectionChanged();
}

void DocumentSelection::reset()
{
    m_ids.clear();
    m_stack.clear();
    Q_EMIT selectionChanged();
}

void DocumentSelection::push()
{
    m_stack.append(m_ids);
    m_ids.clear();
    Q_EMIT selectionChanged();
}

void DocumentSelection::pop()
{
    if (m_stack.isEmpty())
        return;
    m_ids = m_stack.takeLast();
    updateSelection();
    Q_EMIT selectionChanged();
}

void DocumentSelection::updateSelection()
{
    QStringList live;
    for (const QString &id : m_ids)
        if (store()->entry(id))
            live.append(id);
    if (live != m_ids) {
        m_ids = live;
        Q_EMIT selectionChanged();
    }
}

// ---------------------------------------------------------------------------------------------
// LibraryController

LibraryController::LibraryController(QObject *parent) : ::TaskTracker(parent) {}

QString LibraryController::createDocument(const QVariant &currentDirectoryId, const QString &visibleName,
                                          const QVariant &uuid, const QString &uuid_page)
{
    QString dir = entryIdString(currentDirectoryId);
    if (dir == LibraryStore::trashId())
        dir.clear();
    return store()->createNotebook(dir, visibleName, entryIdString(uuid), uuid_page);
}

QString LibraryController::createDocumentFromExisting(const QVariant &currentDirectoryId, const QString &visibleName,
                                                      const QVariant &sourceId, const QList<int> &pages,
                                                      const QJSValue &callback)
{
    // New notebook made of copies of the selected pages ("Move/copy to new notebook").
    const QString id = createDocument(currentDirectoryId, visibleName);
    const QString src = entryIdString(sourceId);
    if (!id.isEmpty() && !src.isEmpty() && !pages.isEmpty()) {
        if (!store()->copyPages(src, pages, id, -1).isEmpty())
            store()->deletePages(id, {0}); // the blank first page createDocument made
    }
    if (callback.isCallable())
        QJSValue(callback).call({QJSValue(id)});
    return id;
}

QString LibraryController::createCollection(const QVariant &parentId, const QString &visibleName)
{
    QString dir = entryIdString(parentId);
    if (dir == LibraryStore::trashId())
        dir.clear();
    return store()->createCollection(dir, visibleName);
}

QmlDocumentWrapper *LibraryController::quickSheets()
{
    // The quick sheets notebook lives at the root, named "Quick sheets"; created on first use.
    const QString name = QStringLiteral("Quick sheets");
    for (const EntryData *e : store()->entries())
        if (!e->isCollection && e->parent.isEmpty() && e->visibleName == name)
            return qobject_cast<QmlDocumentWrapper *>(store()->wrapper(e->id));
    const QString id = store()->createNotebook(QString(), name);
    return qobject_cast<QmlDocumentWrapper *>(store()->wrapper(id));
}

QString LibraryController::cloneEntry(const QVariant &docId, const QVariant &collectionId, bool clean)
{
    Q_UNUSED(clean)
    QString target = entryIdString(collectionId);
    if (target == LibraryStore::trashId())
        target.clear();
    return store()->cloneEntry(entryIdString(docId), target);
}

bool LibraryController::moveEntries(const QStringList &ids, const QVariant &collectionId)
{
    const QString target = entryIdString(collectionId);
    bool ok = true;
    for (const QString &id : ids) {
        ok = store()->setParent(id, target) && ok;
        Q_EMIT entryMoved(id);
    }
    return ok;
}

bool LibraryController::moveEntriesToTrash(const QStringList &ids)
{
    bool ok = true;
    for (const QString &id : ids)
        ok = store()->setParent(id, LibraryStore::trashId()) && ok;
    return ok;
}

bool LibraryController::restoreEntriesFromTrash(const QStringList &ids)
{
    bool ok = true;
    for (const QString &id : ids)
        ok = store()->setParent(id, QString()) && ok;
    return ok;
}

bool LibraryController::deleteEntries(const QStringList &ids)
{
    bool ok = true;
    for (const QString &id : ids)
        ok = store()->markDeleted(id) && ok;
    return ok;
}

int LibraryController::deleteAllEntriesFromTrash()
{
    const QStringList ids = store()->childIds(LibraryStore::trashId());
    for (const QString &id : ids)
        store()->markDeleted(id);
    return int(ids.size());
}

bool LibraryController::setLastOpenedPage(const QVariant &docId, int page)
{
    return store()->setLastOpenedPage(entryIdString(docId), page);
}

bool LibraryController::setOrientation(const QVariant &docId, int orientation)
{
    return store()->setOrientation(entryIdString(docId), orientation == Qt::Horizontal ? QStringLiteral("landscape")
                                                                                        : QStringLiteral("portrait"));
}

bool LibraryController::setCoverPageNumber(const QVariant &docId, int coverPageNumber)
{
    return store()->setCoverPageNumber(entryIdString(docId), coverPageNumber);
}

bool LibraryController::unlockWithPassword(const QVariant &docId, const QString &password)
{
    const QString id = entryIdString(docId);
    auto *doc = qobject_cast<QmlDocumentWrapper *>(store()->wrapper(id));
    const QString path = store()->filePath(id, QStringLiteral(".pdf"));
    if (!doc)
        return false;
    if (!render::PdfCache::instance().unlock(path, password)) {
        Q_EMIT doc->invalidPassword();
        return false;
    }
    // an encrypted file has no page map yet: its page count was unreadable at import
    const EntryData *e = store()->entry(id);
    if (e && e->pageIds.isEmpty())
        store()->initSourcePages(id, render::PdfCache::instance().pageCount(path));
    Q_EMIT doc->lockedByPasswordChanged(false);
    Q_EMIT doc->loadingSucceeded();
    return true;
}

bool LibraryController::setVisibleName(const QVariant &entryId, const QString &name)
{
    const QString trimmed = name.trimmed();
    return !trimmed.isEmpty() && store()->setVisibleName(entryIdString(entryId), trimmed);
}

bool LibraryController::setPinned(const QVariant &entryId, bool pinned)
{
    return store()->setPinned(entryIdString(entryId), pinned);
}

bool LibraryController::togglePinned(const QStringList &ids)
{
    bool allPinned = !ids.isEmpty();
    for (const QString &id : ids)
        if (const EntryData *e = store()->entry(id); e && !e->pinned)
            allPinned = false;
    bool ok = true;
    for (const QString &id : ids)
        ok = store()->setPinned(id, !allPinned) && ok;
    return ok;
}

bool LibraryController::clearIsNew(const QVariant &entryId) { return store()->clearIsNew(entryIdString(entryId)); }

// tags: the new full set; keepTags: tags that were partially selected (kept only where present)
static QStringList mergeTags(const QStringList &current, const QStringList &tags, const QStringList &keepTags)
{
    QStringList out = tags;
    for (const QString &t : current)
        if (keepTags.contains(t) && !out.contains(t))
            out.append(t);
    return out;
}

bool LibraryController::setEntryTags(const QVariant &id, const QStringList &tags, const QStringList &keepTags)
{
    const QString s = entryIdString(id);
    const EntryData *e = store()->entry(s);
    return e && store()->setTags(s, mergeTags(e->tags, tags, keepTags));
}

bool LibraryController::setPageTags(const QVariant &id, const QList<int> &pages, const QStringList &tags,
                                    const QStringList &keepTags)
{
    const QString s = entryIdString(id);
    bool ok = true;
    for (int page : pages)
        ok = store()->setPageTags(s, page, mergeTags(tagsForPage(s, page), tags, keepTags)) && ok;
    return ok;
}

QStringList LibraryController::tagsForPage(const QVariant &id, int pageNumber)
{
    auto *w = qobject_cast<QmlDocumentWrapper *>(store()->wrapper(entryIdString(id)));
    return w ? w->tagsForPage(pageNumber) : QStringList();
}

// ---------------------------------------------------------------------------------------------
// DocumentImporter

DocumentImporter::DocumentImporter(QObject *parent) : QObject(parent) {}

bool DocumentImporter::isSupportedFormat(const QUrl &url) const
{
    const QString suffix = QFileInfo(url.isLocalFile() ? url.toLocalFile() : url.path()).suffix().toLower();
    return suffix == QLatin1String("pdf") || suffix == QLatin1String("epub");
}

bool DocumentImporter::containsValidDocument(const QObject *dragEvent)
{
    if (!dragEvent)
        return false;
    const QVariant urls = dragEvent->property("urls");
    for (const QVariant &u : urls.toList())
        if (isSupportedFormat(u.toUrl()))
            return true;
    return false;
}

bool DocumentImporter::importFromUrls(const QList<QUrl> &urls, const QVariant &parentId)
{
    QString parent = entryIdString(parentId);
    if (parent == LibraryStore::trashId())
        parent.clear();
    bool any = false;
    for (const QUrl &u : urls) {
        if (!isSupportedFormat(u)) {
            Q_EMIT failed(u);
            continue;
        }
        m_queue.append({u, parent});
        any = true;
    }
    if (any)
        QTimer::singleShot(0, this, &DocumentImporter::checkQueue);
    return any;
}

void DocumentImporter::checkQueue()
{
    if (m_queue.isEmpty())
        return;
    const auto [url, parent] = m_queue.takeFirst();
    const QString path = url.toLocalFile();
    Q_EMIT started(QFileInfo(path).completeBaseName(), url);
    const QString id = store()->importFile(path, parent);
    if (!id.isEmpty()) {
        // page map: one page per page of the source file (the original reads it in the document worker)
        int count = 0;
        if (path.endsWith(QLatin1String(".pdf"), Qt::CaseInsensitive))
            count = render::PdfCache::instance().pageCount(store()->filePath(id, QStringLiteral(".pdf")));
        else
            count = render::EpubCache::instance().pageCount(store()->filePath(id, QStringLiteral(".epub")),
                                                            QSizeF(render::kPaperWidth, render::kPaperHeight));
        store()->initSourcePages(id, count);
        render::ensureThumbnail(id, 0);
    }
    if (id.isEmpty()) {
        qCWarning(lcLib) << "import failed" << path;
        Q_EMIT failed(url);
    } else {
        Q_EMIT imported(QVariant(id), QVariant(parent), url);
        // LibraryFacade::entryImported drives the "imported" toast and the selection in the QML
        for (QObject *o : QCoreApplication::instance()->children())
            if (auto *f = qobject_cast<xofm::libs::library::qml::LibraryFacade *>(o))
                Q_EMIT f->entryImported(QFileInfo(path).completeBaseName(), id);
    }
    Q_EMIT finished(url);
    if (!m_queue.isEmpty())
        QTimer::singleShot(0, this, &DocumentImporter::checkQueue);
}

} // namespace xofm::libs::library

// ---------------------------------------------------------------------------------------------
// ThumbnailProvider

ThumbnailProvider::ThumbnailProvider(QObject *parent) : QObject(parent)
{
    connect(store(), &LibraryStore::changed, this, [this] { update(true); });
}

void ThumbnailProvider::setDocument(QObject *doc)
{
    if (m_document == doc)
        return;
    m_document = doc;
    Q_EMIT documentChanged();
    update();
}

void ThumbnailProvider::setPage(int page)
{
    if (m_page == page)
        return;
    m_page = page;
    Q_EMIT pageChanged();
    update();
}

void ThumbnailProvider::setMonochrome(bool on)
{
    if (m_monochrome == on)
        return;
    m_monochrome = on;
    Q_EMIT monochromeChanged();
}

namespace {
// Thumbnails that do not exist yet are rendered one per event-loop turn, so a page grid stays responsive.
class ThumbnailQueue : public QObject
{
public:
    static ThumbnailQueue *instance()
    {
        static ThumbnailQueue *q = new ThumbnailQueue(QCoreApplication::instance());
        return q;
    }
    void request(const QString &docId, int page, ThumbnailProvider *who)
    {
        const QString key = docId + QLatin1Char('/') + QString::number(page);
        m_waiting[key].append(who);
        if (!m_order.contains(key))
            m_order.append(key);
        if (!m_timer.isActive())
            m_timer.start();
    }

private:
    explicit ThumbnailQueue(QObject *parent) : QObject(parent)
    {
        m_timer.setInterval(0);
        connect(&m_timer, &QTimer::timeout, this, [this] {
            if (m_order.isEmpty()) {
                m_timer.stop();
                return;
            }
            const QString key = m_order.takeFirst();
            const qsizetype slash = key.lastIndexOf(QLatin1Char('/'));
            render::ensureThumbnail(key.left(slash), key.mid(slash + 1).toInt());
            for (const QPointer<ThumbnailProvider> &p : m_waiting.take(key))
                if (p)
                    p->refresh();
        });
    }
    QTimer m_timer;
    QStringList m_order;
    QHash<QString, QList<QPointer<ThumbnailProvider>>> m_waiting;
};
} // namespace

void ThumbnailProvider::refresh() { update(false); }

void ThumbnailProvider::update() { update(true); }

void ThumbnailProvider::update(bool allowGenerate)
{
    QString src;
    if (auto *w = qobject_cast<QmlEntryWrapper *>(m_document.data())) {
        const int page = m_page < 0 ? 0 : m_page;
        const QString path = store()->thumbnailPath(w->id(), page);
        if (!path.isEmpty()) {
            // the modification time in the query makes Image reload a regenerated file
            QUrl url = QUrl::fromLocalFile(path);
            url.setQuery(QStringLiteral("v=%1").arg(QFileInfo(path).lastModified().toMSecsSinceEpoch()));
            src = url.toString();
        } else if (allowGenerate && w->type() == Entry::Type::Document) {
            ThumbnailQueue::instance()->request(w->id(), page, this);
        }
    }
    if (src != m_source) {
        m_source = src;
        Q_EMIT sourceChanged();
    }
}
