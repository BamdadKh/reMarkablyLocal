#include "cloudsync.h"
#include "syncmerge.h"

#include "librarystore.h"
#include "session.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLoggingCategory>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSaveFile>
#include <QUuid>
#include <QWebSocket>

#include <memory>

Q_LOGGING_CATEGORY(lcSync, "rm.sync")

namespace backend {

namespace {

constexpr int kMaxParallel = 6;
constexpr int kMaxAttempts = 3;
constexpr int kPollMs = 15 * 1000; // only a fallback: changes are pushed and announced
const QString kBaseDir = QStringLiteral(".localremarkable-base"); // last synced versions, for merging
const QString kStateFile = QStringLiteral(".localremarkable-sync.json");
const QString kLogFile = QStringLiteral(".localremarkable-sync.log");
const QString kDocType = QStringLiteral("80000000");

QString sha256Hex(const QByteArray &data)
{
    return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}

bool isUuid(const QString &s)
{
    static const QRegularExpression re(QStringLiteral("^[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$"));
    return re.match(s).hasMatch();
}

// Files of a document that travel through sync. Thumbnails, .local and caches stay local.
bool isSyncedName(const QString &id, const QString &name)
{
    if (!name.startsWith(id) || name.contains(QLatin1String("..")) || name.contains(QLatin1Char('\\'))
        || name.contains(QLatin1Char(':')))
        return false;
    const QString rest = name.mid(id.size());
    static const QStringList top = {QStringLiteral(".metadata"), QStringLiteral(".content"), QStringLiteral(".pagedata"),
                                    QStringLiteral(".pdf"), QStringLiteral(".epub")};
    if (top.contains(rest))
        return true;
    // pages under <id>/ and their image files under <id>/<page>/
    if (rest.startsWith(QLatin1Char('/')) && rest.count(QLatin1Char('/')) <= 2 && !rest.endsWith(QLatin1Char('/')))
        return true;
    return false;
}

// Names written by the server are checked again before they touch the disk.
bool isSafeRemoteName(const QString &id, const QString &name)
{
    if (!isSyncedName(id, name))
        return false;
    for (const QString &part : name.split(QLatin1Char('/')))
        if (part.isEmpty() || part == QLatin1String(".") || part == QLatin1String(".."))
            return false;
    return true;
}

quint32 crc32c(const QByteArray &data)
{
    static quint32 table[256];
    static bool init = false;
    if (!init) {
        for (quint32 i = 0; i < 256; ++i) {
            quint32 c = i;
            for (int k = 0; k < 8; ++k)
                c = (c & 1) ? (0x82F63B78u ^ (c >> 1)) : (c >> 1);
            table[i] = c;
        }
        init = true;
    }
    quint32 crc = 0xFFFFFFFFu;
    for (unsigned char b : data)
        crc = table[(crc ^ b) & 0xFF] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

QJsonObject filesToJson(const SyncFiles &files)
{
    QJsonObject o;
    for (auto it = files.cbegin(); it != files.cend(); ++it)
        o.insert(it.key(), QJsonArray{it->hash, double(it->size)});
    return o;
}

SyncFiles filesFromJson(const QJsonObject &o)
{
    SyncFiles f;
    for (auto it = o.begin(); it != o.end(); ++it) {
        const QJsonArray a = it.value().toArray();
        f.insert(it.key(), SyncFile{a.at(0).toString(), qint64(a.at(1).toDouble())});
    }
    return f;
}

qint64 totalSize(const SyncFiles &files)
{
    qint64 n = 0;
    for (const SyncFile &f : files)
        n += f.size;
    return n;
}

} // namespace

CloudSync *CloudSync::instance()
{
    static CloudSync *s = new CloudSync(QCoreApplication::instance());
    return s;
}

CloudSync::CloudSync(QObject *parent) : QObject(parent)
{
    m_debounce.setSingleShot(true);
    connect(&m_debounce, &QTimer::timeout, this, &CloudSync::start);
    m_poll.setInterval(kPollMs);
    connect(&m_poll, &QTimer::timeout, this, [this] { requestSync(); });
    m_poll.start();
    m_wsTimer.setInterval(15000);
    connect(&m_wsTimer, &QTimer::timeout, this, &CloudSync::ensureNotifications);
    m_wsTimer.start();
    QTimer::singleShot(4000, this, &CloudSync::ensureNotifications);

    loadState();

    auto *session = Session::instance();
    connect(session, &Session::userTokenChanged, this, [this] {
        Q_EMIT availabilityChanged();
        if (available())
            requestSync(1000);
    });
    connect(session, &Session::loggedOut, this, [this] {
        m_debounce.stop();
        m_host.clear();
        Q_EMIT availabilityChanged();
    });
    // Local edits push soon after they happen. Reloads caused by sync itself don't count.
    connect(LibraryStore::instance(), &LibraryStore::changed, this, [this] {
        if (!m_selfReload)
            requestSync(150); // during a run this queues the next one
    });
    if (qEnvironmentVariableIsSet("RM_SYNC_DISABLE"))
        m_suspended = true;
    // A scratch library (tests) never syncs with the real account: only with an explicit RM_CLOUD_HOST.
    if (qEnvironmentVariableIsSet("RM_LIBRARY_DIR") && !qEnvironmentVariableIsSet("RM_CLOUD_HOST")) {
        qCInfo(lcSync) << "RM_LIBRARY_DIR without RM_CLOUD_HOST: sync disabled";
        m_suspended = true;
    }
    if (available())
        requestSync(2000);
}

void CloudSync::ensureNotifications()
{
    if (m_suspended || !available() || qEnvironmentVariableIsSet("RM_SYNC_DISABLE"))
        return;
    if (!m_ws) {
        m_ws = new QWebSocket(QString(), QWebSocketProtocol::VersionLatest, this);
        connect(m_ws, &QWebSocket::textMessageReceived, this, [this](const QString &msg) {
            const QJsonObject message = QJsonDocument::fromJson(msg.toUtf8()).object().value(QStringLiteral("message")).toObject();
            const QString event = message.value(QStringLiteral("attributes")).toObject().value(QStringLiteral("event")).toString();
            qCDebug(lcSync) << "notification" << event;
            Q_EMIT notification(message);
            if (!event.startsWith(QLatin1String("Screenshare")))
                requestSync(50);
        });
        connect(m_ws, &QWebSocket::connected, this, [this] { m_wsFailures = 0; qCDebug(lcSync) << "notifications connected"; });
        connect(m_ws, &QWebSocket::disconnected, this, [this] { qCDebug(lcSync) << "notifications closed"; });
    }
    if (m_ws->state() != QAbstractSocket::UnconnectedState)
        return;
    // back off while the service is unreachable: 15 s, 30 s, ... up to 5 minutes
    if (m_wsFailures > 0 && (m_wsFailures < 20) && (++m_wsSkip % (1 << qMin(m_wsFailures, 5))) != 0)
        return;
    QString host = Session::instance()->storageHost();
    QString scheme = QStringLiteral("wss");
    const QString override = Session::instance()->cloudOverride();
    if (override.startsWith(QLatin1String("http://")))
        scheme = QStringLiteral("ws");
    host.remove(QRegularExpression(QStringLiteral("^https?://")));
    if (host.isEmpty())
        return;
    QNetworkRequest req(QUrl(QStringLiteral("%1://%2/notifications/ws/json/1").arg(scheme, host)));
    req.setRawHeader("Authorization", "Bearer " + Session::instance()->userToken().toUtf8());
    ++m_wsFailures; // reset on success
    m_ws->open(req);
}

bool CloudSync::available() const
{
    return !Session::instance()->userToken().isEmpty();
}

void CloudSync::requestSync(int delayMs)
{
    if (m_suspended || !available())
        return;
    if (m_running) {
        m_pending = true;
        return;
    }
    if (!m_debounce.isActive() || m_debounce.remainingTime() > delayMs)
        m_debounce.start(delayMs);
}

void CloudSync::suspend()
{
    m_suspended = true;
    m_debounce.stop();
}

void CloudSync::resume()
{
    if (qEnvironmentVariableIsSet("RM_SYNC_DISABLE")
        || (qEnvironmentVariableIsSet("RM_LIBRARY_DIR") && !qEnvironmentVariableIsSet("RM_CLOUD_HOST")))
        return;
    m_suspended = false;
    requestSync(500);
}

// ---------------------------------------------------------------------------------------------
// helpers

QString CloudSync::hashOfHashes(const QStringList &sortedHexHashes)
{
    QCryptographicHash h(QCryptographicHash::Sha256);
    for (const QString &hex : sortedHexHashes)
        h.addData(QByteArray::fromHex(hex.toLatin1()));
    return QString::fromLatin1(h.result().toHex());
}

QByteArray CloudSync::crc32cHeader(const QByteArray &data)
{
    const quint32 c = crc32c(data);
    QByteArray be(4, 0);
    be[0] = char(c >> 24);
    be[1] = char(c >> 16);
    be[2] = char(c >> 8);
    be[3] = char(c);
    return "crc32c=" + be.toBase64();
}

QString CloudSync::docHash(const SyncFiles &files)
{
    QStringList hashes; // QMap iterates sorted by name, which is the order the hash needs
    for (const SyncFile &f : files)
        hashes.append(f.hash);
    return hashOfHashes(hashes);
}

SyncFiles CloudSync::parseIndex(const QByteArray &data, bool *ok)
{
    SyncFiles out;
    *ok = false;
    const QList<QByteArray> lines = data.split('\n');
    if (lines.isEmpty())
        return out;
    const QByteArray schema = lines.first().trimmed();
    int first = 1;
    int expected = -1;
    if (schema == "4") {
        if (lines.size() < 2)
            return out;
        const QList<QByteArray> hdr = lines.at(1).split(':');
        if (hdr.size() != 4)
            return out;
        expected = hdr.at(2).toInt();
        first = 2;
    } else if (schema != "3") {
        qCWarning(lcSync) << "unknown index schema" << schema;
        return out;
    }
    int count = 0;
    for (int i = first; i < lines.size(); ++i) {
        const QByteArray line = lines.at(i).trimmed();
        if (line.isEmpty())
            continue;
        const QList<QByteArray> f = line.split(':');
        if (f.size() != 5)
            return out;
        out.insert(QString::fromUtf8(f.at(2)), SyncFile{QString::fromLatin1(f.at(0)), f.at(4).toLongLong()});
        ++count;
    }
    if (expected >= 0 && expected != count)
        return out;
    *ok = true;
    return out;
}

QByteArray CloudSync::buildIndex(const QString &id, const SyncFiles &files, int schema) const
{
    QByteArray out = schema >= 4 ? "4\n" : "3\n";
    if (schema >= 4)
        out += QStringLiteral("0:%1:%2:%3\n").arg(id).arg(files.size()).arg(totalSize(files)).toUtf8();
    for (auto it = files.cbegin(); it != files.cend(); ++it)
        out += QStringLiteral("%1:0:%2:0:%3\n").arg(it->hash, it.key()).arg(it->size).toUtf8();
    return out;
}

QByteArray CloudSync::buildRootIndex(const SyncTree &tree, int schema) const
{
    QByteArray out = schema >= 4 ? "4\n" : "3\n";
    if (schema >= 4) {
        qint64 total = 0;
        for (const SyncDoc &d : tree)
            total += totalSize(d.files);
        out += QStringLiteral("0:.:%1:%2\n").arg(tree.size()).arg(total).toUtf8();
    }
    for (auto it = tree.cbegin(); it != tree.cend(); ++it)
        out += QStringLiteral("%1:%2:%3:%4:%5\n")
                   .arg(it->hash, kDocType, it.key())
                   .arg(it->files.size())
                   .arg(totalSize(it->files))
                   .toUtf8();
    return out;
}

QUrl CloudSync::url(const QString &path) const
{
    // RM_CLOUD_HOST may carry a scheme (http://127.0.0.1:8099) for local test servers
    if (m_host.contains(QLatin1String("://")))
        return QUrl(m_host + path);
    return QUrl(QStringLiteral("https://%1%2").arg(m_host, path));
}

QNetworkReply *CloudSync::get(const QString &path, const QString &fileName)
{
    QNetworkRequest req(url(path));
    if (!fileName.isEmpty())
        req.setRawHeader("rm-filename", fileName.toUtf8());
    req.setRawHeader("Authorization", "Bearer " + Session::instance()->userToken().toUtf8());
    req.setRawHeader("User-Agent", "reMarkablyLocal/" + QCoreApplication::applicationVersion().toUtf8());
    req.setTransferTimeout(120000);
    return Session::instance()->network()->get(req);
}

QNetworkReply *CloudSync::put(const QString &path, const QByteArray &body, const QString &fileName)
{
    QNetworkRequest req(url(path));
    req.setRawHeader("Authorization", "Bearer " + Session::instance()->userToken().toUtf8());
    req.setRawHeader("User-Agent", "reMarkablyLocal/" + QCoreApplication::applicationVersion().toUtf8());
    req.setTransferTimeout(300000);
    if (fileName.isEmpty()) {
        req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    } else {
        req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/octet-stream"));
        req.setRawHeader("rm-filename", fileName.toUtf8());
        req.setRawHeader("x-goog-hash", crc32cHeader(body));
    }
    return Session::instance()->network()->put(req, body);
}

void CloudSync::enqueue(Job job)
{
    m_queue.append(std::move(job));
    runQueue();
}

void CloudSync::runQueue()
{
    while (!m_aborting && m_inFlight < kMaxParallel && !m_queue.isEmpty()) {
        Job job = m_queue.takeFirst();
        ++m_inFlight;
        QNetworkReply *reply = job.start();
        if (!reply) { // the job refused to start (m_lastError says why)
            --m_inFlight;
            m_aborting = true;
            m_queue.clear();
            if (m_inFlight == 0 && m_retrying == 0)
                finish(false, m_lastError);
            return;
        }
        connect(reply, &QNetworkReply::finished, this, [this, reply, job]() mutable {
            reply->deleteLater();
            --m_inFlight;
            if (m_aborting) {
                if (m_inFlight == 0 && m_retrying == 0)
                    finish(false, m_lastError);
                return;
            }
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const bool transient = (reply->error() != QNetworkReply::NoError && status == 0) || status >= 500 || status == 429;
            if (transient && ++job.attempts < kMaxAttempts) {
                qCInfo(lcSync) << "retrying" << reply->url().path() << status << reply->errorString();
                const int delay = 1000 * job.attempts * job.attempts;
                ++m_retrying;
                const int run = m_runId;
                QTimer::singleShot(delay, this, [this, job, run] {
                    if (run != m_runId)
                        return;
                    --m_retrying;
                    if (m_aborting) {
                        if (m_inFlight == 0 && m_retrying == 0)
                            finish(false, m_lastError);
                        return;
                    }
                    enqueue(job);
                });
                return;
            }
            if (!job.done(reply)) {
                if (m_lastError.isEmpty())
                    m_lastError = QStringLiteral("%1 (HTTP %2)").arg(reply->errorString()).arg(status);
                m_aborting = true;
                m_queue.clear();
                if (m_inFlight == 0 && m_retrying == 0)
                    finish(false, m_lastError);
                return;
            }
            if (m_inFlight == 0 && m_retrying == 0 && m_queue.isEmpty() && m_queueDrained) {
                auto next = std::move(m_queueDrained);
                m_queueDrained = nullptr;
                next();
                return;
            }
            runQueue();
        });
    }
}

// ---------------------------------------------------------------------------------------------
// state

void CloudSync::loadState()
{
    QFile f(LibraryStore::instance()->root() + QLatin1Char('/') + kStateFile);
    if (!f.open(QIODevice::ReadOnly))
        return;
    const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
    // "What we last synced" only means something for the server we synced it with. Against another one
    // it would read documents that server never had as deleted there, so start without it: the two
    // sides are then merged, and nothing is removed.
    QString server = o.value(QStringLiteral("server")).toString();
    if (!o.contains(QStringLiteral("server"))) { // written before the server was recorded
        server = o.value(QStringLiteral("host")).toString();
        if (server.endsWith(QLatin1String(".remarkable.com")))
            server.clear();
    }
    const bool sameServer = server == Session::instance()->cloudOverride();
    if (!sameServer)
        qCInfo(lcSync) << "the server changed since the last sync: merging without the old sync state";
    m_prevRoot = sameServer ? o.value(QStringLiteral("rootHash")).toString() : QString();
    m_prevGeneration = sameServer ? o.value(QStringLiteral("generation")).toString().toLongLong() : 0;
    const QJsonObject docs = sameServer ? o.value(QStringLiteral("docs")).toObject() : QJsonObject();
    for (auto it = docs.begin(); it != docs.end(); ++it) {
        SyncDoc d;
        d.files = filesFromJson(it.value().toObject());
        d.hash = docHash(d.files);
        m_prev.insert(it.key(), d);
    }
    const QJsonObject cache = o.value(QStringLiteral("hashCache")).toObject();
    for (auto it = cache.begin(); it != cache.end(); ++it) {
        const QJsonArray a = it.value().toArray();
        m_hashCache.insert(it.key(), CacheEntry{qint64(a.at(0).toDouble()), qint64(a.at(1).toDouble()), a.at(2).toString()});
    }
    m_lastSyncMs = sameServer ? qint64(o.value(QStringLiteral("lastSync")).toDouble()) : 0;
}

void CloudSync::saveState()
{
    QJsonObject docs;
    for (auto it = m_prev.cbegin(); it != m_prev.cend(); ++it)
        docs.insert(it.key(), filesToJson(it->files));
    QJsonObject cache;
    for (auto it = m_hashCache.cbegin(); it != m_hashCache.cend(); ++it)
        cache.insert(it.key(), QJsonArray{double(it->size), double(it->mtime), it->hash});
    const QJsonObject o{
        {QStringLiteral("version"), 1},
        {QStringLiteral("host"), m_host},
        {QStringLiteral("server"), Session::instance()->cloudOverride()},
        {QStringLiteral("rootHash"), m_prevRoot},
        {QStringLiteral("generation"), QString::number(m_prevGeneration)},
        {QStringLiteral("lastSync"), double(m_lastSyncMs)},
        {QStringLiteral("docs"), docs},
        {QStringLiteral("hashCache"), cache},
    };
    QSaveFile f(LibraryStore::instance()->root() + QLatin1Char('/') + kStateFile);
    if (f.open(QIODevice::WriteOnly)) {
        f.write(QJsonDocument(o).toJson(QJsonDocument::Compact));
        f.commit();
    }
}

void CloudSync::appendLog(const QString &line)
{
    QFile f(LibraryStore::instance()->root() + QLatin1Char('/') + kLogFile);
    if (f.open(QIODevice::Append | QIODevice::Text))
        f.write((QDateTime::currentDateTimeUtc().toString(Qt::ISODate) + QLatin1Char(' ') + line + QLatin1Char('\n')).toUtf8());
}

// ---------------------------------------------------------------------------------------------
// local tree

SyncFile CloudSync::hashLocalFile(const QString &rel)
{
    const QFileInfo fi(LibraryStore::instance()->root() + QLatin1Char('/') + rel);
    const qint64 mtime = fi.lastModified().toMSecsSinceEpoch();
    auto it = m_hashCache.constFind(rel);
    if (it != m_hashCache.cend() && it->size == fi.size() && it->mtime == mtime)
        return SyncFile{it->hash, it->size};
    QFile f(fi.filePath());
    if (!f.open(QIODevice::ReadOnly))
        return {};
    QCryptographicHash h(QCryptographicHash::Sha256);
    h.addData(&f);
    const QString hex = QString::fromLatin1(h.result().toHex());
    m_hashCache.insert(rel, CacheEntry{fi.size(), mtime, hex});
    return SyncFile{hex, fi.size()};
}

SyncTree CloudSync::scanLocal(QSet<QString> &deletedLocally)
{
    SyncTree tree;
    const QString root = LibraryStore::instance()->root();
    const QDir dir(root);
    QSet<QString> seenRel;
    for (const QString &mdName : dir.entryList({QStringLiteral("*.metadata")}, QDir::Files)) {
        const QString id = mdName.chopped(9);
        if (!isUuid(id))
            continue;
        QFile mf(dir.filePath(mdName));
        if (!mf.open(QIODevice::ReadOnly))
            continue;
        const QJsonObject md = QJsonDocument::fromJson(mf.readAll()).object();
        mf.close();
        if (md.isEmpty())
            continue; // half-written: try again next time
        if (md.value(QStringLiteral("deleted")).toBool()) {
            deletedLocally.insert(id);
            continue;
        }
        SyncDoc doc;
        QStringList names{mdName};
        for (const char *ext : {".content", ".pagedata", ".pdf", ".epub"})
            if (QFileInfo::exists(dir.filePath(id + QLatin1String(ext))))
                names.append(id + QLatin1String(ext));
        const QDir pages(dir.filePath(id));
        if (pages.exists()) {
            for (const QString &p : pages.entryList(QDir::Files))
                if (!p.endsWith(QLatin1String(".tmp")))
                    names.append(id + QLatin1Char('/') + p);
            for (const QString &sub : pages.entryList(QDir::Dirs | QDir::NoDotAndDotDot))
                for (const QString &p : QDir(pages.filePath(sub)).entryList(QDir::Files))
                    if (!p.endsWith(QLatin1String(".tmp")))
                        names.append(id + QLatin1Char('/') + sub + QLatin1Char('/') + p);
        }
        for (const QString &n : names) {
            if (!isSyncedName(id, n))
                continue;
            const SyncFile f = hashLocalFile(n);
            if (f.hash.isEmpty())
                continue;
            doc.files.insert(n, f);
            seenRel.insert(n);
        }
        doc.hash = docHash(doc.files);
        tree.insert(id, doc);
    }
    // forget cache entries of files that no longer exist
    for (auto it = m_hashCache.begin(); it != m_hashCache.end();)
        it = seenRel.contains(it.key()) ? std::next(it) : m_hashCache.erase(it);
    return tree;
}

// ---------------------------------------------------------------------------------------------
// pipeline

void CloudSync::start()
{
    if (m_running || m_suspended || !available())
        return;
    m_running = true;
    ++m_runId;
    m_retrying = 0;
    m_failed = false;
    m_aborting = false;
    m_pending = false;
    m_lastError.clear();
    m_scheduled = m_transferred = 0;
    m_remote.clear();
    m_final.clear();
    m_removeLocal.clear();
    m_pendingIndexes.clear();
    m_deletedLocally.clear();
    m_needRootUpdate = false;
    if (m_host.isEmpty())
        m_host = Session::instance()->storageHost();
    Q_EMIT statusChanged(Syncing, {});
    Q_EMIT progressChanged();
    fetchRoot();
}

void CloudSync::fetchRoot()
{
    QNetworkReply *reply = get(QStringLiteral("/sync/v4/root"));
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray body = reply->readAll();
        if (status == 404) { // new account
            setUnreachable(false);
            if (!m_prevRoot.isEmpty()) {
                // we synced with this account before: an empty server now is an error, not a reset
                finish(false, QStringLiteral("The cloud reports no documents although this library was synced before"));
                return;
            }
            m_schema = 3;
            buildRemoteTree({}, 0);
            return;
        }
        if (reply->error() != QNetworkReply::NoError) {
            if (status == 0 && !m_triedFallbackHost && m_host != Session::instance()->discoveryHost()) {
                m_triedFallbackHost = true;
                qCInfo(lcSync) << "root on" << m_host << "failed:" << reply->errorString() << "- trying" << Session::instance()->discoveryHost();
                m_host = Session::instance()->discoveryHost();
                fetchRoot();
                return;
            }
            if (status == 0)
                setUnreachable(true);
            finish(false, status == 401 ? QStringLiteral("Not authorized") : reply->errorString());
            return;
        }
        setUnreachable(false);
        const QJsonObject o = QJsonDocument::fromJson(body).object();
        m_schema = o.value(QStringLiteral("schemaVersion")).toInt(3);
        if (m_schema < 3)
            m_schema = 3;
        buildRemoteTree(o.value(QStringLiteral("hash")).toString(), o.value(QStringLiteral("generation")).toInteger());
    });
}

