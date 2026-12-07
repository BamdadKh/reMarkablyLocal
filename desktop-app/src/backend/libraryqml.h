// QML-facing library classes (replacing the generated stubs). Names and signatures follow
// reference/moc_headers/; entry::Id travels as a QString (xochitl uuid, "" = root, "trash" = trash),
// so the QML's `id === Library.trashId` and `id.toString()` work unchanged.
//
// Hierarchy deviation: the original keeps the data classes (Entry/Document/Collection) apart from
// the Qml*Wrapper classes and registers "Entry"/"Document" with the data metaobjects. Here the
// wrappers derive from them, so `property Document doc: Library.entryForId(id)` type-checks and the
// QML sees the enums (Entry.Collection, Document.Pdf, ...) on the same names.
#pragma once

#include <QJSValue>
#include <QJsonArray>
#include <QObject>
#include <QPointF>
#include <QPointer>
#include <QSizeF>
#include <QStringList>
#include <QTimer>
#include <QUrl>
#include <QVariant>
#include <QtQml/qqmlregistration.h>

#include "stubs.h" // TaskTracker (LibraryController base)

namespace backend { struct EntryData; class LibraryStore; }

class Entry : public QObject
{
    Q_OBJECT
public:
    enum class Type { Invalid = 0, Document = 1, Collection = 2, Template = 3 };
    Q_ENUM(Type)
    enum Status {
        Unknown = 1, Ok = 2, Uploading = 4, Downloading = 8, Exporting = 16,
        DocumentError = 32, SyncError = 64, ExcludedFromSync = 128, Archived = 256,
    };
    Q_ENUM(Status)
    Q_DECLARE_FLAGS(State, Status)
    Q_FLAG(State)
    enum class ConflictHandling { NoAction = 0, Retry = 1, KeepLocal = 2 };
    Q_ENUM(ConflictHandling)

    explicit Entry(QObject *parent = nullptr) : QObject(parent) {}
};

class QmlEntryWrapper : public Entry
{
    Q_OBJECT
    Q_PROPERTY(QString id READ id CONSTANT)
    Q_PROPERTY(QString parentId READ parentId NOTIFY parentIdChanged)
    Q_PROPERTY(int status READ status NOTIFY statusChanged)
    Q_PROPERTY(QString statusAdditionalText READ statusAdditionalText NOTIFY statusAdditionalTextChanged)
    Q_PROPERTY(double syncProgress READ syncProgress NOTIFY syncProgressChanged)
    Q_PROPERTY(double exportProgress READ exportProgress NOTIFY exportProgressChanged)
    Q_PROPERTY(QString subtext READ subtext NOTIFY subtextChanged)
    Q_PROPERTY(QString progressText READ progressText NOTIFY progressTextChanged)
    Q_PROPERTY(QString lastModifiedText READ lastModifiedText NOTIFY lastModifiedTextChanged)
    Q_PROPERTY(QString createdText READ createdText NOTIFY createdTextChanged)
    Q_PROPERTY(qlonglong createdTime READ createdTime NOTIFY createdTimeChanged)
    Q_PROPERTY(bool isExporting READ isExporting NOTIFY statusChanged)
    Q_PROPERTY(bool isDownloading READ isDownloading NOTIFY statusChanged)
    Q_PROPERTY(bool isExcludedFromSync READ isExcludedFromSync NOTIFY excludedFromSyncChanged)
    Q_PROPERTY(bool isNew READ isNew NOTIFY isNewChanged)
    Q_PROPERTY(QString source READ source NOTIFY sourceChanged)
    Q_PROPERTY(bool isMethodsContent READ isMethodsContent CONSTANT)
    Q_PROPERTY(QString eventSource READ eventSource CONSTANT)
    Q_PROPERTY(qlonglong lastModified READ lastModified NOTIFY lastModifiedChanged)
    Q_PROPERTY(QString visibleName READ visibleName NOTIFY visibleNameChanged)
    Q_PROPERTY(bool isPinned READ isPinned NOTIFY isPinnedChanged)
    Q_PROPERTY(bool isTrashed READ isTrashed NOTIFY isTrashedChanged)
    Q_PROPERTY(Entry::Type type READ type CONSTANT)
    Q_PROPERTY(QStringList tags READ tags NOTIFY entryTagsChanged)
public:
    QmlEntryWrapper(const QString &id, QObject *parent);

