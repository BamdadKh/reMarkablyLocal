#pragma once
// Real ::Settings / ::SettingsBase (src/xofm/libs/settings/src/settings*.cpp in the original):
// every value persists in %APPDATA%\reMarkablyLocal\reMarkablyLocal.ini, group [settings]
// (keys named after Settings::Key), raw values under their own groups.
#include <QObject>
#include <QSettings>
#include <QSizeF>
#include <QStringList>
#include <QVariantMap>

class SettingsBase : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool isDevice READ isDevice CONSTANT)
public:
    explicit SettingsBase(QObject *parent = nullptr);

Q_SIGNALS:
    void settingChanged();

public Q_SLOTS:
    void setRawValue(const QString &group, const QString &key, const QVariant &value);
    QVariant rawValue(const QString &group, const QString &key, const QVariant &defaultValue = {}) const;
    void sync();
    void clear();
    void retailDemoReset() {}
    bool isDevice() const { return false; }

protected:
    mutable QSettings m_store;
};

class Settings : public SettingsBase
{
    Q_OBJECT
    Q_PROPERTY(Environment serviceEnvironment READ serviceEnvironment WRITE setServiceEnvironment NOTIFY serviceEnvironmentChanged)
    Q_PROPERTY(QString setupState READ setupState WRITE setSetupState NOTIFY setupStateChanged)
    Q_PROPERTY(QString serviceEnvironmentString READ serviceEnvironmentString NOTIFY serviceEnvironmentChanged)
    Q_PROPERTY(QString updateChannelString READ updateChannelString NOTIFY updateChannelChanged)
    Q_PROPERTY(QString keyboardLanguage READ keyboardLanguage WRITE setKeyboardLanguage NOTIFY keyboardLanguageChanged)
    Q_PROPERTY(bool rightHandMode READ rightHandMode WRITE setRightHandMode NOTIFY rightHandModeChanged)
    Q_PROPERTY(bool accessibilityMode READ accessibilityMode WRITE setAccessibilityMode NOTIFY accessibilityModeChanged)
    Q_PROPERTY(bool ascendingOrder READ ascendingOrder WRITE setAscendingOrder NOTIFY ascendingOrderChanged)
    Q_PROPERTY(QString developerPassword READ developerPassword WRITE setDeveloperPassword NOTIFY developerPasswordChanged)
    Q_PROPERTY(QStringList shareEmailAddresses READ shareEmailAddresses WRITE setShareEmailAddresses NOTIFY shareEmailAddressesChanged)
    Q_PROPERTY(int idleSuspendDelay READ idleSuspendDelay WRITE setIdleSuspendDelay NOTIFY idleSuspendDelayChanged)
    Q_PROPERTY(int idleToSuspendDelay READ idleToSuspendDelay WRITE setIdleToSuspendDelay NOTIFY idleToSuspendDelayChanged)
    Q_PROPERTY(int powerOffDelay READ powerOffDelay WRITE setPowerOffDelay NOTIFY powerOffDelayChanged)
    Q_PROPERTY(bool powerOffDelaySet READ powerOffDelaySet NOTIFY powerOffDelaySetChanged)
    Q_PROPERTY(QString previousVersion READ previousVersion WRITE setPreviousVersion NOTIFY previousVersionChanged)
    Q_PROPERTY(QString outdatedSoftwareDisabledVersion READ outdatedSoftwareDisabledVersion WRITE setOutdatedSoftwareDisabledVersion NOTIFY outdatedSoftwareDisabledVersionChanged)
    Q_PROPERTY(bool onboardingUpdateScreen READ onboardingUpdateScreen WRITE setOnboardingUpdateScreen NOTIFY onboardingUpdateScreenChanged)
    Q_PROPERTY(bool webInterfaceEnabled READ webInterfaceEnabled WRITE setWebInterfaceEnabled NOTIFY webInterfaceEnabledChanged)
    Q_PROPERTY(bool listMode READ listMode WRITE setListMode NOTIFY listModeChanged)
    Q_PROPERTY(int homeSortOrder READ homeSortOrder WRITE setHomeSortOrder NOTIFY homeSortOrderChanged)
    Q_PROPERTY(int thirdPartySortOrder READ thirdPartySortOrder WRITE setThirdPartySortOrder NOTIFY thirdPartySortOrderChanged)
    Q_PROPERTY(bool showInactiveWarning READ showInactiveWarning WRITE setShowInactiveWarning NOTIFY showInactiveWarningChanged)
    Q_PROPERTY(int gridViewZoomFactor READ gridViewZoomFactor WRITE setGridViewZoomFactor NOTIFY gridViewZoomFactorChanged)
    Q_PROPERTY(QString handwritingConversionLanguage READ handwritingConversionLanguage WRITE setHandwritingConversionLanguage NOTIFY handwritingConversionLanguageChanged)
    Q_PROPERTY(InputFlavorType inputFlavor READ inputFlavor WRITE setInputFlavor NOTIFY inputFlavorChanged)
    Q_PROPERTY(QString inputLocale READ inputLocale WRITE setInputLocale NOTIFY inputLocaleChanged)
    Q_PROPERTY(bool seabirdSetup READ seabirdSetup WRITE setSeabirdSetup NOTIFY seabirdSetupChanged)
    Q_PROPERTY(QString lastOpen READ lastOpen WRITE setLastOpen NOTIFY lastOpenChanged)
    Q_PROPERTY(bool screenshot READ screenshot WRITE setScreenshot NOTIFY screenshotChanged)
    Q_PROPERTY(bool lightSleepEnabled READ lightSleepEnabled WRITE setLightSleepEnabled NOTIFY lightSleepEnabledChanged)
    Q_PROPERTY(bool shapeSnapEnabled READ shapeSnapEnabled WRITE setShapeSnapEnabled NOTIFY shapeSnapEnabledChanged)
    Q_PROPERTY(QSizeF paperSize READ paperSize WRITE setPaperSize NOTIFY paperSizeChanged)
    Q_PROPERTY(bool airplaneMode READ airplaneMode WRITE setAirplaneMode NOTIFY airplaneModeChanged)
    Q_PROPERTY(bool showSleepScreenCarousel READ showSleepScreenCarousel WRITE setShowSleepScreenCarousel NOTIFY showSleepScreenCarouselChanged)
public:
    enum Key {
        AccessibleMode = 0, AirplaneMode = 1, AscendingSort = 2, AutoUpdate = 3, BetaEnrolled = 4,
        EnablePowerLogging = 5, GridViewZoomFactor = 6, HandwritingSearchLanguage = 7, HomeSortOrder = 8,
        IdleSuspendDelay = 9, IdleToSuspendDelay = 10, Keyboard = 11, LastWritingTool = 12, ListMode = 13,
        OnboardingBanner = 14, OnboardingProgress = 15, OnboardingUpdateScreen = 16,
        OutdatedSoftwareDisabledVersion = 17, Password = 18, PreviousVersion = 19, REMARKABLE_RELEASE_APPID = 20,
        RecentTemplates = 21, RemoveLegacyLines = 22, RightHanded = 23, Rotation = 24, Screenshot = 25,
        SeabirdSetupCompleted = 26, ServerAddress = 27, ServiceEnvironment = 28, ShapeSnapEnabled = 29,
        ShowInactiveWarning = 30, ShowSleepScreenCarousel = 31, SleepScreenPath = 32, SuspendPowerOffDelay = 33,
        ThirdPartySortOrder = 34, UpdateChannel = 35, Username = 36, WebInterfaceEnabled = 37, InputFlavor = 38,
        InputLocale = 39, LastOpen = 40, LightSleepEnabled = 41, PaperSize = 42, ToolbarPortraitPosition = 43,
        ToolbarLandscapePosition = 44,
    };
    Q_ENUM(Key)
    enum Environment { Prod = 0, Staging = 1, Dev = 2, QA = 3, Localhost = 4 };
    Q_ENUM(Environment)
    enum class InputFlavorType { Windows = 0, Apple = 1 };
    Q_ENUM(InputFlavorType)

