#include "screenshare.h"

#include "cloudsync.h"
#include "session.h"

#include <QCoreApplication>
#include <QJsonDocument>
#include <QLoggingCategory>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QPainter>
#include <QUrl>
#include <QtEndian>

#include <cstring>
#include <zlib.h>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

Q_LOGGING_CATEGORY(lcShare, "rm.screenshare")

using backend::Session;

namespace screenshare {

// ---------------------------------------------------------------------------------------------
// stream: u8 message type, big-endian fields
//   0   frame update: u16 rectangles, u32 length, zlib{ per rectangle: u16 x y w h, u32 length, RGB565 pixels }
//   100 pointer: u16 x, u16 y
//   101 the tablet stops sharing
//   102 rotation: version 1: u8 (1 = upright, else 270); any other version: i32 degrees
//   103 ping, no payload (the tablet sends them while the screen is still)
//   104 server hello: u16 version, u16 width, u16 height

QByteArray Stream::greeting()
{
    QByteArray out("reMarkable");
    char version[4];
    qToBigEndian<qint32>(2, version);
    out.append(version, 4);
    return out;
}

void Stream::reset()
{
    m_buffer.clear();
    frame = QImage();
    error.clear();
    m_version = 1;
}

Stream::Result Stream::feed(const QByteArray &data)
{
    m_buffer.append(data);
    const auto u16 = [this](int at) { return int(qFromBigEndian<quint16>(m_buffer.constData() + at)); };
    const auto u32 = [this](int at) { return qFromBigEndian<quint32>(m_buffer.constData() + at); };
    while (!m_buffer.isEmpty()) {
        const quint8 type = quint8(m_buffer.at(0));
        const qsizetype have = m_buffer.size();
        qsizetype used = 0;
        if (type == 0) {
            if (have < 7)
                break;
            const quint32 length = u32(3);
            if (length > 64u * 1024 * 1024) {
                error = QStringLiteral("oversized frame update");
                return Result::Error;
            }
            if (have < 7 + qsizetype(length))
                break;
            if (!applyUpdate(m_buffer.mid(7, length), u16(1)))
                return Result::Error;
            used = 7 + length;
        } else if (type == 100) {
            if (have < 5)
                break;
            if (cursor)
                cursor(QPoint(u16(1), u16(3)));
            used = 5;
        } else if (type == 101) {
            return Result::Shutdown;
        } else if (type == 102) {
            const int need = m_version == 1 ? 2 : 5;
            if (have < need)
                break;
            if (rotation)
                rotation(m_version == 1 ? (m_buffer.at(1) == 1 ? 0 : 270) : int(u32(1)));
            used = need;
        } else if (type == 103) {
            used = 1; // ping
        } else if (type == 104) {
            if (have < 7)
                break;
            m_version = u16(1); // a Paper Pro / 3.x tablet says 0 and sends the rotation as i32
            const int w = u16(3), h = u16(5);
            if (w <= 0 || h <= 0 || w > 8192 || h > 8192) {
                error = QStringLiteral("bad screen size");
                return Result::Error;
            }
            frame = QImage(w, h, QImage::Format_RGB16);
            frame.fill(Qt::white);
            if (sizeChanged)
                sizeChanged();
            used = 7;
        } else {
            error = QStringLiteral("unknown message %1").arg(type);
            return Result::Error;
        }
        m_buffer.remove(0, used);
    }
    return Result::Ok;
}

// Each update is its own zlib stream, flushed but not necessarily terminated, so qUncompress cannot read it.
static QByteArray inflateBlock(const QByteArray &input, qsizetype limit)
{
    z_stream z = {};
    if (inflateInit(&z) != Z_OK)
        return {};
    z.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(input.constData()));
    z.avail_in = uInt(input.size());
    QByteArray out;
    char chunk[65536];
    int status = Z_OK;
    do {
        z.next_out = reinterpret_cast<Bytef *>(chunk);
        z.avail_out = sizeof chunk;
        status = inflate(&z, Z_SYNC_FLUSH);
        out.append(chunk, qsizetype(sizeof chunk - z.avail_out));
    } while (status == Z_OK && z.avail_out == 0 && out.size() <= limit);
    inflateEnd(&z);
    const bool ok = (status == Z_OK || status == Z_STREAM_END || status == Z_BUF_ERROR) && z.avail_in == 0
        && out.size() <= limit;
    return ok ? out : QByteArray();
}