    QString id() const { return m_id; }
    QString parentId() const;
    int status() const;
    QString statusAdditionalText() const { return {}; }
    double syncProgress() const { return 0.0; }
    double exportProgress() const { return m_exportProgress; }
    virtual QString subtext() const { return {}; }
    QString progressText() const { return {}; }
    QString lastModifiedText() const;
    QString createdText() const;
    qlonglong createdTime() const;
    bool isExporting() const { return m_exporting; }
    bool isDownloading() const { return false; }
    bool isExcludedFromSync() const { return false; }
    QString source() const;
    bool isMethodsContent() const { return false; }
    QString eventSource() const { return {}; }
    qlonglong lastModified() const;
    QString visibleName() const;
    bool isPinned() const;
    bool isTrashed() const;
    virtual Entry::Type type() const = 0;
    QStringList tags() const;

    Q_INVOKABLE void handleSyncError(int handling) { Q_UNUSED(handling) }
    Q_INVOKABLE void abortExport();
    Q_INVOKABLE QString fullPathName() const;
    Q_INVOKABLE QString baseFilePath() const;
    Q_INVOKABLE bool isNew() const;
    Q_INVOKABLE QString getSource() const { return source(); }

    // called by the store after the entry's data changed
    virtual void refresh();
    void setExporting(bool on, double progress = 0.0);

Q_SIGNALS:
    void parentIdChanged();
    void statusChanged();
    void statusAdditionalTextChanged();
    void syncProgressChanged();
    void exportProgressChanged();
    void subtextChanged();
    void progressTextChanged();
    void lastModifiedTextChanged();
    void thumbnailChanged();
    void lastModifiedChanged();
    void createdTimeChanged();
    void createdTextChanged();
    void visibleNameChanged();
    void isPinnedChanged();
    void isTrashedChanged();
    void excludedFromSyncChanged();
    void entryTagsChanged();
    void isNewChanged(bool isNew);
    void sourceChanged(const QString &source);

protected:
    const backend::EntryData *data() const;
    QString m_id;
    bool m_exporting = false;
    double m_exportProgress = 0.0;
};

class Document : public QmlEntryWrapper
{
    Q_OBJECT
public:
    enum class FileType { Undefined = 0, Notebook = 1, Pdf = 2, Ebook = 3 };
    Q_ENUM(FileType)
    enum class ZoomMode { BestFit = 0, FitToWidth = 1, FitToHeight = 2, CustomFit = 3 };
    Q_ENUM(ZoomMode)
    using QmlEntryWrapper::QmlEntryWrapper;
};

class QmlDocumentWrapper : public Document
{
    Q_OBJECT
    Q_PROPERTY(int pageCount READ pageCount NOTIFY pageCountChanged)
    Q_PROPERTY(Document::FileType fileType READ fileType CONSTANT)
    Q_PROPERTY(int lastOpenedPage READ lastOpenedPage NOTIFY lastOpenedPageChanged)
    Q_PROPERTY(qlonglong lastOpened READ lastOpened NOTIFY lastOpenedChanged)
    Q_PROPERTY(double textScale READ textScale NOTIFY layoutPropertiesChanged)
    Q_PROPERTY(double lineHeight READ lineHeight NOTIFY layoutPropertiesChanged)
    Q_PROPERTY(double margins READ margins NOTIFY layoutPropertiesChanged)
    Q_PROPERTY(QString fontName READ fontName NOTIFY layoutPropertiesChanged)
    Q_PROPERTY(Qt::Alignment textAlignment READ textAlignment NOTIFY layoutPropertiesChanged)
    Q_PROPERTY(double layoutProgress READ layoutProgress NOTIFY layoutProgressChanged)
    Q_PROPERTY(bool lockedByPassword READ lockedByPassword NOTIFY lockedByPasswordChanged)
    Q_PROPERTY(int coverPageNumber READ coverPageNumber NOTIFY coverPageNumberChanged)
    Q_PROPERTY(Qt::Orientation orientation READ orientation NOTIFY orientationChanged)
    Q_PROPERTY(Document::ZoomMode zoomMode READ zoomMode NOTIFY zoomModeChanged)
    Q_PROPERTY(double customZoomScale READ customZoomScale NOTIFY customZoomChanged)
    Q_PROPERTY(QPointF customZoomCenter READ customZoomCenter NOTIFY customZoomChanged)
    Q_PROPERTY(QSizeF customZoomPageSize READ customZoomPageSize NOTIFY customZoomChanged)
    Q_PROPERTY(Qt::Orientation customZoomOrientation READ customZoomOrientation NOTIFY customZoomChanged)
    Q_PROPERTY(QStringList authors READ authors NOTIFY documentMetadataChanged)
    Q_PROPERTY(QString publisher READ publisher NOTIFY documentMetadataChanged)
    Q_PROPERTY(QString publicationDate READ publicationDate NOTIFY documentMetadataChanged)
    Q_PROPERTY(QString language READ language NOTIFY documentMetadataChanged)
    Q_PROPERTY(bool loadError READ loadError NOTIFY loadErrorChanged)
    Q_PROPERTY(bool archived READ archived NOTIFY archiveChanged)
    Q_PROPERTY(int loadErrorType READ loadErrorType NOTIFY loadErrorChanged)
    Q_PROPERTY(QString loadErrorDescription READ loadErrorDescription NOTIFY loadErrorChanged)
    Q_PROPERTY(qlonglong sizeInBytes READ sizeInBytes NOTIFY sizeInBytesChanged)
    Q_PROPERTY(QList<int> redirectionPageMap READ redirectionPageMap NOTIFY redirectionPageMapChanged)
    Q_PROPERTY(QJsonArray pageTags READ pageTags NOTIFY pageTagsChanged)
    Q_PROPERTY(QString authorId READ authorId CONSTANT)
    Q_PROPERTY(QString viewBackgroundFilter READ viewBackgroundFilter NOTIFY viewBackgroundFilterChanged)
    Q_PROPERTY(bool isImported READ isImported CONSTANT)
public:
    using Document::Document;