void CloudSync::buildRemoteTree(const QString &rootHash, qint64 generation)
{
    m_remoteRoot = rootHash;
    m_readRoot = rootHash;
    m_remoteGeneration = generation;
    qCInfo(lcSync) << "server root" << rootHash << "generation" << generation << "schema" << m_schema;
    if (rootHash.isEmpty()) {
        resolveAndTransfer();
        return;
    }
    if (rootHash == m_prevRoot) {
        // nothing changed on the server since our last complete sync
        m_remote = m_prev;
        resolveAndTransfer();
        return;
    }
    QHash<QString, SyncFiles> known; // doc hash -> files, from the last synced state
    for (const SyncDoc &d : std::as_const(m_prev))
        known.insert(d.hash, d.files);

    enqueue(Job{
        [this, rootHash] { return get(QStringLiteral("/sync/v3/files/") + rootHash, QStringLiteral("root.docSchema")); },
        [this, known](QNetworkReply *reply) {
            if (reply->error() != QNetworkReply::NoError)
                return false;
            const QByteArray data = reply->readAll();
            bool ok = false;
            const SyncFiles docs = parseIndex(data, &ok);
            if (!ok) {
                m_lastError = QStringLiteral("Unreadable root index");
                return false;
            }
            for (auto it = docs.cbegin(); it != docs.cend(); ++it) {
                const QString id = it.key();
                const QString hash = it->hash;
                if (!isUuid(id)) {
                    qCWarning(lcSync) << "skipping non-uuid root entry" << id;
                    continue;
                }
                if (known.contains(hash)) {
                    m_remote.insert(id, SyncDoc{hash, known.value(hash)});
                    continue;
                }
                enqueue(Job{
                    [this, hash, id] { return get(QStringLiteral("/sync/v3/files/") + hash, id + QStringLiteral(".docSchema")); },
                    [this, id, hash](QNetworkReply *r) {
                        if (r->error() != QNetworkReply::NoError)
                            return false;
                        bool ok2 = false;
                        const SyncFiles files = parseIndex(r->readAll(), &ok2);
                        if (!ok2) {
                            m_lastError = QStringLiteral("Unreadable index for %1").arg(id);
                            return false;
                        }
                        if (docHash(files) != hash)
                            qCWarning(lcSync) << "index hash mismatch for" << id << "(kept the server's)";
                        m_remote.insert(id, SyncDoc{hash, files});
                        return true;
                    }});
            }
            return true;
        }});
    m_queueDrained = [this] { resolveAndTransfer(); };
}