bool Stream::applyUpdate(const QByteArray &compressed, int count)
{
    const QByteArray data = inflateBlock(compressed, frame.sizeInBytes() + 12 * qsizetype(count));
    if (data.isEmpty() && count > 0) {
        error = QStringLiteral("could not inflate frame update");
        return false;
    }
    QRect dirty;
    qsizetype at = 0;
    for (int i = 0; i < count; ++i) {
        if (data.size() - at < 12) {
            error = QStringLiteral("truncated rectangle header");
            return false;
        }
        const char *p = data.constData() + at;
        const int x = qFromBigEndian<quint16>(p), y = qFromBigEndian<quint16>(p + 2);
        const int w = qFromBigEndian<quint16>(p + 4), h = qFromBigEndian<quint16>(p + 6);
        const quint32 length = qFromBigEndian<quint32>(p + 8);
        at += 12;
        if (x + w > frame.width() || y + h > frame.height() || qsizetype(length) > data.size() - at
            || qsizetype(w) * h * 2 > qsizetype(length)) {
            error = QStringLiteral("rectangle outside the screen");
            return false;
        }
        for (int row = 0; row < h; ++row)
            std::memcpy(frame.scanLine(y + row) + x * 2, data.constData() + at + qsizetype(row) * w * 2, size_t(w) * 2);
        at += length;
        dirty |= QRect(x, y, w, h);
    }
    if (updated)
        updated(dirty);
    return true;
}

// ---------------------------------------------------------------------------------------------
// libdatachannel C API (only what is used here)