    Entry::Type type() const override { return Entry::Type::Document; }
    QString subtext() const override;
    int pageCount() const;
    Document::FileType fileType() const;
    int lastOpenedPage() const;
    qlonglong lastOpened() const;
    double textScale() const { return 1.0; }
    double lineHeight() const;
    double margins() const { return 125.0; }
    QString fontName() const;
    Qt::Alignment textAlignment() const { return Qt::AlignJustify; }
    double layoutProgress() const { return 1.0; }
    bool lockedByPassword() const;
    int coverPageNumber() const;
    Qt::Orientation orientation() const;
    Document::ZoomMode zoomMode() const { return ZoomMode::BestFit; }
    double customZoomScale() const { return 1.0; }
    QPointF customZoomCenter() const { return {}; }
    QSizeF customZoomPageSize() const { return {}; }
    Qt::Orientation customZoomOrientation() const { return Qt::Vertical; }
    QStringList authors() const;
    QString publisher() const;
    QString publicationDate() const;
    QString language() const;
    bool loadError() const { return false; }
    bool archived() const { return false; }
    int loadErrorType() const { return 0; }
    QString loadErrorDescription() const { return {}; }
    qlonglong sizeInBytes() const;
    QList<int> redirectionPageMap() const;
    QJsonArray pageTags() const;
    Q_INVOKABLE QString authorId() const { return {}; }
    QString viewBackgroundFilter() const { return {}; }
    bool isImported() const;

    Q_INVOKABLE void updateLastOpened();
    Q_INVOKABLE void markOpened();
    Q_INVOKABLE bool isNotepage(int pageNumber);
    Q_INVOKABLE QJsonArray getPageTags() const { return pageTags(); }
    Q_INVOKABLE QStringList tagLabels(bool includeDocumentTags, const QStringList &selection) const;
    Q_INVOKABLE int pageNumberFromId(const QString &pageId) const { return pageForId(pageId); }
    Q_INVOKABLE bool hasPageTags(int pageNumber) const { return !tagsForPage(pageNumber).isEmpty(); }
    Q_INVOKABLE QStringList tagsForPage(int pageNumber) const;
    Q_INVOKABLE QJSValue scrollPosition(int pageNumber) const;
    Q_INVOKABLE bool hasContentsOnAnyPage() const;
    Q_INVOKABLE QString templateForPage(int page);
    Q_INVOKABLE bool hasContentsOnPage(int pageNumber) const;
    Q_INVOKABLE QString idForPage(int page) const;
    Q_INVOKABLE int pageForId(const QString &id) const;
    Q_INVOKABLE void setKeyboardUsedDuringSession() {}
    Q_INVOKABLE bool isQuickSheet() const;