void CloudSync::resolveAndTransfer()
{
    m_local = scanLocal(m_deletedLocally);

    QSet<QString> ids;
    for (const SyncTree *t : {&m_prev, &m_local, &m_remote})
        for (auto it = t->cbegin(); it != t->cend(); ++it)
            ids.insert(it.key());

    struct Download { QString name; SyncFile file; };
    QList<Download> downloads;
    QList<QPair<QString, SyncFile>> uploads; // local file -> server
    QStringList conflicts;
    int remoteRemovals = 0;
    int localRemovals = 0;
    QStringList merges; // changed on both sides

    for (const QString &id : std::as_const(ids)) {
        const SyncDoc P = m_prev.value(id), L = m_local.value(id), R = m_remote.value(id);
        const bool hasL = m_local.contains(id), hasR = m_remote.contains(id);
        const QString ph = m_prev.contains(id) ? P.hash : QString();
        const QString lh = hasL ? L.hash : QString();
        const QString rh = hasR ? R.hash : QString();

        bool keep = true;
        SyncFiles fin;
        if (lh == rh) {
            keep = hasR;
            fin = R.files;
        } else if (rh == ph) {           // only local changed
            keep = hasL;
            fin = L.files;
        } else if (lh == ph) {           // only the server changed
            keep = hasR;
            fin = R.files;
        } else if (!hasL) {              // deleted here, changed there: keep theirs
            fin = R.files;
        } else if (!hasR) {              // deleted there, changed here: keep ours
            fin = L.files;
        } else {                         // both changed
            bool mergeable = true;
            for (auto it = L.files.cbegin(); it != L.files.cend(); ++it) {
                const QString p = P.files.value(it.key()).hash, r = R.files.value(it.key()).hash;
                if (R.files.contains(it.key()) && it->hash != r && it->hash != p && r != p && !canMergeSyncedFile(it.key()))
                    mergeable = false;
            }
            if (mergeable) {
                merges.append(id);
                continue;
            }
            // two different PDFs cannot be combined
            QSet<QString> names;
            for (const SyncFiles *f : {&P.files, &L.files, &R.files})
                for (auto it = f->cbegin(); it != f->cend(); ++it)
                    names.insert(it.key());
            bool conflict = false;
            for (const QString &n : std::as_const(names)) {
                const QString p = P.files.value(n).hash, l = L.files.value(n).hash, r = R.files.value(n).hash;
                if (l == r || r == p) {
                    if (L.files.contains(n)) fin.insert(n, L.files.value(n));
                } else if (l == p) {
                    if (R.files.contains(n)) fin.insert(n, R.files.value(n));
                } else {
                    conflict = true;
                    if (R.files.contains(n)) fin.insert(n, R.files.value(n));
                }
            }
            if (conflict)
                conflicts.append(id); // the server's version wins; ours is kept as a copy (below)
        }

        if (!keep) {
            if (hasR)
                ++remoteRemovals;
            if (hasL)
                ++localRemovals;
            if (hasL || m_deletedLocally.contains(id))
                m_removeLocal.insert(id);
            if (hasR)
                m_needRootUpdate = true;
            continue;
        }

        for (auto it = fin.cbegin(); it != fin.cend(); ++it) {
            if (!isSafeRemoteName(id, it.key())) {
                finish(false, QStringLiteral("Refusing unsafe file name from the server: %1").arg(it.key()));
                return;
            }
            const bool localHas = hasL && L.files.value(it.key()).hash == it->hash;
            const bool remoteHas = hasR && R.files.value(it.key()).hash == it->hash;
            if (!localHas)
                downloads.append({it.key(), *it});
            else if (!remoteHas)
                uploads.append({it.key(), *it});
        }
        SyncDoc fd{docHash(fin), fin};
        m_final.insert(id, fd);
        if (!hasR || fd.hash != rh) {
            m_needRootUpdate = true;
            m_pendingIndexes.insert(fd.hash, buildIndex(id, fin, m_schema));
        }
    }

    if (!merges.isEmpty()) {
        mergeDocuments(merges); // writes the merged files here, then starts over to upload them
        return;
    }

    // A sync never wipes a big part of the server in one go: that smells like a lost local folder.
    if (remoteRemovals > 5 && remoteRemovals * 2 > m_remote.size()) {
        finish(false, QStringLiteral("Refusing to remove %1 of %2 documents from the cloud in one sync. "
                                     "Check the library folder; delete %3 to start over.")
                          .arg(remoteRemovals).arg(m_remote.size()).arg(kStateFile));
        return;
    }

    if (localRemovals > 5 && localRemovals * 2 > m_local.size()) {
        finish(false, QStringLiteral("Refusing to remove %1 of %2 local documents because the cloud no longer lists them.")
                          .arg(localRemovals).arg(m_local.size()));
        return;
    }

    // Conflicts: copy our version to a new document before the server's version replaces it.
    const QString root = LibraryStore::instance()->root();
    for (const QString &id : std::as_const(conflicts)) {
        const QString newId = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const SyncDoc L = m_local.value(id);
        for (auto it = L.files.cbegin(); it != L.files.cend(); ++it) {
            const QString to = newId + it.key().mid(id.size());
            QDir().mkpath(QFileInfo(root + QLatin1Char('/') + to).absolutePath());
            QFile::copy(root + QLatin1Char('/') + it.key(), root + QLatin1Char('/') + to);
        }
        QFile mf(root + QLatin1Char('/') + newId + QStringLiteral(".metadata"));
        if (mf.open(QIODevice::ReadOnly)) {
            QJsonObject md = QJsonDocument::fromJson(mf.readAll()).object();
            mf.close();
            md.insert(QStringLiteral("visibleName"),
                      md.value(QStringLiteral("visibleName")).toString() + QCoreApplication::translate("Sync", " (conflict)"));
            md.insert(QStringLiteral("lastModified"), QString::number(QDateTime::currentMSecsSinceEpoch()));
            if (mf.open(QIODevice::WriteOnly | QIODevice::Truncate))
                mf.write(QJsonDocument(md).toJson(QJsonDocument::Compact));
        }
        appendLog(QStringLiteral("conflict on %1: local version copied to %2").arg(id, newId));
        m_pending = true; // upload the copy on the next round
    }

    m_scheduled = downloads.size() + uploads.size();
    m_transferred = 0;
    Q_EMIT progressChanged();
    qCInfo(lcSync) << "resolve:" << downloads.size() << "downloads," << uploads.size() << "uploads,"
                   << m_removeLocal.size() << "local removals," << remoteRemovals << "server removals,"
                   << conflicts.size() << "conflicts";

    for (const Download &d : std::as_const(downloads)) {
        enqueue(Job{
            [this, d] { return get(QStringLiteral("/sync/v3/files/") + d.file.hash, d.name); },
            [this, d, root](QNetworkReply *reply) {
                if (reply->error() != QNetworkReply::NoError) {
                    m_lastError = QStringLiteral("Download of %1 failed: %2").arg(d.name, reply->errorString());
                    return false;
                }
                const QByteArray data = reply->readAll();
                if (sha256Hex(data) != d.file.hash) {
                    m_lastError = QStringLiteral("Downloaded %1 doesn't match its hash").arg(d.name);
                    return false;
                }
                const QString path = root + QLatin1Char('/') + d.name;
                // edited here since the scan: leave it, the next run merges the two
                const QString scanned = m_local.value(d.name.left(36)).files.value(d.name).hash;
                if (!scanned.isEmpty() && fileHash(path) != scanned) {
                    m_lastError = QStringLiteral("%1 changed during sync").arg(d.name);
                    m_pending = true;
                    return false;
                }
                QDir().mkpath(QFileInfo(path).absolutePath());
                QSaveFile f(path);
                if (!f.open(QIODevice::WriteOnly) || f.write(data) != data.size() || !f.commit()) {
                    m_lastError = QStringLiteral("Can't write %1").arg(path);
                    return false;
                }
                const QFileInfo fi(path);
                m_hashCache.insert(d.name, CacheEntry{fi.size(), fi.lastModified().toMSecsSinceEpoch(), d.file.hash});
                ++m_transferred;
                Q_EMIT progressChanged();
                return true;
            }});
    }
    for (const auto &u : std::as_const(uploads)) {
        const QString name = u.first;
        const SyncFile file = u.second;
        enqueue(Job{
            [this, name, file, root]() -> QNetworkReply * {
                QFile f(root + QLatin1Char('/') + name);
                QByteArray data;
                if (f.open(QIODevice::ReadOnly))
                    data = f.readAll();
                if (sha256Hex(data) != file.hash) {
                    // changed while we were syncing: send nothing now, the next round picks it up
                    m_lastError = QStringLiteral("%1 changed during sync").arg(name);
                    m_pending = true;
                    return nullptr;
                }
                return put(QStringLiteral("/sync/v3/files/") + file.hash, data, name);
            },
            [this, name](QNetworkReply *reply) {
                if (reply->error() != QNetworkReply::NoError) {
                    m_lastError = QStringLiteral("Upload of %1 failed: %2 %3").arg(name, reply->errorString(),
                                                                                    QString::fromUtf8(reply->readAll().left(200)));
                    return false;
                }
                ++m_transferred;
                Q_EMIT progressChanged();
                return true;
            }});
    }
    if (m_queue.isEmpty() && m_inFlight == 0)
        uploadIndexesAndRoot();
    else
        m_queueDrained = [this] { uploadIndexesAndRoot(); };
}