namespace {

struct RtcConfiguration {
    const char **iceServers;
    int iceServersCount;
    char rest[256]; // further options, all zero = defaults
};

struct Rtc {
    int (*createPeerConnection)(const RtcConfiguration *);
    void (*setUserPointer)(int, void *);
    int (*setLocalDescriptionCallback)(int, void (*)(int, const char *, const char *, void *));
    int (*setLocalCandidateCallback)(int, void (*)(int, const char *, const char *, void *));
    int (*setStateChangeCallback)(int, void (*)(int, int, void *));
    int (*setDataChannelCallback)(int, void (*)(int, int, void *));
    int (*setOpenCallback)(int, void (*)(int, void *));
    int (*setClosedCallback)(int, void (*)(int, void *));
    int (*setMessageCallback)(int, void (*)(int, const char *, int, void *));
    int (*setRemoteDescription)(int, const char *, const char *);
    int (*addRemoteCandidate)(int, const char *, const char *);
    int (*sendMessage)(int, const char *, int);
    int (*deleteDataChannel)(int);
    int (*deletePeerConnection)(int);
    bool ready = false;
};

Rtc *rtc()
{
    static Rtc api;
    static bool tried = false;
    if (tried)
        return api.ready ? &api : nullptr;
    tried = true;
#ifdef Q_OS_WIN
    const QStringList paths{qEnvironmentVariable("RM_DATACHANNEL_DLL"),
                            QCoreApplication::applicationDirPath() + QStringLiteral("/datachannel.dll"),
                            qEnvironmentVariable("ProgramFiles", QStringLiteral("C:/Program Files"))
                                + QStringLiteral("/reMarkable/datachannel.dll")};
    HMODULE module = nullptr;
    for (const QString &path : paths) {
        if (path.isEmpty())
            continue;
        const std::wstring native = QString(path).replace(QLatin1Char('/'), QLatin1Char('\\')).toStdWString();
        // its own OpenSSL libraries sit next to it
        module = LoadLibraryExW(native.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (module)
            break;
    }
    if (!module) {
        qCWarning(lcShare) << "datachannel.dll not found (install the official reMarkable app or set RM_DATACHANNEL_DLL)";
        return nullptr;
    }
    bool ok = true;
    const auto load = [module, &ok](auto &fn, const char *name) {
        fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(
            reinterpret_cast<void *>(GetProcAddress(module, name)));
        ok = ok && fn;
    };
    load(api.createPeerConnection, "rtcCreatePeerConnection");
    load(api.setUserPointer, "rtcSetUserPointer");
    load(api.setLocalDescriptionCallback, "rtcSetLocalDescriptionCallback");
    load(api.setLocalCandidateCallback, "rtcSetLocalCandidateCallback");
    load(api.setStateChangeCallback, "rtcSetStateChangeCallback");
    load(api.setDataChannelCallback, "rtcSetDataChannelCallback");
    load(api.setOpenCallback, "rtcSetOpenCallback");
    load(api.setClosedCallback, "rtcSetClosedCallback");
    load(api.setMessageCallback, "rtcSetMessageCallback");
    load(api.setRemoteDescription, "rtcSetRemoteDescription");
    load(api.addRemoteCandidate, "rtcAddRemoteCandidate");
    load(api.sendMessage, "rtcSendMessage");
    load(api.deleteDataChannel, "rtcDeleteDataChannel");
    load(api.deletePeerConnection, "rtcDeletePeerConnection");
    api.ready = ok;
#endif
    return api.ready ? &api : nullptr;
}

// The callbacks run on the library's threads: each carries the facade and the session it belongs to.
struct Context {
    ClientFacade *facade;
    int session;
};

template <typename F>
void onMain(void *pointer, F fn)
{
    if (!pointer)
        return;
    const Context context = *static_cast<Context *>(pointer);
    QMetaObject::invokeMethod(
        context.facade, [context, fn] { fn(context.facade, context.session); }, Qt::QueuedConnection);
}

void descriptionCallback(int, const char *sdp, const char *type, void *p)
{
    const QString s = QString::fromUtf8(sdp), t = QString::fromUtf8(type);
    onMain(p, [s, t](ClientFacade *f, int session) { f->onLocalDescription(session, t, s); });
}
void candidateCallback(int, const char *candidate, const char *mid, void *p)
{
    const QString c = QString::fromUtf8(candidate), m = QString::fromUtf8(mid);
    onMain(p, [c, m](ClientFacade *f, int session) { f->onLocalCandidate(session, c, m); });
}
void stateCallback(int, int state, void *p)
{
    onMain(p, [state](ClientFacade *f, int session) { f->onPeerState(session, state); });
}
void openCallback(int id, void *p)
{
    onMain(p, [id](ClientFacade *f, int session) { f->onChannelOpen(session, id); });
}
void closedCallback(int, void *p)
{
    onMain(p, [](ClientFacade *f, int session) { f->onChannelClosed(session); });
}
void messageCallback(int, const char *message, int size, void *p)
{
    const QByteArray data = size >= 0 ? QByteArray(message, size) : QByteArray(message);
    onMain(p, [data](ClientFacade *f, int session) { f->onChannelData(session, data); });
}
void channelCallback(int, int channel, void *p)
{
    // set the handlers here, on the library thread, so no data is lost before the main thread runs
    if (Rtc *api = rtc()) {
        api->setUserPointer(channel, p);
        api->setClosedCallback(channel, closedCallback);
        api->setMessageCallback(channel, messageCallback);
        api->setOpenCallback(channel, openCallback);
    }
    onMain(p, [channel](ClientFacade *f, int session) { f->onChannel(session, channel); });
}

QString apiUrl(const QString &path)
{
    QString host = Session::instance()->storageHost();
    if (!host.contains(QLatin1String("://")))
        host.prepend(QLatin1String("https://"));
    return host + QStringLiteral("/screenshare/v1") + path;
}

} // namespace

// ---------------------------------------------------------------------------------------------
// ClientFacade

ClientFacade::ClientFacade(QObject *parent) : QObject(parent)
{
    m_keepAlive.setInterval(10000);
    connect(&m_keepAlive, &QTimer::timeout, this, [this] {
        post(QStringLiteral("/rooms/%1/keepalive").arg(m_roomId), {});
    });
    m_negotiation.setSingleShot(true);
    m_negotiation.setInterval(30000);
    connect(&m_negotiation, &QTimer::timeout, this, [this] { fail(QStringLiteral("negotiation timed out")); });
    m_silence.setSingleShot(true);
    m_silence.setInterval(20000); // as the original: pings keep a live share talking
    connect(&m_silence, &QTimer::timeout, this, [this] { fail(QStringLiteral("the tablet stopped answering")); });
    connect(backend::CloudSync::instance(), &backend::CloudSync::notification, this, &ClientFacade::onNotification);
    m_stream.sizeChanged = [this] { Q_EMIT framebufferSizeChanged(); };
    m_stream.updated = [this](const QRect &r) { Q_EMIT framebufferUpdated(r); };
    m_stream.cursor = [this](const QPoint &p) { Q_EMIT cursorUpdated(p); };
    m_stream.rotation = [this](int degrees) { setRotation(degrees); };
}

ClientFacade::~ClientFacade()
{
    closePeer();
}

void ClientFacade::setRotation(int value)
{
    if (m_rotation == value)
        return;
    m_rotation = value;
    Q_EMIT rotationChanged(value);
}

void ClientFacade::post(const QString &path, const QJsonObject &body,
                        std::function<void(int, const QJsonObject &)> done)
{
    QNetworkRequest req{QUrl(apiUrl(path))};
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    req.setRawHeader("Authorization", "Bearer " + Session::instance()->userToken().toUtf8());
    req.setTransferTimeout(20000);
    QNetworkReply *reply = Session::instance()->network()->post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
    const int session = m_session;
    connect(reply, &QNetworkReply::finished, this, [this, reply, session, path, done] {
        reply->deleteLater();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status < 200 || status >= 300)
            qCWarning(lcShare) << "request failed" << path.section(QLatin1Char('/'), -1) << status;
        if (session == m_session && done)
            done(status, QJsonDocument::fromJson(reply->readAll()).object());
    });
}

