// Real LanguageSettings: the interface language, from the translations embedded in the app.
#pragma once

#include <QObject>
#include <QSettings>
#include <QStringList>
#include <QTranslator>

namespace xofm::libs::localization {

// Where the interface names the app (window titles, "reMarkable app"), it says reMarkablyLocal, so the two
// can be told apart. The tablet, the account and the service keep their name.
class AppNameTranslator : public QTranslator
{
public:
    QString translate(const char *context, const char *sourceText, const char *disambiguation, int n) const override;
};

class LanguageSettings : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QStringList availableLanguageCodes READ availableLanguageCodes CONSTANT)
    Q_PROPERTY(QString languageCode READ languageCode WRITE setLanguageCode NOTIFY languageCodeChanged)

public:
    explicit LanguageSettings(QObject *parent = nullptr);

    QStringList availableLanguageCodes() const { return m_codes; }
    QString languageCode() const { return m_code; }
    void setLanguageCode(const QString &code);

    Q_INVOKABLE QString nativeLanguageName(const QString &code) const;
    Q_INVOKABLE QString languageName(const QString &code) const;
    Q_INVOKABLE QString getLanguageDisplayName(const QString &code) const { return nativeLanguageName(code); }

Q_SIGNALS:
    void languageCodeChanged(); // the engine must retranslate (see main.cpp)

private:
    void load();

    QSettings m_store;
    AppNameTranslator m_translator;
    QStringList m_codes;
    QString m_code;
};

} // namespace xofm::libs::localization