QString CloudSync::fileHash(const QString &path) const
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? sha256Hex(f.readAll()) : QString();
}

void CloudSync::mergeDocuments(const QStringList &ids)
{
    const QString root = LibraryStore::instance()->root();
    const QString bases = root + QLatin1Char('/') + kBaseDir + QLatin1Char('/');
    auto blobs = std::make_shared<QHash<QString, QByteArray>>();
    auto fetch = [this, blobs](const QString &name, const QString &hash, bool required) {
        enqueue(Job{
            [this, name, hash] { return get(QStringLiteral("/sync/v3/files/") + hash, name); },
            [this, blobs, name, hash, required](QNetworkReply *reply) {
                const QByteArray data = reply->readAll();
                if (reply->error() == QNetworkReply::NoError && sha256Hex(data) == hash) {
                    blobs->insert(hash, data);
                    return true;
                }
                if (required)
                    m_lastError = QStringLiteral("Download of %1 failed: %2").arg(name, reply->errorString());
                return !required;
            }});
    };
    auto apply = [this, ids, blobs, root, bases] {
        auto read = [](const QString &path) {
            QFile f(path);
            return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
        };
        for (const QString &id : ids) {
            const SyncDoc P = m_prev.value(id), L = m_local.value(id), R = m_remote.value(id);
            QSet<QString> names;
            for (const SyncFiles *f : {&L.files, &R.files})
                for (auto it = f->cbegin(); it != f->cend(); ++it)
                    names.insert(it.key());
            bool complete = true;
            for (const QString &n : std::as_const(names)) {
                if (!isSafeRemoteName(id, n)) {
                    finish(false, QStringLiteral("Refusing unsafe file name from the server: %1").arg(n));
                    return;
                }
                const QString p = P.files.value(n).hash, l = L.files.value(n).hash, r = R.files.value(n).hash;
                const QString path = root + QLatin1Char('/') + n;
                if (l == r || r == p)
                    continue; // ours stands
                const QByteArray local = read(path);
                if (!l.isEmpty() && sha256Hex(local) != l) {
                    complete = false; // edited this very moment: merged in the next run, from the same base
                    continue;
                }
                if (r.isEmpty()) {
                    if (l == p)
                        QFile::remove(path);
                    continue;
                }
                QByteArray data = blobs->value(r);
                if (!l.isEmpty() && l != p) {
                    QByteArray base = blobs->value(p);
                    if (base.isEmpty() && !p.isEmpty())
                        base = read(bases + p);
                    data = mergeSyncedFile(n, base, local, data);
                    appendLog(QStringLiteral("merged %1").arg(n));
                }
                QDir().mkpath(QFileInfo(path).absolutePath());
                QSaveFile f(path);
                if (!f.open(QIODevice::WriteOnly) || f.write(data) != data.size() || !f.commit()) {
                    finish(false, QStringLiteral("Can't write %1").arg(path));
                    return;
                }
            }
            // from here on the server's version is the common base, and ours differs from it
            QDir().mkpath(bases);
            for (auto it = R.files.cbegin(); it != R.files.cend(); ++it) {
                if (!blobs->contains(it->hash))
                    continue;
                QSaveFile f(bases + it->hash);
                if (f.open(QIODevice::WriteOnly) && f.write(blobs->value(it->hash)) >= 0)
                    f.commit();
            }
            if (complete)
                m_prev.insert(id, R);
        }
        m_restarts = 0;
        retryFromScratch();
    };
    for (const QString &id : ids) {
        const SyncDoc P = m_prev.value(id), L = m_local.value(id), R = m_remote.value(id);
        for (auto it = R.files.cbegin(); it != R.files.cend(); ++it) {
            const QString n = it.key(), p = P.files.value(n).hash, l = L.files.value(n).hash;
            if (it->hash == l || it->hash == p || !isSafeRemoteName(id, n))
                continue;
            fetch(n, it->hash, true);
            if (!l.isEmpty() && l != p && !p.isEmpty() && !QFileInfo::exists(bases + p))
                fetch(n, p, false);
        }
    }
    if (m_queue.isEmpty() && m_inFlight == 0)
        apply();
    else
        m_queueDrained = apply;
}

