#pragma once
// Shared login state for the backend: device/user tokens, the account claims decoded from
// the user token, cloud host discovery and an authenticated HTTP helper.
// Mirrors xofm/libs/network/src/{authentication,authprovider,usertoken}.cpp in the original.
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QObject>
#include <QSettings>
#include <QUrl>
#include <functional>

class QNetworkReply;

namespace backend {

class Session : public QObject
{
    Q_OBJECT
public:
    static Session *instance();

    // Our own server, if one is set: RM_CLOUD_HOST, else the saved server/host setting. Empty means
    // reMarkable's cloud. Logins and sync state are kept apart per server.
    QString cloudOverride() const;
    // Hosts. The discovery host is the override above when there is one.
    QString discoveryHost() const;
    // Resolves the "webapp" host (token service) via /discovery/v1/endpoints, then calls back.
    void resolveWebappHost(std::function<void(const QString &host, const QString &error)> done);
    // Sync/storage host derived from the user token's tectonic claim.
    QString storageHost() const;

    QString deviceId();
    QString deviceToken() const { return m_deviceToken; }
    QString userToken() const { return m_userToken; }
    QJsonObject claims() const { return m_claims; }
    bool hasDeviceToken() const { return !m_deviceToken.isEmpty(); }

    void setDeviceToken(const QString &token);
    void setUserToken(const QString &token);
    void clear();

    QNetworkAccessManager *network() { return &m_nam; }
    QSettings &settings() { return m_settings; }

    // Decodes a JWT payload.
    static QJsonObject decodeJwt(const QString &token);

Q_SIGNALS:
    void deviceTokenChanged();
    void userTokenChanged();
    void loggedOut();

private:
    explicit Session(QObject *parent = nullptr);
    QString authKey(const char *name) const;
    QSettings m_settings;
    QNetworkAccessManager m_nam;
    QString m_deviceToken;
    QString m_userToken;
    QJsonObject m_claims;
    QString m_webappHost;
};

} // namespace backend
