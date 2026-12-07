#include "userinfo.h"
#include "session.h"

#include <QJsonObject>

namespace xofm::libs::user {

UserInfo::UserInfo(QObject *parent)
    : QObject(parent)
    , m_featureToggles(new FeatureToggles(this))
{
    connect(backend::Session::instance(), &backend::Session::userTokenChanged, this, &UserInfo::loadFromToken);
    loadFromToken();
}

void UserInfo::loadFromToken()
{
    const QJsonObject claims = backend::Session::instance()->claims();
    const QJsonObject profile = claims.value(QStringLiteral("auth0-profile")).toObject();
    setId(profile.value(QStringLiteral("UserID")).toString());
    setEmail(profile.value(QStringLiteral("Email")).toString());
    setName(profile.value(QStringLiteral("Name")).toString());
    setUsername(profile.value(QStringLiteral("Nickname")).toString());
    setTectonic(claims.value(QStringLiteral("tectonic")).toString());
    const QString connection = profile.value(QStringLiteral("Connection")).toString();
    setAccountType(connection == QLatin1String("google-oauth2") ? Google
                   : connection == QLatin1String("facebook")   ? Facebook
                                                                : Undefined);
    setCreatedAt(QDateTime::fromString(profile.value(QStringLiteral("CreatedAt")).toString(), Qt::ISODate));
    const QString level = claims.value(QStringLiteral("level")).toString();
    if (level != m_level) {
        m_level = level;
        Q_EMIT subscriptionLevelStringSet();
        Q_EMIT isSubscribedChanged();
    }
    Q_EMIT scopesChanged(claims.value(QStringLiteral("scopes")).toString().split(QLatin1Char(' '), Qt::SkipEmptyParts));
}

bool UserInfo::isSubscribed() const
{
    return m_level == QLatin1String("connect") || m_level == QLatin1String("plus");
}

QString UserInfo::getAccountTypeString() const
{
    switch (m_accountType) {
    case Google: return QStringLiteral("Google");
    case Facebook: return QStringLiteral("Facebook");
    default: return QString();
    }
}

qlonglong UserInfo::daysSinceCreation() const
{
    return m_createdAt.isValid() ? m_createdAt.daysTo(QDateTime::currentDateTimeUtc()) : 0;
}

#define RM_SETTER(fn, member, sig)                                                                  \
    void UserInfo::fn(const QString &v)                                                             \
    {                                                                                               \
        if (member == v)                                                                            \
            return;                                                                                 \
        member = v;                                                                                 \
        Q_EMIT sig(v);                                                                              \
    }
RM_SETTER(setId, m_id, idChanged)
RM_SETTER(setName, m_name, nameChanged)
RM_SETTER(setUsername, m_username, usernameChanged)
RM_SETTER(setEmail, m_email, emailChanged)
RM_SETTER(setTectonic, m_tectonic, tectonicChanged)
#undef RM_SETTER

void UserInfo::setAccountType(AccountType accountType)
{
    if (m_accountType == accountType)
        return;
    m_accountType = accountType;
    Q_EMIT accountTypeChanged();
}

void UserInfo::setCreatedAt(const QDateTime &createdAt)
{
    if (m_createdAt == createdAt)
        return;
    m_createdAt = createdAt;
    Q_EMIT createdAtChanged(createdAt);
}

} // namespace xofm::libs::user