void ClientFacade::onNotification(const QJsonObject &message)
{
    const QJsonObject attributes = message.value(QStringLiteral("attributes")).toObject();
    const QString event = attributes.value(QStringLiteral("event")).toString();
    if (event == QLatin1String("ScreenshareRoomCreated")) {
        qCInfo(lcShare) << "the tablet offers screen share";
        if (!m_active)
            Q_EMIT serverAvailableChanged(); // opens the accept dialog
        return;
    }
    if (event != QLatin1String("ScreenshareMessage") || !m_active || m_peer < 0)
        return;
    const QString source = attributes.value(QStringLiteral("sourceDeviceID")).toString();
    const QByteArray raw = message.value(QStringLiteral("data")).toString().toUtf8();
    QJsonObject body = QJsonDocument::fromJson(raw).object();
    if (body.isEmpty())
        body = QJsonDocument::fromJson(QByteArray::fromBase64(raw)).object();
    // "webtrc" (sic) is the spelling the tablet and the original app use
    if (body.value(QStringLiteral("type")).toString() != QLatin1String("webtrc")) {
        qCInfo(lcShare) << "ignored message of type" << body.value(QStringLiteral("type")).toString();
        return;
    }
    const QJsonObject signal = body.value(QStringLiteral("payload")).toObject();
    const QString type = signal.value(QStringLiteral("type")).toString();
    Rtc *api = rtc();
    if (!api)
        return;
    const auto addCandidate = [this, api](const QJsonObject &c) {
        api->addRemoteCandidate(m_peer, c.value(QStringLiteral("candidate")).toString().toUtf8().constData(),
                                c.value(QStringLiteral("mid")).toString().toUtf8().constData());
    };
    if (type == QLatin1String("offer")) {
        m_serverId = source;
        const QByteArray sdp = signal.value(QStringLiteral("description")).toString().toUtf8();
        qCInfo(lcShare) << "offer received";
        if (api->setRemoteDescription(m_peer, sdp.constData(), "offer") < 0)
            return fail(QStringLiteral("the offer was rejected"));
        m_haveOffer = true;
        for (const QJsonObject &c : std::as_const(m_pendingSignals))
            addCandidate(c);
        m_pendingSignals.clear();
    } else if (type == QLatin1String("candidate")) {
        if (m_haveOffer)
            addCandidate(signal);
        else
            m_pendingSignals.append(signal);
    }
}

