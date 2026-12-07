#pragma once
// Real implementation of xofm::libs::user::UserInfo: account details decoded from the user token.
#include "stubs.h"

namespace xofm::libs::user {

class UserInfo : public QObject
{
    Q_OBJECT
    Q_PROPERTY(xofm::libs::user::FeatureToggles *featureToggles READ featureToggles CONSTANT)
    Q_PROPERTY(QString id READ id NOTIFY idChanged)
    Q_PROPERTY(QString name READ name NOTIFY nameChanged)
    Q_PROPERTY(QString username READ username NOTIFY usernameChanged)
    Q_PROPERTY(QString email READ email WRITE setEmail NOTIFY emailChanged)
    Q_PROPERTY(AccountType accountType READ accountType WRITE setAccountType NOTIFY accountTypeChanged)
    Q_PROPERTY(QString subscriptionLevel READ subscriptionLevel NOTIFY subscriptionLevelStringSet)
    Q_PROPERTY(QString tectonic READ tectonic NOTIFY tectonicChanged)
    Q_PROPERTY(bool isSubscribed READ isSubscribed NOTIFY isSubscribedChanged)

public:
    enum AccountType {
        Google = 0,
        Facebook = 1,
        Undefined = 2,
    };
    Q_ENUM(AccountType)

    Q_INVOKABLE explicit UserInfo(QObject *parent = nullptr);

    FeatureToggles *featureToggles() const { return m_featureToggles; }
    QString id() const { return m_id; }
    QString name() const { return m_name; }
    QString username() const { return m_username; }
    QString email() const { return m_email; }
    AccountType accountType() const { return m_accountType; }
    QString subscriptionLevel() const { return m_level; }
    QString tectonic() const { return m_tectonic; }
    bool isSubscribed() const;

    Q_INVOKABLE QString getAccountTypeString() const;
    Q_INVOKABLE qlonglong daysSinceCreation() const;

Q_SIGNALS:
    void idChanged(const QString &id);
    void nameChanged(const QString &name);
    void usernameChanged(const QString &username);
    void emailChanged(const QString &email);
    void accountTypeChanged();
    void subscriptionLevelStringSet();
    void tectonicChanged(const QString &tectonic);
    void scopesChanged(const QStringList &scopes);
    void createdAtChanged(const QDateTime &createdAt);
    void isSubscribedChanged();

public Q_SLOTS:
    void setId(const QString &id);
    void setName(const QString &name);
    void setUsername(const QString &username);
    void setEmail(const QString &email);
    void setAccountType(xofm::libs::user::UserInfo::AccountType accountType);
    void setTectonic(const QString &tectonic);
    void setCreatedAt(const QDateTime &createdAt);

private:
    void loadFromToken();

    FeatureToggles *m_featureToggles;
    QString m_id, m_name, m_username, m_email, m_level, m_tectonic;
    AccountType m_accountType = Undefined;
    QDateTime m_createdAt;
};

} // namespace xofm::libs::user
