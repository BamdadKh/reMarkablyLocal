#pragma once
// Cloud sync engine for the local store: reMarkable sync v3/v4 ("hashOfHashesV3" schema).
//
// Server model (verified against the official app's .tree cache and the decompiled
// xofm/libs/sync/core):
//   GET  /sync/v4/root           {"hash", "generation", "schemaVersion"}  (404 / empty = new account)
//   PUT  /sync/v3/root           {"hash", "generation" (the one we read), "broadcast": true}
//                                -> 412 if someone else updated the root in between
//   GET/PUT /sync/v3/files/<h>   content-addressed blobs (headers rm-filename, x-goog-hash crc32c=)
// The root blob lists documents, each document blob lists its files:
//   "3\n" | "4\n0:<id or .>:<count>:<total size>\n", then lines "<hash>:<type hex>:<name>:<subfiles>:<size>"
//   type 80000000 = document, 0 = file. File hash = sha256(content). Document (and root) hash =
//   sha256 of the concatenated binary hashes of its children sorted by name ("hash of hashes").
//
// The client side is a three-way merge per document between the last synced state (kept in
// <library>/.localremarkable-sync.json), the local files and the server tree. A document only
// disappears from the server when it existed at the last sync and was deleted here since.
// A sync that would remove more than half of a large library from the server is refused.
#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QTimer>
#include <functional>

class QNetworkReply;
class QWebSocket;

namespace backend {

struct SyncFile {
    QString hash;
    qint64 size = 0;
    bool operator==(const SyncFile &o) const { return hash == o.hash && size == o.size; }
};
using SyncFiles = QMap<QString, SyncFile>; // entry name ("<id>.metadata", "<id>/<page>.rm") -> file

struct SyncDoc {
    QString hash;   // hash of hashes of files
    SyncFiles files;
};
using SyncTree = QMap<QString, SyncDoc>;  // document id -> doc

class CloudSync : public QObject
{
    Q_OBJECT
public:
    enum Status { Idle = 0, Syncing = 1, Done = 2, Failed = 3 };

    static CloudSync *instance();

    bool isSyncing() const { return m_running; }
    bool hasFailure() const { return m_failed; }
    bool available() const;          // logged in (a user token exists)
    bool cloudReachable() const { return !m_unreachable; }
    QString lastError() const { return m_lastError; }
    qint64 lastSyncMs() const { return m_lastSyncMs; }
    int scheduled() const { return m_scheduled; }
    int transferred() const { return m_transferred; }

    void requestSync(int delayMs = 0); // coalesces requests
    void suspend();
    void resume();

    // Connectivity check for the "Check sync" dialog: reads the server root.
    void check(std::function<void(bool ok, const QString &detail)> done);

    static QString hashOfHashes(const QStringList &sortedHexHashes);
    static QByteArray crc32cHeader(const QByteArray &data);

Q_SIGNALS:
    void filesChanged(); // a run ended; files on disk may have changed
    // a message from the notifications socket (screen share signaling arrives here)
    void notification(const QJsonObject &message);
    void statusChanged(int status, const QString &detail);
    void progressChanged();
    void availabilityChanged();
    void reachabilityChanged();

private:
    explicit CloudSync(QObject *parent = nullptr);

    // pipeline
    void start();
    void fetchRoot();
    void buildRemoteTree(const QString &rootHash, qint64 generation);
    void resolveAndTransfer();
    void uploadIndexesAndRoot();
    void putRoot();
    void finish(bool ok, const QString &error = {});
    void retryFromScratch();
    // push notifications: wss://<storage host>/notifications/ws/json/1, any message means "the root changed"
    void ensureNotifications();
    QWebSocket *m_ws = nullptr;
    QTimer m_wsTimer;
    int m_wsFailures = 0;
    int m_wsSkip = 0;

    // local
    SyncTree scanLocal(QSet<QString> &deletedLocally);
    SyncFile hashLocalFile(const QString &rel);
    void applyLocalDeletes();

    // state
    void loadState();
    void saveState();
    void appendLog(const QString &line);

    // network helpers
    QUrl url(const QString &path) const;
    // fileName goes in rm-filename, which the real server checks against the stored name:
    // "root.docSchema", "<id>.docSchema", or the entry name ("<id>.metadata", "<id>/<page>.rm").
    QNetworkReply *get(const QString &path, const QString &fileName = {});
    QNetworkReply *put(const QString &path, const QByteArray &body, const QString &fileName);
    void runQueue();
    void mergeDocuments(const QStringList &ids);
    void saveBases();
    QString fileHash(const QString &path) const;

    struct Job {
        std::function<QNetworkReply *()> start;
        std::function<bool(QNetworkReply *)> done; // false = fatal error
        int attempts = 0;
    };
    void enqueue(Job job);
    std::function<void()> m_queueDrained;
    QList<Job> m_queue;
    int m_inFlight = 0;
    int m_retrying = 0;
    int m_runId = 0;
    bool m_selfReload = false;
    QString m_readRoot; // the server root this run started from
    bool m_aborting = false;

    static SyncFiles parseIndex(const QByteArray &data, bool *ok);
    QByteArray buildIndex(const QString &id, const SyncFiles &files, int schema) const;
    QByteArray buildRootIndex(const SyncTree &tree, int schema) const;
    static QString docHash(const SyncFiles &files);

    // run state
    bool m_running = false;
    bool m_failed = false;
    bool m_suspended = false;
    bool m_pending = false;
    int m_restarts = 0;
    QString m_lastError;
    qint64 m_lastSyncMs = 0;
    int m_scheduled = 0;
    int m_transferred = 0;
    QTimer m_debounce;
    QTimer m_poll;
    QString m_host;
    bool m_triedFallbackHost = false;
    bool m_unreachable = false;
    void setUnreachable(bool v) { if (v != m_unreachable) { m_unreachable = v; Q_EMIT reachabilityChanged(); } }

    // per-run
    QString m_remoteRoot;
    qint64 m_remoteGeneration = 0;
    int m_schema = 3;
    SyncTree m_remote;
    SyncTree m_local;
    SyncTree m_final;
    QSet<QString> m_deletedLocally;      // ids with "deleted": true or vanished, purged after sync
    QSet<QString> m_removeLocal;         // ids to remove from disk after sync
    QHash<QString, QByteArray> m_pendingIndexes; // hash -> blob to upload
    bool m_needRootUpdate = false;

    // persistent
    QString m_prevRoot;
    qint64 m_prevGeneration = 0;
    SyncTree m_prev;
    struct CacheEntry { qint64 size; qint64 mtime; QString hash; };
    QHash<QString, CacheEntry> m_hashCache;
};

} // namespace backend
