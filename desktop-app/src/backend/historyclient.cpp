#include "historyclient.h"

#include "cloudsync.h"
#include "librarystore.h"
#include "scenerender.h"
#include "session.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QNetworkRequest>

namespace backend {

namespace {

QNetworkRequest request(const QString &path)
{
    // the host may carry a scheme (http://127.0.0.1:8099) for local test servers
    const QString host = Session::instance()->storageHost();
    QNetworkRequest req(QUrl((host.contains(QLatin1String("://")) ? host : QStringLiteral("https://") + host) + path));
    req.setRawHeader("Authorization", "Bearer " + Session::instance()->userToken().toUtf8());
    req.setRawHeader("User-Agent", "reMarkablyLocal/" + QCoreApplication::applicationVersion().toUtf8());
    req.setTransferTimeout(60000);
    return req;
}

QString describe(QNetworkReply *reply)
{
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status == 401)
        return HistoryClient::tr("The server did not accept the login. Sync once and try again.");
    if (status == 404)
        return HistoryClient::tr("This server has no version history.");
    if (status == 409)
        return QString::fromUtf8(reply->readAll());
    return reply->errorString();
}

} // namespace

HistoryClient *HistoryClient::instance()
{
    static HistoryClient *client = new HistoryClient(qApp);
    return client;
}

HistoryClient::HistoryClient(QObject *parent) : QObject(parent)
{
    connect(Session::instance(), &Session::userTokenChanged, this, &HistoryClient::availableChanged);
}

bool HistoryClient::available() const
{
    return !Session::instance()->cloudOverride().isEmpty() && !Session::instance()->userToken().isEmpty();
}

void HistoryClient::fail(const QString &message)
{
    m_busy = false;
    m_error = message;
    Q_EMIT changed();
}

void HistoryClient::load(const QString &documentId, int page)
{
    m_document = documentId;
    m_selected.clear();
    m_pageIds.clear();
    m_preview.clear();
    m_page = page;
    ++m_previewRequest;
    Q_EMIT previewChanged();
    m_versions.clear();
    m_error.clear();
    m_busy = true;
    const int id = ++m_request;
    Q_EMIT changed();
    showOpenPage();

    QNetworkReply *reply = Session::instance()->network()->get(
        request(QStringLiteral("/history/v1/documents/") + documentId));
    connect(reply, &QNetworkReply::finished, this, [this, reply, id] {
        reply->deleteLater();
        if (id != m_request)
            return;
        if (reply->error() != QNetworkReply::NoError)
            return fail(describe(reply));
        m_versions = QJsonDocument::fromJson(reply->readAll()).object()
                         .value(QStringLiteral("versions")).toArray().toVariantList();
        m_busy = false;
        Q_EMIT changed();
        if (!m_versions.isEmpty())
            select(m_versions.first().toMap().value(QStringLiteral("generation")).toString());
    });
}

// The page as it is on this computer, so that the paper stays in sight while the server is asked.
void HistoryClient::showOpenPage()
{
    const EntryData *entry = LibraryStore::instance()->entry(m_document);
    if (!entry)
        return;
    m_pageIds = entry->pageIds;
    paint(render::resolvePage(m_document, m_page));
}

bool HistoryClient::paint(const render::PageSource &source)
{
    if (!source.valid || source.paperSize.isEmpty())
        return false;
    const int width = 1404;
    const QImage image = render::renderPage(source, QSize(width, qRound(width * source.paperSize.height() / source.paperSize.width())));
    // a new name each time, or the view would keep the picture it already has
    const QString out = m_cache.filePath(QStringLiteral("page-%1.png").arg(++m_picture));
    if (image.isNull() || !image.save(out))
        return false;
    m_preview = QUrl::fromLocalFile(out);
    Q_EMIT previewChanged();
    return true;
}

void HistoryClient::previewFailed(const QString &message)
{
    m_previewBusy = false;
    m_preview.clear();
    Q_EMIT previewChanged();
    fail(message);
}

void HistoryClient::fetch(const QString &hash, std::function<void(const QString &)> done)
{
    const QString path = m_cache.filePath(hash);
    if (QFile::exists(path))
        return done(path);
    // most files of most versions are the ones already on this computer: no need to download those
    QFile own(LibraryStore::instance()->filePath(m_document, m_files.key(hash)));
    QCryptographicHash sum(QCryptographicHash::Sha256);
    if (own.open(QIODevice::ReadOnly) && sum.addData(&own) && sum.result().toHex() == hash.toLatin1()
        && own.copy(path))
        return done(path);
    const int id = m_previewRequest;
    QNetworkReply *reply = Session::instance()->network()->get(request(QStringLiteral("/sync/v3/files/") + hash));
    connect(reply, &QNetworkReply::finished, this, [this, reply, id, hash, path, done] {
        reply->deleteLater();
        if (id != m_previewRequest)
            return;
        if (reply->error() != QNetworkReply::NoError)
            return previewFailed(describe(reply));
        const QByteArray data = reply->readAll();
        if (QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex() != hash.toLatin1())
            return previewFailed(tr("The server sent a damaged file."));
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size())
            return previewFailed(file.errorString());
        file.close();
        done(path);
    });
}

