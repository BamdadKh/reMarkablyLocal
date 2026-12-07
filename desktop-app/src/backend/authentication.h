#pragma once
// Real implementation of the original ::Authentication (xofm/libs/network/src/authentication.cpp).
// Signatures match reference/moc_headers/Authentication.h exactly.
#include <QObject>
#include <QTimer>

class Authentication : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool deviceMissing READ deviceMissing NOTIFY deviceMissingChanged)
    Q_PROPERTY(bool loggedIn READ loggedIn NOTIFY loggedInChanged)
    Q_PROPERTY(QString loginErrorMessage READ loginErrorMessage NOTIFY loginErrorMessageChanged)
    Q_PROPERTY(LoginResult loginResult READ loginResult NOTIFY loginResultChanged)

public:
    enum class LoginResult {
        Ok = 0,
        DeviceAlreadyConnected = 1,
        InvalidOneTimeCode = 2,
        SslCertificateTimeError = 3,
        SslHandshakeError = 4,
        GenericError = 5,
        NetworkError = 6,
    };
    Q_ENUM(LoginResult)

    Q_INVOKABLE explicit Authentication(QObject *parent = nullptr);
    ~Authentication() override;

    bool deviceMissing() const { return m_deviceMissing; }
    bool loggedIn() const;
    QString loginErrorMessage() const { return m_loginErrorMessage; }
    LoginResult loginResult() const { return m_loginResult; }

    Q_INVOKABLE void legacyLogin(const QString &oneTimeCode);
    Q_INVOKABLE void abortLogin();
    Q_INVOKABLE bool refreshAuthToken();

    // Unregisters this desktop from the cloud and clears the tokens (PlatformApp::logout).
    void logout();

Q_SIGNALS:
    void newLoginSuccess();
    void userTokenErrorMessageReceived(const QString &message);
    void badRequestErrorMessageChanged();
    void loggedInChanged();
    void loginErrorMessageChanged();
    void deviceMissingChanged(bool deviceMissing);
    void authTokenChanged();
    void loginResultChanged();
    void loggedOutFromCloud();

private Q_SLOTS:
    void fetchUserToken();

private:
    void fail(LoginResult result, const QString &message);
    void setDeviceMissing(bool missing);
    void scheduleRefresh();

    bool m_deviceMissing = false;
    bool m_fetchingUserToken = false;
    int m_retries = 0;
    QString m_loginErrorMessage;
    LoginResult m_loginResult = LoginResult::Ok;
    QTimer m_refreshTimer;
    QObject *m_pendingLogin = nullptr;
};