    explicit Settings(QObject *parent = nullptr);

    Environment serviceEnvironment() const { return Environment(get(ServiceEnvironment).toInt()); }
    void setServiceEnvironment(Environment v) { if (put(ServiceEnvironment, int(v))) Q_EMIT serviceEnvironmentChanged(serviceEnvironmentString()); }
    QString setupState() const { return m_store.value(QStringLiteral("settings/SetupState")).toString(); }
    void setSetupState(const QString &v);
    QString serviceEnvironmentString() const;
    QString updateChannelString() const { return get(UpdateChannel).toString(); }
    QString keyboardLanguage() const { return get(Keyboard).toString(); }
    void setKeyboardLanguage(const QString &v) { if (put(Keyboard, v)) Q_EMIT keyboardLanguageChanged(v); }
    bool rightHandMode() const { return get(RightHanded).toBool(); }
    void setRightHandMode(bool v) { if (put(RightHanded, v)) Q_EMIT rightHandModeChanged(v); }
    bool accessibilityMode() const { return get(AccessibleMode).toBool(); }
    void setAccessibilityMode(bool v) { if (put(AccessibleMode, v)) Q_EMIT accessibilityModeChanged(v); }
    bool ascendingOrder() const { return get(AscendingSort).toBool(); }
    void setAscendingOrder(bool v) { if (put(AscendingSort, v)) Q_EMIT ascendingOrderChanged(); }
    QString developerPassword() const { return get(Password).toString(); }
    void setDeveloperPassword(const QString &v) { if (put(Password, v)) Q_EMIT developerPasswordChanged(v); }
    QStringList shareEmailAddresses() const { return m_store.value(QStringLiteral("settings/ShareEmailAddresses")).toStringList(); }
    void setShareEmailAddresses(const QStringList &v);
    int idleSuspendDelay() const { return get(IdleSuspendDelay).toInt(); }
    void setIdleSuspendDelay(int v) { if (put(IdleSuspendDelay, v)) Q_EMIT idleSuspendDelayChanged(v); }
    int idleToSuspendDelay() const { return get(IdleToSuspendDelay).toInt(); }
    void setIdleToSuspendDelay(int v) { if (put(IdleToSuspendDelay, v)) Q_EMIT idleToSuspendDelayChanged(v); }
    int powerOffDelay() const { return get(SuspendPowerOffDelay).toInt(); }
    void setPowerOffDelay(int v) { if (put(SuspendPowerOffDelay, v)) { Q_EMIT powerOffDelayChanged(v); Q_EMIT powerOffDelaySetChanged(true); } }
    bool powerOffDelaySet() const { return m_store.contains(keyName(SuspendPowerOffDelay)); }
    QString previousVersion() const { return get(PreviousVersion).toString(); }
    void setPreviousVersion(const QString &v) { if (put(PreviousVersion, v)) Q_EMIT previousVersionChanged(); }
    QString outdatedSoftwareDisabledVersion() const { return get(OutdatedSoftwareDisabledVersion).toString(); }
    void setOutdatedSoftwareDisabledVersion(const QString &v) { if (put(OutdatedSoftwareDisabledVersion, v)) Q_EMIT outdatedSoftwareDisabledVersionChanged(v); }
    bool onboardingUpdateScreen() const { return get(OnboardingUpdateScreen).toBool(); }
    void setOnboardingUpdateScreen(bool v) { if (put(OnboardingUpdateScreen, v)) Q_EMIT onboardingUpdateScreenChanged(); }
    bool webInterfaceEnabled() const { return get(WebInterfaceEnabled).toBool(); }
    void setWebInterfaceEnabled(bool v) { if (put(WebInterfaceEnabled, v)) Q_EMIT webInterfaceEnabledChanged(v); }
    bool listMode() const { return get(ListMode).toBool(); }
    void setListMode(bool v) { if (put(ListMode, v)) Q_EMIT listModeChanged(v); }
    int homeSortOrder() const { return get(HomeSortOrder).toInt(); }
    void setHomeSortOrder(int v) { if (put(HomeSortOrder, v)) Q_EMIT homeSortOrderChanged(v); }
    int thirdPartySortOrder() const { return get(ThirdPartySortOrder).toInt(); }
    void setThirdPartySortOrder(int v) { if (put(ThirdPartySortOrder, v)) Q_EMIT thirdPartySortOrderChanged(v); }
    bool showInactiveWarning() const { return get(ShowInactiveWarning).toBool(); }
    void setShowInactiveWarning(bool v) { if (put(ShowInactiveWarning, v)) Q_EMIT showInactiveWarningChanged(); }
    int gridViewZoomFactor() const { return get(GridViewZoomFactor).toInt(); }
    void setGridViewZoomFactor(int v) { if (put(GridViewZoomFactor, v)) Q_EMIT gridViewZoomFactorChanged(); }
    QString handwritingConversionLanguage() const { return get(HandwritingSearchLanguage).toString(); }
    void setHandwritingConversionLanguage(const QString &v) { if (put(HandwritingSearchLanguage, v)) { Q_EMIT handwritingConversionLanguageChanged(v); Q_EMIT handwritingSearchLanguageChanged(v); } }
    InputFlavorType inputFlavor() const { return InputFlavorType(get(InputFlavor).toInt()); }
    void setInputFlavor(InputFlavorType v) { if (put(InputFlavor, int(v))) Q_EMIT inputFlavorChanged(v); }
    QString inputLocale() const { return get(InputLocale).toString(); }
    void setInputLocale(const QString &v) { if (put(InputLocale, v)) Q_EMIT inputLocaleChanged(v); }
    bool seabirdSetup() const { return get(SeabirdSetupCompleted).toBool(); }
    void setSeabirdSetup(bool v) { if (put(SeabirdSetupCompleted, v)) Q_EMIT seabirdSetupChanged(v); }
    QString lastOpen() const { return get(LastOpen).toString(); }
    void setLastOpen(const QString &v) { if (put(LastOpen, v)) Q_EMIT lastOpenChanged(); }
    bool screenshot() const { return get(Screenshot).toBool(); }
    void setScreenshot(bool v) { if (put(Screenshot, v)) Q_EMIT screenshotChanged(v); }
    bool lightSleepEnabled() const { return get(LightSleepEnabled).toBool(); }
    void setLightSleepEnabled(bool v) { if (put(LightSleepEnabled, v)) Q_EMIT lightSleepEnabledChanged(v); }
    bool shapeSnapEnabled() const { return get(ShapeSnapEnabled).toBool(); }
    void setShapeSnapEnabled(bool v) { if (put(ShapeSnapEnabled, v)) Q_EMIT shapeSnapEnabledChanged(v); }
    QSizeF paperSize() const { return get(PaperSize).toSizeF(); }
    void setPaperSize(const QSizeF &v) { if (put(PaperSize, v)) Q_EMIT paperSizeChanged(v); }
    bool airplaneMode() const { return get(AirplaneMode).toBool(); }
    void setAirplaneMode(bool v) { if (put(AirplaneMode, v)) Q_EMIT airplaneModeChanged(v); }
    bool showSleepScreenCarousel() const { return get(ShowSleepScreenCarousel).toBool(); }
    void setShowSleepScreenCarousel(bool v) { if (put(ShowSleepScreenCarousel, v)) Q_EMIT showSleepScreenCarouselChanged(v); }

