#include "authentication.h"
#include "session.h"

#include <QDateTime>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSysInfo>

Q_LOGGING_CATEGORY(rmAuth, "rm.auth")

using backend::Session;

namespace {

QString deviceDesc()
{
#if defined(Q_OS_WIN)
    return QStringLiteral("desktop-windows");
#elif defined(Q_OS_MACOS)
    return QStringLiteral("desktop-macos");
#else
    return QStringLiteral("desktop-linux");
#endif
}

Authentication::LoginResult classify(QNetworkReply *reply)
{
    switch (reply->error()) {
    case QNetworkReply::SslHandshakeFailedError:
        return Authentication::LoginResult::SslHandshakeError;
    case QNetworkReply::HostNotFoundError:
    case QNetworkReply::TimeoutError:
    case QNetworkReply::ConnectionRefusedError:
    case QNetworkReply::TemporaryNetworkFailureError:
    case QNetworkReply::NetworkSessionFailedError:
    case QNetworkReply::UnknownNetworkError:
    case QNetworkReply::OperationCanceledError:
        return Authentication::LoginResult::NetworkError;
    default:
        return Authentication::LoginResult::GenericError;
    }
}

} // namespace

Authentication::Authentication(QObject *parent)
    : QObject(parent)
{
    m_refreshTimer.setSingleShot(true);
    connect(&m_refreshTimer, &QTimer::timeout, this, &Authentication::fetchUserToken);
    connect(Session::instance(), &Session::userTokenChanged, this, &Authentication::authTokenChanged);
    if (Session::instance()->hasDeviceToken())
        QTimer::singleShot(0, this, &Authentication::fetchUserToken);
}

Authentication::~Authentication() = default;

bool Authentication::loggedIn() const
{
    // Test hook: RM_TEST_ASSUME_LOGGED_IN=1 shows the logged-in UI without pairing.
    static const bool assume = qEnvironmentVariableIsSet("RM_TEST_ASSUME_LOGGED_IN");
    return assume || Session::instance()->hasDeviceToken();
}

void Authentication::fail(LoginResult result, const QString &message)
{
    qCWarning(rmAuth) << "login failed:" << int(result) << message;
    m_loginResult = result;
    m_loginErrorMessage = message;
    Q_EMIT loginResultChanged();
    Q_EMIT loginErrorMessageChanged();
    Q_EMIT loggedInChanged(); // LoginWizard reacts to this and shows the error
}

void Authentication::setDeviceMissing(bool missing)
{
    if (m_deviceMissing == missing)
        return;
    m_deviceMissing = missing;
    Q_EMIT deviceMissingChanged(missing);
}

void Authentication::legacyLogin(const QString &oneTimeCode)
{
    if (oneTimeCode.isEmpty()) {
        qCInfo(rmAuth) << "Ignoring device token request, otc is empty";
        return;
    }
    auto *session = Session::instance();
    auto *guard = new QObject(this);
    delete m_pendingLogin;
    m_pendingLogin = guard;
    session->resolveWebappHost([this, guard, oneTimeCode](const QString &host, const QString &error) {
        if (m_pendingLogin != guard)
            return; // aborted
        if (host.isEmpty()) {
            m_pendingLogin = nullptr;
            guard->deleteLater();
            fail(LoginResult::NetworkError, error);
            return;
        }
        qCInfo(rmAuth) << "Device token hostname received:" << host;
        QNetworkRequest req(QUrl(QStringLiteral("https://%1/token/json/2/device/new").arg(host)));
        req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
        req.setTransferTimeout(30000);
        const QJsonObject body{{QStringLiteral("code"), oneTimeCode},
                               {QStringLiteral("deviceDesc"), deviceDesc()},
                               {QStringLiteral("deviceID"), Session::instance()->deviceId()}};
        QNetworkReply *reply = Session::instance()->network()->post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
        connect(reply, &QNetworkReply::finished, guard, [this, reply, guard] {
            reply->deleteLater();
            m_pendingLogin = nullptr;
            guard->deleteLater();
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const QString text = QString::fromUtf8(reply->readAll()).trimmed();
            if (reply->error() != QNetworkReply::NoError || text.isEmpty()) {
                if (status == 400 && text.contains(QLatin1String("one-time-code"), Qt::CaseInsensitive))
                    fail(LoginResult::InvalidOneTimeCode, text);
                else
                    fail(status ? LoginResult::GenericError : classify(reply), text.isEmpty() ? reply->errorString() : text);
                return;
            }
            qCInfo(rmAuth) << "Received device token!";
            m_loginResult = LoginResult::Ok;
            m_loginErrorMessage.clear();
            Session::instance()->setDeviceToken(text);
            Q_EMIT loginResultChanged();
            Q_EMIT loginErrorMessageChanged();
            Q_EMIT loggedInChanged();
            Q_EMIT newLoginSuccess();
            fetchUserToken();
        });
    });
}