// Keeps a copy of what was just synced, so a later change on both sides can be merged.
void CloudSync::saveBases()
{
    const QString root = LibraryStore::instance()->root();
    const QDir bases(root + QLatin1Char('/') + kBaseDir);
    QDir().mkpath(bases.path());
    QSet<QString> wanted;
    for (const SyncDoc &d : std::as_const(m_final)) {
        for (auto it = d.files.cbegin(); it != d.files.cend(); ++it) {
            const QString &n = it.key();
            if (!n.endsWith(QLatin1String(".rm")) && !n.endsWith(QLatin1String(".content"))
                && !n.endsWith(QLatin1String(".metadata")))
                continue;
            wanted.insert(it->hash);
            if (!bases.exists(it->hash) && fileHash(root + QLatin1Char('/') + n) == it->hash)
                QFile::copy(root + QLatin1Char('/') + n, bases.filePath(it->hash));
        }
    }
    for (const QString &f : bases.entryList(QDir::Files))
        if (!wanted.contains(f))
            QFile::remove(bases.filePath(f));
}

void CloudSync::applyLocalDeletes()
{
    const QString root = LibraryStore::instance()->root();
    const QDir dir(root);
    // files the final tree no longer has
    for (auto it = m_final.cbegin(); it != m_final.cend(); ++it) {
        const SyncDoc L = m_local.value(it.key());
        for (auto f = L.files.cbegin(); f != L.files.cend(); ++f)
            if (!it->files.contains(f.key()))
                QFile::remove(dir.filePath(f.key()));
    }
    // whole documents
    for (const QString &id : std::as_const(m_removeLocal)) {
        for (const char *ext : {".metadata", ".content", ".pagedata", ".pdf", ".epub", ".local"})
            QFile::remove(dir.filePath(id + QLatin1String(ext)));
        for (const char *sub : {"", ".thumbnails", ".highlights", ".textconversion", ".cache"}) {
            QDir d(dir.filePath(id + QLatin1String(sub)));
            if (d.exists() && isUuid(id))
                d.removeRecursively();
        }
    }
}

