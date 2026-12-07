// Real LanguageSettings: the interface language, from the translations embedded in the app.
#pragma once

#include <QObject>
#include <QSettings>
#include <QStringList>
#include <QTranslator>

namespace xofm::libs::localization {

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
    QTranslator m_translator;
    QStringList m_codes;
    QString m_code;
};

} // namespace xofm::libs::localization