void Authentication::abortLogin()
{
    delete m_pendingLogin;
    m_pendingLogin = nullptr;
}

bool Authentication::refreshAuthToken()
{
    if (!Session::instance()->hasDeviceToken())
        return false;
    fetchUserToken();
    return true;
}

void Authentication::fetchUserToken()
{
    auto *session = Session::instance();
    if (!session->hasDeviceToken()) {
        qCInfo(rmAuth) << "Can't fetch a user token without a device token";
        return;
    }
    if (m_fetchingUserToken) {
        qCInfo(rmAuth) << "User token request already in flight";
        return;
    }
    m_fetchingUserToken = true;
    session->resolveWebappHost([this](const QString &host, const QString &error) {
        if (host.isEmpty()) {
            m_fetchingUserToken = false;
            qCWarning(rmAuth) << "No hostname for user token:" << error;
            scheduleRefresh();
            return;
        }
        QNetworkRequest req(QUrl(QStringLiteral("https://%1/token/json/2/user/new").arg(host)));
        req.setRawHeader("Authorization", "Bearer " + Session::instance()->deviceToken().toUtf8());
        req.setTransferTimeout(30000);
        qCInfo(rmAuth) << "POSTing user/new request";
        QNetworkReply *reply = Session::instance()->network()->post(req, QByteArray());
        connect(reply, &QNetworkReply::finished, this, [this, reply] {
            reply->deleteLater();
            m_fetchingUserToken = false;
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const QString text = QString::fromUtf8(reply->readAll()).trimmed();
            if (reply->error() == QNetworkReply::NoError && !text.isEmpty()) {
                m_retries = 0;
                Session::instance()->setUserToken(text);
                setDeviceMissing(false);
                scheduleRefresh();
                return;
            }
            qCWarning(rmAuth) << "User token error:" << status << text << reply->errorString();
            if (status == 401 || status == 403) {
                // device token revoked (unpaired from my.remarkable.com)
                Session::instance()->clear();
                Q_EMIT loggedInChanged();
                Q_EMIT loggedOutFromCloud();
                return;
            }
            if (text.contains(QLatin1String("device"), Qt::CaseInsensitive) && status >= 400 && status < 500)
                setDeviceMissing(true);
            if (!text.isEmpty())
                Q_EMIT userTokenErrorMessageReceived(text);
            scheduleRefresh();
        });
    });
}

void Authentication::scheduleRefresh()
{
    const auto claims = Session::instance()->claims();
    const qint64 exp = claims.value(QStringLiteral("exp")).toInteger();
    qint64 delayMs;
    if (exp > 0 && m_retries == 0) {
        // refresh ten minutes before expiry
        delayMs = qMax<qint64>(60, exp - QDateTime::currentSecsSinceEpoch() - 600) * 1000;
    } else {
        delayMs = qMin(300, 5 << qMin(m_retries, 6)) * 1000;
        ++m_retries;
    }
    m_refreshTimer.start(int(qMin<qint64>(delayMs, 24LL * 3600 * 1000)));
}

void Authentication::logout()
{
    auto *session = Session::instance();
    const QString userToken = session->userToken();
    if (!userToken.isEmpty()) {
        session->resolveWebappHost([userToken](const QString &host, const QString &) {
            if (host.isEmpty())
                return;
            QNetworkRequest req(QUrl(QStringLiteral("https://%1/token/json/3/device/delete").arg(host)));
            req.setRawHeader("Authorization", "Bearer " + userToken.toUtf8());
            QNetworkReply *reply = Session::instance()->network()->post(req, QByteArray());
            QObject::connect(reply, &QNetworkReply::finished, reply, [reply] {
                qCInfo(rmAuth) << (reply->error() == QNetworkReply::NoError ? "Logged out successfully"
                                                                            : "Failed to logout:")
                               << reply->errorString();
                reply->deleteLater();
            });
        });
    }
    m_refreshTimer.stop();
    session->clear();
    setDeviceMissing(false);
    Q_EMIT loggedInChanged();
}