void HistoryClient::select(const QString &generation)
{
    m_selected = generation;
    m_previewBusy = true;
    const int id = ++m_previewRequest;
    Q_EMIT previewChanged();

    QNetworkReply *reply = Session::instance()->network()->get(
        request(QStringLiteral("/history/v1/documents/%1/%2").arg(m_document, generation)));
    connect(reply, &QNetworkReply::finished, this, [this, reply, id] {
        reply->deleteLater();
        if (id != m_previewRequest)
            return;
        if (reply->error() != QNetworkReply::NoError)
            return previewFailed(describe(reply));
        openVersion(QJsonDocument::fromJson(reply->readAll()).object().value(QStringLiteral("files")).toArray());
    });
}

void HistoryClient::openVersion(const QJsonArray &files)
{
    // the page being looked at stays the same across versions where it exists
    const QString pageId = m_pageIds.value(m_page);
    m_files.clear();
    for (const QJsonValue &value : files) {
        const QJsonObject file = value.toObject();
        const QString name = file.value(QStringLiteral("name")).toString();
        if (name.startsWith(m_document))
            m_files.insert(name.mid(m_document.size()), file.value(QStringLiteral("hash")).toString());
    }
    const QString content = m_files.value(QStringLiteral(".content"));
    if (content.isEmpty())
        return previewFailed(tr("This version cannot be shown."));
    fetch(content, [this, pageId](const QString &path) {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly))
            return previewFailed(file.errorString());
        m_content = QJsonDocument::fromJson(file.readAll()).object();
        m_fileType = m_content.value(QStringLiteral("fileType")).toString();
        if (m_fileType.isEmpty())
            m_fileType = QStringLiteral("notebook");
        m_pageIds = pageIdsOf(m_content);
        const int same = pageId.isEmpty() ? -1 : m_pageIds.indexOf(pageId);
        m_page = same >= 0 ? same : qBound(0, m_page, qMax(0, int(m_pageIds.size()) - 1));
        drawPage();
    });
}

void HistoryClient::showPage(int page)
{
    if (m_selected.isEmpty() || page < 0 || page >= m_pageIds.size() || page == m_page)
        return;
    m_page = page;
    m_previewBusy = true;
    ++m_previewRequest;
    Q_EMIT previewChanged();
    drawPage();
}

void HistoryClient::drawPage()
{
    // fetch what the page needs, one file at a time, then paint it
    QStringList wanted{QStringLiteral(".pagedata"), QStringLiteral("/") + m_pageIds.value(m_page) + QStringLiteral(".rm")};
    if (m_fileType == QLatin1String("pdf") || m_fileType == QLatin1String("epub"))
        wanted << QLatin1Char('.') + m_fileType;
    for (const QString &name : std::as_const(wanted)) {
        const QString hash = m_files.value(name);
        if (!hash.isEmpty() && !QFile::exists(m_cache.filePath(hash)))
            return fetch(hash, [this](const QString &) { drawPage(); });
    }

    EntryData entry;
    entry.id = m_document;
    entry.fileType = m_fileType;
    entry.content = m_content;
    entry.pageIds = m_pageIds;
    const render::PageSource source = render::resolveEntry(entry, [this](const QString &suffix) {
        const QString hash = m_files.value(suffix);
        return m_cache.filePath(hash.isEmpty() ? QStringLiteral("missing") : hash);
    }, m_page);
    m_previewBusy = false;
    if (!paint(source))
        return previewFailed(tr("This version cannot be shown."));
}

void HistoryClient::restore(const QString &generation, bool copy)
{
    if (m_busy || !available())
        return;
    m_busy = true;
    m_error.clear();
    Q_EMIT changed();

    auto *guard = new QObject(this);
    connect(CloudSync::instance(), &CloudSync::statusChanged, guard,
            [this, guard, generation, copy](int status, const QString &detail) {
                if (status != CloudSync::Done && status != CloudSync::Failed)
                    return;
                guard->deleteLater();
                guard->disconnect();
                CloudSync::instance()->disconnect(guard);
                if (status == CloudSync::Failed)
                    return fail(tr("Could not sync first: %1").arg(detail));
                sendRestore(generation, copy);
            });
    CloudSync::instance()->requestSync(0);
}

void HistoryClient::sendRestore(const QString &generation, bool copy)
{
    QNetworkRequest req = request(QStringLiteral("/history/v1/restore"));
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    const QJsonObject body{{QStringLiteral("document"), m_document},
                           {QStringLiteral("generation"), generation},
                           {QStringLiteral("copy"), copy}};
    QNetworkReply *reply = Session::instance()->network()->post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError)
            return fail(describe(reply));
        m_busy = false;
        Q_EMIT changed();
        Q_EMIT restored();
        CloudSync::instance()->requestSync(0);
    });
}

} // namespace backend