void CloudSync::uploadIndexesAndRoot()
{
    // Everything the final tree needs is on disk now; remove what it doesn't have.
    applyLocalDeletes();

    if (!m_needRootUpdate) {
        finish(true);
        return;
    }
    for (auto it = m_pendingIndexes.cbegin(); it != m_pendingIndexes.cend(); ++it) {
        const QString hash = it.key();
        const QByteArray data = it.value();
        QString id;
        for (auto f = m_final.cbegin(); f != m_final.cend(); ++f)
            if (f->hash == hash)
                id = f.key();
        enqueue(Job{
            [this, hash, data, id] { return put(QStringLiteral("/sync/v3/files/") + hash, data, id + QStringLiteral(".docSchema")); },
            [this, id](QNetworkReply *reply) {
                if (reply->error() != QNetworkReply::NoError) {
                    m_lastError = QStringLiteral("Upload of the index of %1 failed: %2").arg(id, reply->errorString());
                    return false;
                }
                return true;
            }});
    }
    QStringList docHashes;
    for (const SyncDoc &d : std::as_const(m_final))
        docHashes.append(d.hash);
    const QString rootHash = hashOfHashes(docHashes);
    const QByteArray rootIndex = buildRootIndex(m_final, m_schema);
    // The root index refers to the document indexes, so it goes up only after all of them.
    auto uploadRootIndex = [this, rootHash, rootIndex] {
        enqueue(Job{
            [this, rootHash, rootIndex] { return put(QStringLiteral("/sync/v3/files/") + rootHash, rootIndex, QStringLiteral("root.docSchema")); },
            [this](QNetworkReply *reply) {
                if (reply->error() != QNetworkReply::NoError) {
                    m_lastError = QStringLiteral("Upload of the root index failed: %1 %2")
                                      .arg(reply->errorString(), QString::fromUtf8(reply->readAll().left(200)));
                    return false;
                }
                return true;
            }});
        m_queueDrained = [this, rootHash] {
            m_remoteRoot = rootHash; // what we are about to publish
            putRoot();
        };
    };
    if (m_queue.isEmpty() && m_inFlight == 0)
        uploadRootIndex();
    else
        m_queueDrained = uploadRootIndex;
}

