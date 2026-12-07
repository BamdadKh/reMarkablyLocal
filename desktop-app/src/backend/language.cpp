#include "language.h"

#include <QCoreApplication>
#include <QDir>
#include <QLocale>
#include <QLoggingCategory>
#include <QRegularExpression>

Q_LOGGING_CATEGORY(lcLanguage, "rm.language")

namespace xofm::libs::localization {

namespace {
const QString kFolder = QStringLiteral(":/i18n/translations");
const QString kKey = QStringLiteral("General/languageCode");
}

QString AppNameTranslator::translate(const char *context, const char *sourceText, const char *disambiguation, int n) const
{
    const QString translated = QTranslator::translate(context, sourceText, disambiguation, n);
    const QString source = QString::fromUtf8(sourceText);
    static const QRegularExpression namesTheApp(QStringLiteral(R"(^reMarkable($| - | for )|reMarkable app\b)"));
    if (!source.contains(namesTheApp))
        return translated;
    static const QRegularExpression name(QStringLiteral(R"(\breMarkable\b)"));
    QString text = translated.isEmpty() ? source : translated;
    return text.replace(name, QStringLiteral("reMarkablyLocal"));
}

LanguageSettings::LanguageSettings(QObject *parent)
    : QObject(parent), m_store(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("reMarkablyLocal"),
                               QStringLiteral("language"))
{
    const QStringList files = QDir(kFolder).entryList({QStringLiteral("reMarkable_*.qm")}, QDir::Files, QDir::Name);
    for (const QString &file : files)
        m_codes.append(file.section(QLatin1Char('_'), 1).section(QLatin1Char('.'), 0, 0));
    m_code = m_store.value(kKey, QStringLiteral("en")).toString();
    if (!m_codes.contains(m_code))
        m_code = QStringLiteral("en");
    load();
}

void LanguageSettings::load()
{
    QCoreApplication::removeTranslator(&m_translator);
    if (m_translator.load(QStringLiteral("reMarkable_") + m_code, kFolder))
        QCoreApplication::installTranslator(&m_translator);
    else
        qCWarning(lcLanguage) << "no translation for" << m_code;
}

void LanguageSettings::setLanguageCode(const QString &code)
{
    if (code == m_code || !m_codes.contains(code))
        return;
    m_code = code;
    m_store.setValue(kKey, code);
    load();
    Q_EMIT languageCodeChanged();
}

QString LanguageSettings::nativeLanguageName(const QString &code) const
{
    // QLocale alone would say "American English" and the like
    const QString name = QLocale(code).nativeLanguageName();
    if (code == QLatin1String("en"))
        return QStringLiteral("English");
    if (code == QLatin1String("es"))
        return QStringLiteral("Español");
    return name;
}

QString LanguageSettings::languageName(const QString &code) const
{
    return QLocale::languageToString(QLocale(code).language());
}

} // namespace xofm::libs::localization
