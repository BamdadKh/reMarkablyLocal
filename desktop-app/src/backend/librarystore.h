// Local document store in the xochitl on-disk format, shared by every library class.
//
// Layout of the store directory (same as the tablet and the official desktop app):
//   <uuid>.metadata    JSON: visibleName, parent, type (DocumentType/CollectionType), pinned, deleted, ...
//   <uuid>.content     JSON: fileType, pageCount, cPages (page ids + order), coverPageNumber, tags, pageTags
//   <uuid>.pdf/.epub   the imported file
//   <uuid>/            per-page .rm files
//   <uuid>.thumbnails/ <pageId>.png
//   <uuid>.local       {"contentFormatVersion": 2}
// Trash is the parent id "trash"; the root is "". Permanently deleted entries get "deleted": true
// (what xochitl does until sync purges them) and disappear from the library.
#pragma once

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QStringList>
#include <QTimer>

#include <functional>

class QFileSystemWatcher;
class QmlEntryWrapper;

namespace backend {

struct PageTag {
    QString pageId;
    QString name;
    qint64 timestamp = 0;
};

struct EntryData {
    QString id;
    QString parent;
    bool isCollection = false;
    QString fileType;        // "notebook", "pdf", "epub"
    QString visibleName;
    qint64 lastModified = 0; // ms since epoch
    qint64 createdTime = 0;
    qint64 lastOpened = 0;
    int lastOpenedPage = 0;
    int coverPageNumber = -1;
    bool pinned = false;
    bool deleted = false;
    bool isNew = false;
    QString orientation;     // "portrait" / "landscape"
    QStringList pageIds;     // in display order
    QStringList tags;
    QList<PageTag> pageTags;
    QJsonObject documentMetadata;
    QString source;
    qint64 sizeInBytes = 0;
    QJsonObject metadata;    // raw files, patched and written back on change
    QJsonObject content;
};

// Page ids of a .content file, in display order.
QStringList pageIdsOf(const QJsonObject &content);

class LibraryStore : public QObject
{
    Q_OBJECT
public:
    static LibraryStore *instance();
    static QString trashId() { return QStringLiteral("trash"); }

    QString root() const { return m_root; }
    bool isReady() const { return m_ready; }

    const EntryData *entry(const QString &id) const;          // null for unknown or deleted ids
    QList<const EntryData *> entries() const;                 // every live (not deleted) entry
    QStringList childIds(const QString &parentId) const;
    bool isInTrash(const QString &id) const;                  // id or one of its ancestors is "trash"
    bool isAncestor(const QString &ancestor, const QString &id) const;
    QString topLevelOf(const QString &id) const;              // "trash" or ""

    QmlEntryWrapper *wrapper(const QString &id);              // cached QML object (null for unknown)
    QString thumbnailPath(const QString &id, int page) const; // "" if none exists
    QString filePath(const QString &id, const QString &suffix) const;

    // mutations (write the .metadata/.content back to disk)
    QString createCollection(const QString &parentId, const QString &name);
    QString createNotebook(const QString &parentId, const QString &name, const QString &id = {},
                           const QString &firstPageId = {});
    QString importFile(const QString &path, const QString &parentId);
    QString cloneEntry(const QString &id, const QString &parentId);
    bool setParent(const QString &id, const QString &parentId);
    bool markDeleted(const QString &id);
    bool setVisibleName(const QString &id, const QString &name);
    bool setPinned(const QString &id, bool pinned);
    bool clearIsNew(const QString &id);
    bool setLastOpenedPage(const QString &id, int page);
    bool markOpened(const QString &id);
    bool touchDocument(const QString &id);                  // its page content changed on disk (marks it modified for sync)
    bool setCoverPageNumber(const QString &id, int page);
    bool setOrientation(const QString &id, const QString &orientation);
    bool setTags(const QString &id, const QStringList &tags);
    bool setPageTags(const QString &id, int page, const QStringList &tags);

    // Re-reads the store from disk now (used after sync writes files).
    void reload();

    // page operations (pageops.cpp). Indices are display positions; -1 = append.
    QString insertPage(const QString &id, int index, const QString &templateName, const QString &pageUuid = {});
    bool setPageTemplate(const QString &id, int page, const QString &templateName);
    bool movePages(const QString &id, const QList<int> &pages, int position);
    QStringList copyPages(const QString &srcId, const QList<int> &pages, const QString &dstId, int position);
    bool deletePages(const QString &id, const QList<int> &pages);
    bool initSourcePages(const QString &id, int count);   // imported PDF/EPUB: one page per source page

Q_SIGNALS:
    void readyChanged(bool ready);
    void changed();                       // any change: views re-query
    void entryChanged(const QString &id); // a single entry's fields changed
    void entryAdded(const QString &id);
    void entriesDeleted(const QStringList &ids);
    void entriesTrashed(const QStringList &ids);
    void entriesRestored(const QStringList &ids);

private:
    bool updatePages(const QString &id, const std::function<bool(QList<QJsonObject> &live)> &fn);
    explicit LibraryStore(QObject *parent = nullptr);
    void scheduleReload();
    bool load(const QString &id, EntryData &out) const;
    bool write(EntryData &e, bool contentToo, bool touch = true);
    void notify(const QString &id);
    static qint64 jsonMs(const QJsonValue &v);

    QString m_root;
    bool m_ready = false;
    QHash<QString, EntryData> m_entries;
    QHash<QString, QmlEntryWrapper *> m_wrappers;
    QFileSystemWatcher *m_watcher = nullptr;
    QTimer m_reloadTimer;
    qint64 m_ignoreWatcherUntil = 0;
};

} // namespace backend