void ClientFacade::acceptConnection()
{
    if (m_active || Session::instance()->userToken().isEmpty())
        return;
    m_active = true;
    m_stream.reset();
    setRotation(0);
    Q_EMIT activeChanged();
    m_negotiation.start();
    post(QStringLiteral("/rooms/join-active"), {}, [this](int status, const QJsonObject &room) {
        m_roomId = room.value(QStringLiteral("roomId")).toString();
        if (status == 404 || (status == 200 && m_roomId.isEmpty())) {
            Q_EMIT roomNotFound();
            return end(false);
        }
        if (status < 200 || status >= 300)
            return fail(QStringLiteral("could not join the room"));
        if (!createPeer(room.value(QStringLiteral("iceServers")).toArray()))
            return fail(QStringLiteral("WebRTC is not available"));
        m_keepAlive.start();
        qCInfo(lcShare) << "joined room, asking for an offer";
        post(QStringLiteral("/rooms/%1/messages/broadcast").arg(m_roomId),
             {{QStringLiteral("payload"), QJsonObject{{QStringLiteral("type"), QStringLiteral("request-offer")}}}});
    });
}

bool ClientFacade::createPeer(const QJsonArray &iceServers)
{
    Rtc *api = rtc();
    if (!api)
        return false;
    // "turn:user:password@host:port?transport=udp"
    QList<QByteArray> urls;
    for (const QJsonValue &v : iceServers) {
        const QJsonObject s = v.toObject();
        QString url = s.value(QStringLiteral("url")).toString();
        const QString user = s.value(QStringLiteral("username")).toString();
        const int colon = url.indexOf(QLatin1Char(':'));
        if (colon < 0)
            continue;
        if (url.startsWith(QLatin1String("turn")) && !user.isEmpty()) {
            const QString password = s.value(QStringLiteral("credential")).toString();
            url.insert(colon + 1, QString::fromLatin1(QUrl::toPercentEncoding(user)) + QLatin1Char(':')
                                      + QString::fromLatin1(QUrl::toPercentEncoding(password)) + QLatin1Char('@'));
        }
        urls.append(url.toUtf8());
    }
    QList<const char *> pointers;
    for (const QByteArray &u : std::as_const(urls))
        pointers.append(u.constData());
    RtcConfiguration config = {};
    config.iceServers = pointers.data();
    config.iceServersCount = int(pointers.size());
    m_peer = api->createPeerConnection(&config);
    if (m_peer < 0)
        return false;
    // never freed: a late callback may still read it, and there is one per share
    api->setUserPointer(m_peer, new Context{this, m_session});
    api->setLocalDescriptionCallback(m_peer, descriptionCallback);
    api->setLocalCandidateCallback(m_peer, candidateCallback);
    api->setStateChangeCallback(m_peer, stateCallback);
    api->setDataChannelCallback(m_peer, channelCallback);
    return true;
}

void ClientFacade::sendSignal(const QJsonObject &signal)
{
    post(QStringLiteral("/rooms/%1/messages/direct").arg(m_roomId),
         {{QStringLiteral("targetClientId"), m_serverId},
          {QStringLiteral("payload"), QJsonObject{{QStringLiteral("type"), QStringLiteral("webtrc")},
                                                  {QStringLiteral("payload"), signal}}}});
}

void ClientFacade::onLocalDescription(int session, const QString &type, const QString &sdp)
{
    if (session != m_session || m_serverId.isEmpty())
        return;
    qCInfo(lcShare) << "sending" << type;
    sendSignal({{QStringLiteral("type"), type}, {QStringLiteral("description"), sdp}});
}

