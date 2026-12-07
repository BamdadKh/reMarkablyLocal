#include "session.h"

#include <QCoreApplication>
#include <QJsonDocument>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QUuid>

namespace backend {

Session *Session::instance()
{
    static Session *s = new Session(QCoreApplication::instance());
    return s;
}

Session::Session(QObject *parent)
    : QObject(parent)
    , m_settings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("reMarkablyLocal"),
                 QStringLiteral("reMarkablyLocal"))
{
    m_deviceToken = m_settings.value(authKey("devicetoken")).toString();
    m_userToken = m_settings.value(authKey("usertoken")).toString();
    // test hook: a user token for this run only (never persisted), e.g. for a local mock cloud
    if (qEnvironmentVariableIsSet("RM_TEST_USER_TOKEN"))
        m_userToken = qEnvironmentVariable("RM_TEST_USER_TOKEN");
    m_claims = decodeJwt(m_userToken);
}

QString Session::cloudOverride() const
{
    const QString env = qEnvironmentVariable("RM_CLOUD_HOST");
    return env.isEmpty() ? m_settings.value(QStringLiteral("server/host")).toString() : env;
}

// One login per server: pointing the app somewhere else must never overwrite or delete another's.
QString Session::authKey(const char *name) const
{
    QString server = cloudOverride();
    server.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9.-]+")), QStringLiteral("_"));
    return (server.isEmpty() ? QStringLiteral("auth") : QStringLiteral("auth@") + server)
        + QLatin1Char('/') + QLatin1String(name);
}

QString Session::discoveryHost() const
{
    const QString own = cloudOverride();
    return own.isEmpty() ? QStringLiteral("internal.cloud.remarkable.com") : own;
}

void Session::resolveWebappHost(std::function<void(const QString &, const QString &)> done)
{
    if (!m_webappHost.isEmpty()) {
        done(m_webappHost, {});
        return;
    }
    if (!cloudOverride().isEmpty()) { // self-hosted: one host serves everything
        m_webappHost = discoveryHost();
        done(m_webappHost, {});
        return;
    }
    QNetworkRequest req(QUrl(QStringLiteral("https://%1/discovery/v1/endpoints").arg(discoveryHost())));
    QNetworkReply *reply = m_nam.get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply, done] {
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError) {
            done({}, reply->errorString());
            return;
        }
        const auto obj = QJsonDocument::fromJson(reply->readAll()).object();
        m_webappHost = obj.value(QStringLiteral("webapp")).toString();
        if (m_webappHost.isEmpty())
            done({}, QStringLiteral("No webapp host in discovery response"));
        else
            done(m_webappHost, {});
    });
}

QString Session::storageHost() const
{
    if (!cloudOverride().isEmpty())
        return discoveryHost();
    const QString tectonic = m_claims.value(QStringLiteral("tectonic")).toString();
    if (!tectonic.isEmpty())
        return QStringLiteral("%1.tectonic.remarkable.com").arg(tectonic);
    return QStringLiteral("internal.cloud.remarkable.com");
}

QString Session::deviceId()
{
    QString id = m_settings.value(QStringLiteral("auth/deviceid")).toString();
    if (id.isEmpty()) {
        id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        m_settings.setValue(QStringLiteral("auth/deviceid"), id);
    }
    return id;
}

void Session::setDeviceToken(const QString &token)
{
    m_deviceToken = token;
    m_settings.setValue(authKey("devicetoken"), token);
    Q_EMIT deviceTokenChanged();
}

void Session::setUserToken(const QString &token)
{
    if (token == m_userToken)
        return;
    m_userToken = token;
    m_claims = decodeJwt(token);
    m_settings.setValue(authKey("usertoken"), token);
    Q_EMIT userTokenChanged();
}

void Session::clear()
{
    m_settings.remove(authKey("devicetoken"));
    m_settings.remove(authKey("usertoken"));
    m_deviceToken.clear();
    m_userToken.clear();
    m_claims = {};
    Q_EMIT deviceTokenChanged();
    Q_EMIT userTokenChanged();
    Q_EMIT loggedOut();
}

QJsonObject Session::decodeJwt(const QString &token)
{
    const auto parts = token.split(QLatin1Char('.'));
    if (parts.size() < 2)
        return {};
    const QByteArray payload = QByteArray::fromBase64(
        parts.at(1).toLatin1(), QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
    return QJsonDocument::fromJson(payload).object();
}

} // namespace backend
