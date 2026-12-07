// Screen share viewer (replaces the screenshare::ClientFacade and screenshare::Painter stubs).
//
// Signaling goes through the cloud: REST rooms under /screenshare/v1 for what we send, the notifications
// socket for what the tablet sends. The picture arrives on a WebRTC data channel as an RFB-like stream.
// WebRTC itself is the datachannel.dll that ships with the official desktop app, loaded at run time.
#pragma once

#include <QByteArray>
#include <QColor>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QPoint>
#include <QPointer>
#include <QQuickPaintedItem>
#include <QTimer>

#include <functional>

namespace screenshare {

// Decodes the byte stream of the data channel. Messages may be split or joined across packets.
class Stream
{
public:
    enum class Result { Ok, Error, Shutdown };
    Result feed(const QByteArray &data);
    void reset();

    QImage frame; // RGB16, empty until the server says its size
    std::function<void()> sizeChanged;
    std::function<void(const QRect &)> updated;
    std::function<void(const QPoint &)> cursor;
    std::function<void(int)> rotation;
    QString error;

    static QByteArray greeting(); // sent by the viewer when the channel opens

private:
    bool applyUpdate(const QByteArray &compressed, int count);
    QByteArray m_buffer;
    int m_version = 1;
};

class ClientFacade : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool active READ active NOTIFY activeChanged)
    Q_PROPERTY(bool initialized READ initialized NOTIFY activeChanged)
    Q_PROPERTY(bool retrying READ retrying NOTIFY retryingChanged)
    Q_PROPERTY(double framebufferWidth READ framebufferWidth NOTIFY framebufferSizeChanged)
    Q_PROPERTY(double framebufferHeight READ framebufferHeight NOTIFY framebufferSizeChanged)
    Q_PROPERTY(int rotation READ rotation WRITE setRotation NOTIFY rotationChanged)

public:
    explicit ClientFacade(QObject *parent = nullptr);
    ~ClientFacade() override;

    bool active() const { return m_active; }
    bool initialized() const { return m_active; }
    bool retrying() const { return false; }
    double framebufferWidth() const { return m_stream.frame.isNull() ? 1620 : m_stream.frame.width(); }
    double framebufferHeight() const { return m_stream.frame.isNull() ? 2160 : m_stream.frame.height(); }
    int rotation() const { return m_rotation; }
    void setRotation(int value);
    const QImage &frame() const { return m_stream.frame; }

    Q_INVOKABLE void acceptConnection();
    Q_INVOKABLE void declineConnection() { stop(); }
    Q_INVOKABLE void stop() { end(false); } // asked for here
    Q_INVOKABLE void joinActiveRoom() { acceptConnection(); }

    // called from the WebRTC callbacks, already on this object's thread
    void onLocalDescription(int session, const QString &type, const QString &sdp);
    void onLocalCandidate(int session, const QString &candidate, const QString &mid);
    void onPeerState(int session, int state);
    void onChannel(int session, int channel);
    void onChannelOpen(int session, int channel);
    void onChannelData(int session, const QByteArray &data);
    void onChannelClosed(int session);

Q_SIGNALS:
    void activeChanged();
    void retryingChanged();
    void framebufferUpdated(const QRect &updateRect);
    void framebufferSizeChanged();
    void cursorUpdated(const QPoint &point);
    void serverAvailableChanged();
    void rotationChanged(int rotation);
    void scopesChanged();
    void connected(int clientId);
    void disconnected(int clientId);
    void connectionFailed();
    void roomNotFound();

private:
    void onNotification(const QJsonObject &message);
    void post(const QString &path, const QJsonObject &body, std::function<void(int, const QJsonObject &)> done = {});
    void sendSignal(const QJsonObject &signal);
    bool createPeer(const QJsonArray &iceServers);
    void closePeer();
    void fail(const QString &why);
    void end(bool lost);

    Stream m_stream;
    QTimer m_keepAlive;
    QTimer m_negotiation;
    QTimer m_silence;
    QString m_roomId;
    QString m_serverId;                  // client id of the sharing tablet
    QList<QJsonObject> m_pendingSignals; // candidates that arrived before the offer
    bool m_haveOffer = false;
    bool m_active = false;
    int m_rotation = 0;
    int m_peer = -1;
    int m_channel = -1;
    int m_session = 0; // bumps on every stop so late callbacks are ignored
};

class Painter : public QQuickPaintedItem
{
    Q_OBJECT
    Q_PROPERTY(QObject *screenShare READ screenShare WRITE setScreenShare NOTIFY screenShareChanged)
    Q_PROPERTY(QColor cursorColor READ cursorColor WRITE setCursorColor)
    Q_PROPERTY(int cursorSize READ cursorSize WRITE setCursorSize)
    Q_PROPERTY(int bufferHeight READ bufferHeight WRITE setBufferHeight)

public:
    explicit Painter(QQuickItem *parent = nullptr);

    QObject *screenShare() const { return m_share; }
    void setScreenShare(QObject *value);
    QColor cursorColor() const { return m_cursorColor; }
    void setCursorColor(const QColor &value) { m_cursorColor = value; update(); }
    int cursorSize() const { return m_cursorSize; }
    void setCursorSize(int value) { m_cursorSize = value; update(); }
    int bufferHeight() const { return m_bufferHeight; }
    void setBufferHeight(int value) { m_bufferHeight = value; update(); }

    void paint(QPainter *painter) override;

    Q_INVOKABLE void updateFramebuffer(const QRect &) { update(); }
    Q_INVOKABLE void moveCursor(const QPoint &cursor);

Q_SIGNALS:
    void screenShareChanged();

private:
    QPointer<ClientFacade> m_share;
    QColor m_cursorColor{244, 21, 21, 204};
    int m_cursorSize = 15;
    int m_bufferHeight = 0;
    QPoint m_cursor{-1, -1};
    QTimer m_cursorHide;
};

} // namespace screenshare