    Q_INVOKABLE QString readFileLocale();
    Q_INVOKABLE QString fileLocaleToInputLocale(const QString &fileLocale);

Q_SIGNALS:
    void developerPasswordChanged(const QString &password);
    void idleSuspendDelayChanged(int delay);
    void idleToSuspendDelayChanged(int delay);
    void keyboardLanguageChanged(const QString &);
    void previousVersionChanged();
    void onboardingUpdateScreenChanged();
    void outdatedSoftwareDisabledVersionChanged(const QString &version);
    void powerOffDelayChanged(int delay);
    void powerOffDelaySetChanged(bool powerOffDelaySet);
    void rightHandModeChanged(bool mode);
    void accessibilityModeChanged(bool mode);
    void shareEmailAddressesChanged();
    void serviceEnvironmentChanged(const QString &environment);
    void updateChannelChanged(const QString &updateChannel);
    void webInterfaceEnabledChanged(bool enabled);
    void listModeChanged(bool listMode);
    void homeSortOrderChanged(int sortOrder);
    void setupStateChanged();
    void thirdPartySortOrderChanged(int sortOrder);
    void showInactiveWarningChanged();
    void gridViewZoomFactorChanged();
    void handwritingConversionLanguageChanged(const QString &handwritingConversionLanguage);
    void handwritingSearchLanguageChanged(const QString &hwsLanguage);
    void inputFlavorChanged(Settings::InputFlavorType flavor);
    void inputLocaleChanged(const QString &locale);
    void seabirdSetupChanged(bool setup);
    void lastOpenChanged();
    void screenshotChanged(bool screenshotEnabled);
    void idleDetailsVisibleChanged(bool visible);
    void idleNameChanged(const QString &name);
    void idleContactChanged(const QString &contact);
    void ascendingOrderChanged();
    void lightSleepEnabledChanged(bool enabled);
    void shapeSnapEnabledChanged(bool enabled);
    void paperSizeChanged(const QSizeF &size);
    void airplaneModeChanged(bool airplaneMode);
    void toolbarPortraitPositionChanged();
    void toolbarLandscapePositionChanged();
    void showSleepScreenCarouselChanged(bool);

public Q_SLOTS:
    bool setValue(Settings::Key key, const QVariant &value);
    QVariant getValue(Settings::Key key, const QVariant &def = {}) const;
    QVariant defaultValue(Settings::Key key) const;
    QString getString(Settings::Key key, const QString &defaultValue = {}) const;
    void setLastWritingTool(const QVariantMap &toolSettings);
    QVariantMap lastWritingTool() const;
    void addShareEmailAddress(const QString &address);
    void removeShareEmailAddress(const QString &address);

private:
    static QString keyName(Key key);
    QVariant get(Key key) const;
    bool put(Key key, const QVariant &value); // true if the value changed
    void emitChanged(Key key);
};