void CloudSync::putRoot()
{
    const QString oldRoot = m_readRoot;
    // written by hand: generations are 16-digit integers and must not pass through a double
    const QByteArray body = QStringLiteral("{\"hash\":\"%1\",\"generation\":%2,\"broadcast\":true}")
                                .arg(m_remoteRoot).arg(m_remoteGeneration).toUtf8();
    QNetworkReply *reply = put(QStringLiteral("/sync/v3/root"), body, {});
    connect(reply, &QNetworkReply::finished, this, [this, reply, oldRoot] {
        reply->deleteLater();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray data = reply->readAll();
        if (status == 412 || status == 409) { // someone else synced in between: start over
            qCInfo(lcSync) << "root changed on the server during sync, restarting";
            retryFromScratch();
            return;
        }
        if (reply->error() != QNetworkReply::NoError) {
            finish(false, QStringLiteral("Updating the cloud root failed: %1 %2").arg(reply->errorString(), QString::fromUtf8(data.left(200))));
            return;
        }
        const QJsonObject o = QJsonDocument::fromJson(data).object();
        m_remoteGeneration = o.value(QStringLiteral("generation")).toInteger(m_remoteGeneration + 1);
        appendLog(QStringLiteral("root %1 -> %2 (generation %3)").arg(oldRoot, m_remoteRoot).arg(m_remoteGeneration));
        finish(true);
    });
}