    void refresh() override;

Q_SIGNALS:
    void pageCountChanged(int newPageCount, int oldPageCount);
    void fileTypeChanged();
    void lastOpenedChanged();
    void lastOpenedPageChanged(int page);
    void layoutPropertiesChanged();
    void layoutProgressChanged();
    void orientationChanged();
    void zoomModeChanged();
    void customZoomChanged();
    void templatesChanged();
    void thumbnailUpdated(int page);
    void tableOfContentsUpdated(const QVariantList &results);
    void tocRunningChanged();
    void pageMoved(int from, int to);
    void pageUpdated(int pageIndex);
    void pageAdded(int pageIndex);
    void pagesAdded(const QList<int> &pageIndexes);
    void pagesMoved();
    void pagesRemoved();
    void pageMapChanged();
    void coverPageNumberChanged(int page);
    void documentMetadataChanged();
    void passwordChanged(const QString &);
    void lockedByPasswordChanged(bool lockedByPassword);
    void invalidPassword();
    void loadingSucceeded();
    void loadErrorChanged();
    void archiveChanged();
    void sizeInBytesChanged();
    void redirectionPageMapChanged();
    void pageTagsChanged();
    void viewBackgroundFilterChanged();

private:
    int m_lastPageCount = -1;
};

class Collection : public QmlEntryWrapper
{
    Q_OBJECT
public:
    using QmlEntryWrapper::QmlEntryWrapper;
};

class QmlCollectionWrapper : public Collection
{
    Q_OBJECT
    Q_PROPERTY(QStringList childIds READ childIds NOTIFY childrenChanged)
    Q_PROPERTY(bool hasChildren READ hasChildren NOTIFY childrenChanged)
    Q_PROPERTY(int size READ size NOTIFY childrenChanged)
public:
    QmlCollectionWrapper(const QString &id, QObject *parent);
    Entry::Type type() const override { return Entry::Type::Collection; }
    QString subtext() const override;
    QStringList childIds() const;
    bool hasChildren() const { return size() > 0; }
    int size() const { return childIds().size(); }
Q_SIGNALS:
    void childrenChanged();
};

namespace xofm::libs::library::qml {

class LibraryFacade : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool isReady READ isReady NOTIFY readyChanged)
    Q_PROPERTY(QString trashId READ trashId CONSTANT)
    Q_PROPERTY(QString meetingNotesId READ meetingNotesId CONSTANT)
public:
    explicit LibraryFacade(QObject *parent = nullptr);

    bool isReady() const;
    QString trashId() const;
    QString meetingNotesId() const { return QStringLiteral("meeting-notes"); }

    Q_INVOKABLE QmlEntryWrapper *entryForId(const QVariant &id) const;
    Q_INVOKABLE QString parentIdForId(const QVariant &id) const;
    Q_INVOKABLE QStringList tagLabels(bool includeEntryTags = false) const;
    Q_INVOKABLE QJsonArray taggedPages() const;
    Q_INVOKABLE QString uniqueVisibleName(const QString &visibleName) const;
    Q_INVOKABLE int countArchivedDocuments() const { return 0; }
    Q_INVOKABLE QVariant entityIdForEntry(QObject *entryWrapper) const;
    Q_INVOKABLE void purgeThumbnails() const {}

Q_SIGNALS:
    void downgradeDetected();
    void entriesDeleted(const QStringList &ids);
    void entriesRestored(const QStringList &ids);
    void entriesTrashed(const QStringList &ids);
    void entryAdded(const QString &id);
    void entryImported(const QString &visibleName, const QString &id);
    void errorMessage(const QString &errorMessage);
    void readyChanged(bool ready);
    void changed();
    void statusChanged(const QString &id);
};

} // namespace xofm::libs::library::qml

