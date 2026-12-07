#pragma once
// Real implementations of ::PlatformHelpers and ::PlatformApp (src/platformhelpers*.cpp,
// src/platformapp.cpp in the original). entry::Id arguments are QVariant, as in the stubs.
#include "stubs.h"

#include <QSettings>

class PlatformHelpers : public QObject
{
    Q_OBJECT
    Q_PROPERTY(int doubleClickInterval READ doubleClickInterval CONSTANT)
    Q_PROPERTY(int osVersionMajor READ osVersionMajor CONSTANT)
    Q_PROPERTY(int osVersionMinor READ osVersionMinor CONSTANT)
    Q_PROPERTY(int osVersionMicro READ osVersionMicro CONSTANT)

public:
    enum SettingsKey {
        WindowWidth = 0,
        WindowHeight = 1,
        ListMode = 2,
        Uninstalled = 3,
        WhatsNewVersionRead = 4,
        LanguageCode = 5,
    };
    Q_ENUM(SettingsKey)
    enum VibrationType {
        None = 0,
        LongPress = 1,
    };
    Q_ENUM(VibrationType)
    enum ExportType {
        ExportPdf = 0,
        ExportPng = 1,
        ExportSvg = 2,
        ExportRmBundle = 3,
        ExportRmHtml = 4,
    };
    Q_ENUM(ExportType)

    Q_INVOKABLE explicit PlatformHelpers(QObject *parent = nullptr);

    int doubleClickInterval() const;
    int osVersionMajor() const;
    int osVersionMinor() const;
    int osVersionMicro() const;

    Q_INVOKABLE void requestStoragePermission() {}
    Q_INVOKABLE void onCompleted() {}
    Q_INVOKABLE void exportFile(const QString &filePath, const QVariant &documentId, int exportType,
                                const QString &password, bool keepPassword, const QList<int> &pages);
    Q_INVOKABLE qsizetype topLevelWindowCount() const;
    Q_INVOKABLE double displayRefreshRate();
    Q_INVOKABLE void vibrationFeedback(int) {}

Q_SIGNALS:
    void documentAccepted(const QUrl &fileUrl, const QString &visualName, const QVariant &parentId, bool scanned, bool deleteLater);
    void errorMessage(const QString &message) const;
    void storagePermissionResult(const QString &arg);
    void finishedSFSafariViewController();
    void keyboardAboutToShow(const QRectF &keyboardRectangle);
    void finishedDocumentCameraViewController(const QString &path);
    void keyboardAboutToHide();

public Q_SLOTS:
    void openUrl(const QUrl &url);
    bool isCurrentKeyboard(const QString &) { return false; }
    bool envVariableIsSet(const QString &envVariable);
    QString buildDate() const;
    QString aboutText() const;
    void openFileChooser();
    void setValue(int key, const QVariant &value);
    QVariant getValue(int key, const QVariant &defaultValue);
    void handleDocumentAccepted(const QUrl &selectedDocument, const QString &visualName, const QVariant &parentId, bool scanned, bool deleteLater);
    void openFile(const QUrl &url);
    void setInhibitSleep(bool inhibit, const QString &why);
    void scanDocument() {}

private:
    QSettings m_settings;
};

class PlatformApp : public XoApp
{
    Q_OBJECT
public:
    Q_INVOKABLE explicit PlatformApp(QObject *parent = nullptr);

public Q_SLOTS:
    void logout();
    bool shouldShowWhatsNew(const QString &version) const;
    QJsonObject whatsNewJson() const;
    void checkForUpdate() const {}
    bool canUpdateThroughSparkle() const { return false; }
    bool sparkleEnabled() const { return false; }
};