void CloudSync::retryFromScratch()
{
    m_running = false;
    if (++m_restarts > 3) {
        m_restarts = 0;
        finish(false, QStringLiteral("The cloud kept changing during sync"));
        return;
    }
    start();
}

void CloudSync::finish(bool ok, const QString &error)
{
    m_queue.clear();
    m_queueDrained = nullptr;
    ++m_runId; // stale retries of this run are dropped
    m_retrying = 0;
    if (ok) {
        m_prev = m_final;
        m_prevRoot = m_remoteRoot;
        m_prevGeneration = m_remoteGeneration;
        saveBases();
        m_lastSyncMs = QDateTime::currentMSecsSinceEpoch();
        m_restarts = 0;
        m_triedFallbackHost = false;
    }
    if (ok || !m_local.isEmpty())
        saveState();
    m_running = false;
    m_aborting = false;
    m_failed = !ok;
    m_lastError = error;
    if (!ok)
        qCWarning(lcSync) << "sync failed:" << error;
    else
        qCInfo(lcSync) << "sync done, root" << m_prevRoot << "generation" << m_prevGeneration << m_transferred << "transfers";
    if (ok && (m_transferred > 0 || !m_removeLocal.isEmpty())) {
        m_selfReload = true;
        LibraryStore::instance()->reload();
        m_selfReload = false;
    }
    m_local.clear();
    Q_EMIT statusChanged(ok ? Done : Failed, error);
    Q_EMIT progressChanged();
    Q_EMIT filesChanged(); // open pages look for a newer version of themselves
    if (m_pending)
        requestSync(ok ? 100 : error.endsWith(QLatin1String("changed during sync")) ? 300 : 30000);
}

void CloudSync::check(std::function<void(bool, const QString &)> done)
{
    if (!available()) {
        done(false, QCoreApplication::translate("CheckSyncDialog", "You're not logged in."));
        return;
    }
    if (m_host.isEmpty())
        m_host = Session::instance()->storageHost();
    QNetworkReply *reply = get(QStringLiteral("/sync/v4/root"));
    connect(reply, &QNetworkReply::finished, this, [this, reply, done] {
        reply->deleteLater();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (reply->error() != QNetworkReply::NoError && status != 404) {
            done(false, QStringLiteral("%1 (HTTP %2)").arg(reply->errorString()).arg(status));
            return;
        }
        QString detail;
        if (m_failed)
            detail = QCoreApplication::translate("CheckSyncDialog", "The cloud is reachable, but the last sync failed: %1").arg(m_lastError);
        else if (m_lastSyncMs > 0)
            detail = QCoreApplication::translate("CheckSyncDialog", "Last synced %1.")
                         .arg(QLocale().toString(QDateTime::fromMSecsSinceEpoch(m_lastSyncMs), QLocale::ShortFormat));
        else
            detail = QCoreApplication::translate("CheckSyncDialog", "The cloud is reachable.");
        done(!m_failed, detail);
        requestSync();
    });
}

} // namespace backend