class LibraryView : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QStringList filterTags READ filterTags WRITE setFilterTags NOTIFY filterTagsChanged)
    Q_PROPERTY(xofm::libs::library::qml::LibraryFacade *library READ library WRITE setLibrary NOTIFY libraryChanged)
    Q_PROPERTY(QString rootDirectoryId READ rootDirectoryId NOTIFY rootDirectoryChanged)
    Q_PROPERTY(int filter READ filter WRITE setFilter NOTIFY filterChanged)
    Q_PROPERTY(int sortOrder READ sortOrder WRITE setSortOrder NOTIFY sortOrderChanged)
    Q_PROPERTY(QStringList entryIds READ entryIds NOTIFY entryIdsChanged)
    Q_PROPERTY(QString currentDirectoryId READ currentDirectoryId WRITE setCurrentDirectoryId NOTIFY currentDirectoryChanged)
    Q_PROPERTY(QObject *currentDirectory READ currentDirectory NOTIFY currentDirectoryChanged)
    Q_PROPERTY(int updateInterval READ updateInterval WRITE setUpdateInterval NOTIFY updateIntervalChanged)
    Q_PROPERTY(bool ignoreParent READ ignoreParent WRITE setIgnoreParent NOTIFY ignoreParentChanged)
public:
    enum class SortOrder { LastModifiedDate = 0, Size = 1, Alphabetically = 2, RecentlyOpenedDate = 3, FileSize = 4, DateCreated = 5 };
    Q_ENUM(SortOrder)
    enum Filter {
        None = 0, NativeDocuments = 1, Collections = 2, PDFs = 4, Ebooks = 8, Pinned = 16, Trashed = 32,
        ThirdParty = 64, Tags = 128, ExcludeArchived = 256, ImportedDocuments = 12, Documents = 13, AllEntries = 15,
    };
    Q_ENUM(Filter)
    Q_DECLARE_FLAGS(Filters, Filter)
    Q_FLAG(Filters)

    explicit LibraryView(QObject *parent = nullptr);

    QStringList filterTags() const { return m_filterTags; }
    xofm::libs::library::qml::LibraryFacade *library() const { return m_library; }
    void setLibrary(xofm::libs::library::qml::LibraryFacade *library);
    int filter() const { return m_filter; }
    void setFilter(int filter);
    int sortOrder() const { return m_sortOrder; }
    void setSortOrder(int sortOrder);
    QObject *currentDirectory() const;
    int updateInterval() const { return m_updateTimer.interval(); }
    void setUpdateInterval(int ms);
    bool ignoreParent() const { return m_ignoreParent; }
    void setIgnoreParent(bool on);

public Q_SLOTS:
    QStringList entryIds();
    void scheduleUpdateEntries();
    void scheduleUpdateRootDirectoryId() { updateRoot(); }
    QString rootDirectoryId() const { return m_rootDirectoryId; }
    bool isUpdateRequested() const { return m_updateTimer.isActive(); }
    QString currentDirectoryId() const { return m_currentDirectoryId; }
    void setCurrentDirectoryId(const QString &id);
    QJsonArray entryIdsWithExtraInfo() const;
    void updateNow();
    void setFilterTags(const QStringList &tags);

Q_SIGNALS:
    void entryIdsChanged();
    void filterChanged();
    void rootDirectoryChanged();
    void sortOrderChanged();
    void currentDirectoryChanged();
    void updateIntervalChanged();
    void ignoreParentChanged();
    void filterTagsChanged(const QStringList &tags);
    void libraryChanged();

protected:
    virtual bool accepts(const backend::EntryData &e) const;
    virtual QStringList compute() const;
    void sortIds(QStringList &ids) const;
    void updateRoot();
    void onStoreChanged();

    xofm::libs::library::qml::LibraryFacade *m_library = nullptr;
    QStringList m_filterTags;
    QString m_rootDirectoryId;
    QString m_currentDirectoryId;
    int m_filter = Documents;
    int m_sortOrder = int(SortOrder::LastModifiedDate);
    bool m_ignoreParent = false;
    QStringList m_entryIds;
    bool m_dirty = true;
    QTimer m_updateTimer;
};

class LibraryNavigator : public LibraryView
{
    Q_OBJECT
    Q_PROPERTY(QStringList pathIds READ pathIds NOTIFY pathChanged)
    Q_PROPERTY(QStringList pathNames READ pathNames NOTIFY pathChanged)
    Q_PROPERTY(bool isMoving READ isMoving WRITE setIsMoving NOTIFY isMovingChanged)
public:
    explicit LibraryNavigator(QObject *parent = nullptr);
    bool isMoving() const { return m_isMoving; }

public Q_SLOTS:
    void navigateUp();
    void navigateTo(const QString &id);
    QStringList pathIds() const { return m_pathIds; }
    QStringList pathNames() const;
    void setIsMoving(bool isMoving);

Q_SIGNALS:
    void pathChanged();
    void isMovingChanged();

private Q_SLOTS:
    void updatePath();

private:
    QStringList m_pathIds;
    bool m_isMoving = false;
};

