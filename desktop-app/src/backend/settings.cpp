#include "settings.h"

#include <QLocale>
#include <QMetaEnum>

SettingsBase::SettingsBase(QObject *parent)
    : QObject(parent), m_store(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("LocalRemarkable"),
                               QStringLiteral("LocalRemarkable"))
{
}

void SettingsBase::setRawValue(const QString &group, const QString &key, const QVariant &value)
{
    m_store.setValue(group + QLatin1Char('/') + key, value);
    Q_EMIT settingChanged();
}

QVariant SettingsBase::rawValue(const QString &group, const QString &key, const QVariant &defaultValue) const
{
    return m_store.value(group + QLatin1Char('/') + key, defaultValue);
}

void SettingsBase::sync() { m_store.sync(); }

void SettingsBase::clear()
{
    m_store.remove(QStringLiteral("settings"));
    Q_EMIT settingChanged();
}

Settings::Settings(QObject *parent) : SettingsBase(parent) {}

QString Settings::keyName(Key key)
{
    return QStringLiteral("settings/") + QString::fromLatin1(QMetaEnum::fromType<Key>().valueToKey(key));
}

QVariant Settings::defaultValue(Key key) const
{
    switch (key) {
    case ServiceEnvironment: return int(Prod);
    case HomeSortOrder: return 0;          // LibraryView::LastModifiedDate
    case ThirdPartySortOrder: return 0;
    case ShowInactiveWarning: return true;
    case GridViewZoomFactor: return 0;
    case HandwritingSearchLanguage: return QStringLiteral("en_US");
    case InputFlavor: return 0;            // Windows
    case InputLocale: return QLocale::system().name();
    case Keyboard: return QLocale::system().name();
    case PaperSize: return QSizeF(1404, 1872);
    case UpdateChannel: return QStringLiteral("Stable");
    case IdleSuspendDelay: return 20 * 60 * 1000;
    case IdleToSuspendDelay: return 60 * 60 * 1000;
    case SuspendPowerOffDelay: return 0;
    case RightHanded: return true;
    default: return {};
    }
}

QVariant Settings::get(Key key) const
{
    QVariant v = m_store.value(keyName(key));
    const QVariant def = defaultValue(key);
    if (!v.isValid())
        return def;
    // INI hands back strings: convert to the default's type
    if (def.isValid() && v.metaType() != def.metaType() && v.canConvert(def.metaType()))
        v.convert(def.metaType());
    return v;
}

bool Settings::put(Key key, const QVariant &value)
{
    if (get(key) == value)
        return false;
    m_store.setValue(keyName(key), value);
    Q_EMIT settingChanged();
    return true;
}

void Settings::emitChanged(Key key)
{
    switch (key) {
    case HomeSortOrder: Q_EMIT homeSortOrderChanged(homeSortOrder()); break;
    case ThirdPartySortOrder: Q_EMIT thirdPartySortOrderChanged(thirdPartySortOrder()); break;
    case ListMode: Q_EMIT listModeChanged(listMode()); break;
    case GridViewZoomFactor: Q_EMIT gridViewZoomFactorChanged(); break;
    case ShowInactiveWarning: Q_EMIT showInactiveWarningChanged(); break;
    case ServiceEnvironment: Q_EMIT serviceEnvironmentChanged(serviceEnvironmentString()); break;
    case HandwritingSearchLanguage: Q_EMIT handwritingConversionLanguageChanged(handwritingConversionLanguage()); break;
    case PaperSize: Q_EMIT paperSizeChanged(paperSize()); break;
    case AscendingSort: Q_EMIT ascendingOrderChanged(); break;
    case LastOpen: Q_EMIT lastOpenChanged(); break;
    default: break;
    }
}

bool Settings::setValue(Key key, const QVariant &value)
{
    if (put(key, value))
        emitChanged(key);
    return true;
}

QVariant Settings::getValue(Key key, const QVariant &def) const
{
    if (!m_store.contains(keyName(key)) && def.isValid())
        return def;
    QVariant v = get(key);
    if (def.isValid() && v.metaType() != def.metaType() && v.canConvert(def.metaType()))
        v.convert(def.metaType());
    return v;
}

QString Settings::getString(Key key, const QString &defaultValue) const
{
    return m_store.contains(keyName(key)) ? get(key).toString() : defaultValue;
}

void Settings::setSetupState(const QString &v)
{
    if (setupState() == v)
        return;
    m_store.setValue(QStringLiteral("settings/SetupState"), v);
    Q_EMIT setupStateChanged();
}

QString Settings::serviceEnvironmentString() const
{
    return QString::fromLatin1(QMetaEnum::fromType<Environment>().valueToKey(serviceEnvironment()));
}

void Settings::setShareEmailAddresses(const QStringList &v)
{
    if (shareEmailAddresses() == v)
        return;
    m_store.setValue(QStringLiteral("settings/ShareEmailAddresses"), v);
    Q_EMIT shareEmailAddressesChanged();
}

void Settings::addShareEmailAddress(const QString &address)
{
    QStringList l = shareEmailAddresses();
    l.removeAll(address);
    l.prepend(address);
    setShareEmailAddresses(l);
}

void Settings::removeShareEmailAddress(const QString &address)
{
    QStringList l = shareEmailAddresses();
    l.removeAll(address);
    setShareEmailAddresses(l);
}

void Settings::setLastWritingTool(const QVariantMap &toolSettings) { put(LastWritingTool, toolSettings); }
QVariantMap Settings::lastWritingTool() const { return get(LastWritingTool).toMap(); }

QString Settings::readFileLocale() { return inputLocale(); }

QString Settings::fileLocaleToInputLocale(const QString &fileLocale)
{
    QString s = fileLocale;
    return s.replace(QLatin1Char('-'), QLatin1Char('_'));
}