void ClientFacade::onLocalCandidate(int session, const QString &candidate, const QString &mid)
{
    if (session != m_session || m_serverId.isEmpty())
        return;
    sendSignal({{QStringLiteral("type"), QStringLiteral("candidate")},
                {QStringLiteral("candidate"), candidate},
                {QStringLiteral("mid"), mid}});
}

void ClientFacade::onPeerState(int session, int state)
{
    if (session != m_session)
        return;
    qCInfo(lcShare) << "peer state" << state;
    if (state == 4) // failed
        fail(QStringLiteral("could not reach the tablet"));
}

void ClientFacade::onChannel(int session, int channel)
{
    if (session == m_session)
        m_channel = channel;
}

void ClientFacade::onChannelOpen(int session, int channel)
{
    Rtc *api = rtc();
    if (session != m_session || !api)
        return;
    m_channel = channel;
    m_negotiation.stop();
    m_silence.start();
    const QByteArray hello = Stream::greeting();
    api->sendMessage(channel, hello.constData(), int(hello.size()));
    qCInfo(lcShare) << "connected";
    Q_EMIT connected(0);
}

void ClientFacade::onChannelData(int session, const QByteArray &data)
{
    if (session != m_session)
        return;
    m_silence.start();
    const Stream::Result result = m_stream.feed(data);
    if (result == Stream::Result::Shutdown)
        end(true);
    else if (result == Stream::Result::Error)
        fail(m_stream.error);
}

void ClientFacade::onChannelClosed(int session)
{
    if (session == m_session)
        end(true);
}

void ClientFacade::closePeer()
{
    Rtc *api = rtc();
    if (api && m_channel >= 0)
        api->deleteDataChannel(m_channel);
    if (api && m_peer >= 0)
        api->deletePeerConnection(m_peer);
    m_channel = m_peer = -1;
}

void ClientFacade::end(bool lost)
{
    ++m_session;
    m_keepAlive.stop();
    m_negotiation.stop();
    m_silence.stop();
    if (m_peer >= 0)
        closePeer();
    m_pendingSignals.clear();
    m_haveOffer = false;
    m_serverId.clear();
    m_roomId.clear();
    if (!m_active)
        return;
    m_active = false;
    Q_EMIT activeChanged();
    if (lost)
        Q_EMIT disconnected(0); // closes the window and says that screen share ended
}

void ClientFacade::fail(const QString &why)
{
    qCWarning(lcShare) << "screen share failed:" << why;
    Q_EMIT connectionFailed();
    end(true);
}

// ---------------------------------------------------------------------------------------------
// Painter

Painter::Painter(QQuickItem *parent) : QQuickPaintedItem(parent)
{
    m_cursorHide.setSingleShot(true);
    m_cursorHide.setInterval(2000);
    connect(&m_cursorHide, &QTimer::timeout, this, [this] {
        m_cursor = QPoint(-1, -1);
        update();
    });
}

void Painter::setScreenShare(QObject *value)
{
    auto *share = qobject_cast<ClientFacade *>(value);
    if (m_share == share)
        return;
    m_share = share;
    Q_EMIT screenShareChanged();
    update();
}

void Painter::moveCursor(const QPoint &cursor)
{
    m_cursor = cursor;
    m_cursorHide.start();
    update();
}

void Painter::paint(QPainter *painter)
{
    if (!m_share || m_share->frame().isNull())
        return;
    const QImage &frame = m_share->frame();
    painter->setRenderHint(QPainter::SmoothPixmapTransform);
    painter->drawImage(boundingRect(), frame);
    if (m_cursor.x() >= 0) {
        const QPointF at(m_cursor.x() * width() / frame.width(), m_cursor.y() * height() / frame.height());
        painter->setRenderHint(QPainter::Antialiasing);
        painter->setPen(Qt::NoPen);
        painter->setBrush(m_cursorColor);
        painter->drawEllipse(at, m_cursorSize / 2.0, m_cursorSize / 2.0);
    }
}

} // namespace screenshare