class LibrarySearch : public LibraryView
{
    Q_OBJECT
    Q_PROPERTY(QString searchTerm READ searchTerm WRITE setSearchTerm NOTIFY searchTermChanged)
    Q_PROPERTY(bool showRecentsIfTermEmpty READ showRecentsIfTermEmpty WRITE setShowRecentsIfTermEmpty NOTIFY showRecentsIfTermEmptyChanged)
    Q_PROPERTY(int maximumResults READ maximumResults WRITE setMaximumResults NOTIFY maximumResultsChanged)
public:
    explicit LibrarySearch(QObject *parent = nullptr) : LibraryView(parent) {}

public Q_SLOTS:
    void setSearchTerm(const QString &term);
    QString searchTerm() const { return m_term; }
    bool showRecentsIfTermEmpty() const { return m_showRecents; }
    void setShowRecentsIfTermEmpty(bool on);
    int maximumResults() const { return m_max; }
    void setMaximumResults(int max);

Q_SIGNALS:
    void searchTermChanged();
    void showRecentsIfTermEmptyChanged(bool showRecentsIfTermEmpty);
    void maximumResultsChanged(int maximumResults);

protected:
    bool accepts(const backend::EntryData &e) const override;
    QStringList compute() const override;

private:
    QString m_term;
    bool m_showRecents = false;
    int m_max = -1;
};

namespace xofm::libs::library {

class DocumentSelection : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QStringList ids READ ids NOTIFY selectionChanged)
    Q_PROPERTY(QString stash READ stash NOTIFY selectionChanged)
    Q_PROPERTY(bool hasContent READ hasContent NOTIFY selectionChanged)
    Q_PROPERTY(bool hasStash READ hasStash NOTIFY selectionChanged)
    Q_PROPERTY(bool includesDownloading READ includesDownloading NOTIFY selectionChanged)
    Q_PROPERTY(bool includesExporting READ includesExporting NOTIFY selectionChanged)
    Q_PROPERTY(bool includesFolders READ includesFolders NOTIFY selectionChanged)
    Q_PROPERTY(bool includesOnlyPinned READ includesOnlyPinned NOTIFY selectionChanged)
    Q_PROPERTY(bool includesDocuments READ includesDocuments NOTIFY selectionChanged)
    Q_PROPERTY(qsizetype size READ size NOTIFY selectionChanged)
public:
    explicit DocumentSelection(QObject *parent = nullptr);

    QStringList ids() const { return m_ids; }
    bool hasContent() const { return !m_ids.isEmpty(); }
    bool hasStash() const { return !m_stack.isEmpty(); }
    qsizetype size() const { return m_ids.size(); }
    QString stash() const { return m_stack.isEmpty() || m_stack.last().isEmpty() ? QString() : m_stack.last().first(); }

    Q_INVOKABLE bool isSelected(const QVariant &id) const;
    Q_INVOKABLE bool includesDownloading() const { return false; }
    Q_INVOKABLE bool includesExporting() const;
    Q_INVOKABLE bool includesFolders() const;
    Q_INVOKABLE bool includesOnlyPinned() const;
    Q_INVOKABLE bool includesDocuments() const;

Q_SIGNALS:
    void selectionChanged();
    void requestShareSelected(const QStringList &ids, const QString &email, const QString &format);

public Q_SLOTS:
    void shareSelected(const QString &email, const QString &format);
    void add(const QVariant &idOrIds);
    void replace(const QStringList &ids);
    void remove(const QVariant &id);
    void toggle(const QVariant &id);
    void clear();
    void reset();
    void push();
    void pop();
    void updateSelection();

private:
    QStringList m_ids;
    QList<QStringList> m_stack;
};

class LibraryController : public ::TaskTracker
{
    Q_OBJECT
public:
    explicit LibraryController(QObject *parent = nullptr);

    Q_INVOKABLE QString createDocument(const QVariant &currentDirectoryId, const QString &visibleName,
                                       const QVariant &uuid = {}, const QString &uuid_page = {});
    Q_INVOKABLE QString createDocumentFromExisting(const QVariant &currentDirectoryId, const QString &visibleName,
                                                   const QVariant &sourceId, const QList<int> &pages,
                                                   const QJSValue &callback = {});
    Q_INVOKABLE QString createCollection(const QVariant &parentId, const QString &visibleName);
    Q_INVOKABLE QmlDocumentWrapper *quickSheets();
    Q_INVOKABLE QString cloneEntry(const QVariant &docId, const QVariant &collectionId, bool clean = false);
    Q_INVOKABLE bool moveEntries(const QStringList &ids, const QVariant &collectionId);
    Q_INVOKABLE bool moveEntriesToTrash(const QStringList &ids);
    Q_INVOKABLE bool restoreEntriesFromTrash(const QStringList &ids);
    Q_INVOKABLE bool deleteEntries(const QStringList &ids);
    Q_INVOKABLE int deleteAllEntriesFromTrash();
    Q_INVOKABLE bool loadTableOfContents(const QVariant &) { return false; }
    Q_INVOKABLE bool setLastOpenedPage(const QVariant &docId, int page);
    Q_INVOKABLE bool setOrientation(const QVariant &docId, int orientation);
    Q_INVOKABLE bool setCoverPageNumber(const QVariant &docId, int coverPageNumber);
    Q_INVOKABLE bool unlockWithPassword(const QVariant &docId, const QString &password);
    Q_INVOKABLE bool setScrollPosition(const QVariant &, int, double) { return true; }
    Q_INVOKABLE bool setZoomMode(const QVariant &, int) { return true; }
    Q_INVOKABLE bool setCustomZoomFit(const QVariant &, double, const QPointF &, const QSizeF &) { return true; }
    Q_INVOKABLE bool setVisibleName(const QVariant &entryId, const QString &name);
    Q_INVOKABLE bool setPinned(const QVariant &entryId, bool pinned);
    Q_INVOKABLE bool togglePinned(const QStringList &ids);
    Q_INVOKABLE bool clearIsNew(const QVariant &entryId);
    Q_INVOKABLE bool setEntryTags(const QVariant &id, const QStringList &tags, const QStringList &keepTags);
    Q_INVOKABLE bool setPageTags(const QVariant &id, const QList<int> &pages, const QStringList &tags,
                                 const QStringList &keepTags);
    Q_INVOKABLE QStringList tagsForPage(const QVariant &id, int pageNumber);

Q_SIGNALS:
    void entryMoved(const QString &entryId);
};

class DocumentImporter : public QObject
{
    Q_OBJECT
public:
    explicit DocumentImporter(QObject *parent = nullptr);
    Q_INVOKABLE bool isSupportedFormat(const QUrl &url) const;

Q_SIGNALS:
    void imported(const QVariant &document, const QVariant &parent, const QUrl &url);
    void failed(const QUrl &url);
    void started(const QString &displayName, const QUrl &url);
    void finished(const QUrl &url);

public Q_SLOTS:
    bool containsValidDocument(const QObject *dragEvent);
    bool importFromUrls(const QList<QUrl> &urls, const QVariant &parentId);

private Q_SLOTS:
    void checkQueue();

private:
    QList<QPair<QUrl, QString>> m_queue;
};

} // namespace xofm::libs::library

class ThumbnailProvider : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QObject *document READ document WRITE setDocument NOTIFY documentChanged)
    Q_PROPERTY(int page READ page WRITE setPage NOTIFY pageChanged)
    Q_PROPERTY(bool monochrome READ monochrome WRITE setMonochrome NOTIFY monochromeChanged)
    Q_PROPERTY(QString source READ source NOTIFY sourceChanged)
public:
    explicit ThumbnailProvider(QObject *parent = nullptr);
    QObject *document() const { return m_document; }
    void setDocument(QObject *doc);
    int page() const { return m_page; }
    void setPage(int page);
    bool monochrome() const { return m_monochrome; }
    void setMonochrome(bool on);
    QString source() const { return m_source; }
    void refresh();

Q_SIGNALS:
    void pageChanged();
    void documentChanged();
    void cacheChanged();
    void sourceChanged();
    void autoRotateChanged();
    void monochromeChanged();

private:
    void update();
    void update(bool allowGenerate);
    QPointer<QObject> m_document;
    int m_page = 0;
    bool m_monochrome = false;
    QString m_source;
};

QString entryIdString(const QVariant &v);
