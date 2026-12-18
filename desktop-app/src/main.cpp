// reMarkablyLocal: reconstructed entry point for the reMarkable desktop UI.
// Loads the original QML (qrc:/qml/main.qml) against the reconstructed backend.
#include <QQmlPropertyMap>
#include <QApplication>
#include <QStyleHints>
#include <QDir>
#include <QFontDatabase>
#include <QIcon>
#include <QLoggingCategory>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QSettings>
#include <QStandardPaths>
#include <QDirIterator>
#include <QSet>
#include <QTimer>
#include <QQuickWindow>
#include <QtQml>
#include <QQmlExpression>
#include <QJsonDocument>

#include "appupdater.h"
#include "documentcover.h"
#include "documentsearch.h"
#include "historyclient.h"
#include "pentool.h"
#include "screenshare.h"
#include "devicerecovery.h"
#include "stubs.h"
#include "authentication.h"
#include "platformhelpers.h"
#include "clipboard.h"
#include "userinfo.h"
#include "arkimage.h"
#include "dragicon.h"
#include "libraryqml.h"
#include "librarystore.h"
#include "settings.h"
#include "syncinterface.h"
#include "linkprovider.h"
#include "sceneview.h"
#include "rmlines.h"
#include "scenelinkhandler.h"
#include "selectionimage.h"
#include "recognizer.h"
#include "documentcontroller.h"
#include "pageselection.h"
#include "language.h"

void registerStubTypes(const QSet<QString> &skip);

namespace {

struct GlobalObject {
    const char *qmlName;           // identifier used by the QML
    void (*registerAs)(const char *name, QObject *parent); // creates the instance and registers it
};

// Registers a singleton instance with its real type, so QML also sees its enums
// (Authentication.LoginResult.Ok, PlatformHelpers.WindowWidth, ...).
template <typename T>
void registerGlobal(const char *name, QObject *parent)
{
    auto *obj = new T(parent);
    QQmlEngine::setObjectOwnership(obj, QQmlEngine::CppOwnership);
    for (const char *uri : {"com.remarkable", "xofm.libs.library"})
        qmlRegisterSingletonInstance<T>(uri, 1, 0, name, obj);
}

// Context objects the original QML reads as globals (Settings.foo, Library.bar, ...).
// Mapping recovered from the QML usage + moc metadata; see docs/RECONSTRUCTION.md.
const GlobalObject kGlobals[] = {
    // registered in PlatformApp::createMembers() (src/platformapp.cpp in the original)
    {"LinkProvider", &registerGlobal<::LinkProviderWrapper>},
    {"NetworkClient", &registerGlobal<::NetworkClient>}, // loginUrl/userAgent come from rmstub defaults
    {"DocumentImporter", &registerGlobal<xofm::libs::library::DocumentImporter>},
    // other globals used by the QML
    {"Settings", &registerGlobal<::Settings>},
    {"PlatformHelpers", &registerGlobal<::PlatformHelpers>},
    {"PlatformApp", &registerGlobal<::PlatformApp>},
    {"Library", &registerGlobal<xofm::libs::library::qml::LibraryFacade>},
    {"LibraryController", &registerGlobal<xofm::libs::library::LibraryController>},
    {"DocumentController", &registerGlobal<xofm::libs::library::DocumentController>},
    {"DocumentSelection", &registerGlobal<xofm::libs::library::DocumentSelection>},
    {"DocumentSync", &registerGlobal<xofm::libs::syncinterface::DocumentSyncInterface>},
    {"Clipboard", &registerGlobal<::Clipboard>},
    {"UserInfo", &registerGlobal<xofm::libs::user::UserInfo>},
    {"Authentication", &registerGlobal<::Authentication>},
    {"ScreenShareClient", &registerGlobal<screenshare::ClientFacade>},
    {"Recognizer", &registerGlobal<::Recognizer>},
    {"LanguageSettings", &registerGlobal<xofm::libs::localization::LanguageSettings>},
    {"HandwritingLanguageModel", &registerGlobal<::HandwritingLanguageModel>},
    {"Notifications", &registerGlobal<::Notifications>},
    {"Templates", &registerGlobal<::Templates>},
    {"FeatureToggles", &registerGlobal<xofm::libs::user::FeatureToggles>},
};

void loadFonts()
{
    QDirIterator it(QStringLiteral(":/"), {QStringLiteral("*.ttf"), QStringLiteral("*.otf")},
                    QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext())
        QFontDatabase::addApplicationFont(it.next());
}

// The app used to be called LocalRemarkable: move its settings (with the login) and library to the new name.
void adoptOldDataFolder()
{
    const QDir roaming(QDir::cleanPath(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
                                       + QStringLiteral("/../..")));
    const auto move = [&roaming](const QString &from, const QString &to) {
        if (roaming.exists(from) && !roaming.exists(to))
            QDir().rename(roaming.filePath(from), roaming.filePath(to));
    };
    move(QStringLiteral("LocalRemarkable"), QStringLiteral("reMarkablyLocal"));
    move(QStringLiteral("reMarkablyLocal/LocalRemarkable"), QStringLiteral("reMarkablyLocal/reMarkablyLocal"));
    move(QStringLiteral("reMarkablyLocal/LocalRemarkable.ini"), QStringLiteral("reMarkablyLocal/reMarkablyLocal.ini"));
}

} // namespace

int main(int argc, char *argv[])
{
    // the updater starts a new build once with this: getting here means its libraries load
    if (argc > 1 && qstrcmp(argv[1], "--check") == 0)
        return 0;
    // Separate identity from the official app: its data lives in %APPDATA%/reMarkablyLocal,
    // never in the official %APPDATA%/remarkable/desktop folder.
    QApplication::setOrganizationName(QStringLiteral("reMarkablyLocal"));
    QApplication::setApplicationName(QStringLiteral("reMarkablyLocal"));
    // Test hook: keep settings and the saved login somewhere else, so a test run can't touch the real ones.
    if (qEnvironmentVariableIsSet("RM_SETTINGS_DIR"))
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, qEnvironmentVariable("RM_SETTINGS_DIR"));
    else
        adoptOldDataFolder();
    QApplication::setApplicationVersion(QStringLiteral("3.29.0-local"));
    QQuickStyle::setStyle(QStringLiteral("Basic"));

    QApplication app(argc, argv);
    // --server <host> saves the address of your own server; --server official goes back to reMarkable's.
    const QStringList args = app.arguments();
    if (const qsizetype at = args.indexOf(QStringLiteral("--server")); at > 0 && at + 1 < args.size()) {
        QString server = args.at(at + 1).trimmed();
        while (server.endsWith(QLatin1Char('/')))
            server.chop(1);
        QSettings store(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("reMarkablyLocal"),
                        QStringLiteral("reMarkablyLocal"));
        if (server.isEmpty() || server == QLatin1String("official"))
            store.remove(QStringLiteral("server/host"));
        else
            store.setValue(QStringLiteral("server/host"), server);
    }
    // With your own server, the sign-in screens send you to its web site, not reMarkable's.
    QString own = qEnvironmentVariable("RM_CLOUD_HOST");
    if (own.isEmpty())
        own = QSettings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("reMarkablyLocal"),
                        QStringLiteral("reMarkablyLocal")).value(QStringLiteral("server/host")).toString();
    if (own.startsWith(QLatin1String("https://")))
        own.remove(0, 8);
    if (!own.isEmpty() && !own.contains(QLatin1String("://")))
        qputenv("RM_STUB_PROPS", QStringLiteral("AbstractNetworkClient.loginUrl=%1;NetworkClient.loginUrl=%1;%2")
                                     .arg(own, qEnvironmentVariable("RM_STUB_PROPS")).toUtf8());
    // The UI is designed for a light palette (menu text uses palette.text); keep it light even
    // when Windows is in dark mode.
    QGuiApplication::styleHints()->setColorScheme(Qt::ColorScheme::Light);
    app.setWindowIcon(QIcon(QStringLiteral(":/images/remarkable.png")));
    loadFonts();

    // Globals are singleton instances (as in the original). A QML type of the same
    // name would shadow them, so the stub type registration skips these names.
    QSet<QString> singletonNames;
    for (const auto &g : kGlobals)
        singletonNames.insert(QString::fromLatin1(g.qmlName));
    registerStubTypes(singletonNames);
    // explicit qmlRegisterType names from the original PlatformApp::createMembers()
    qmlRegisterSingletonInstance("com.remarkable", 1, 0, "VersionHistory", backend::HistoryClient::instance());
    qmlRegisterSingletonInstance("com.remarkable", 1, 0, "AppUpdater", backend::AppUpdater::instance());
    qmlRegisterSingletonInstance("com.remarkable", 1, 0, "PenTool", PenTool::instance()); // our own: pen drawing
    qmlRegisterType<screenshare::Painter>("com.remarkable", 1, 0, "ScreenSharePainter");
    qmlRegisterType<xofm::libs::recovery::DeviceRecovery>("xofm.libs.recovery", 1, 0, "DeviceRecovery");
    qmlRegisterType<xofm::libs::recovery::DeviceRecovery>("com.remarkable", 1, 0, "DeviceRecovery");
    qmlRegisterType<TriangleItem>("com.remarkable", 1, 0, "Triangle");
    qmlRegisterType<PageSelection>("com.remarkable", 1, 0, "PageSelection");
    qmlRegisterType<DocumentCover>("com.remarkable", 1, 0, "DocumentCover");
    qmlRegisterType<DocumentSearchController>("com.remarkable", 1, 0, "DocumentSearchController");
    qmlRegisterType<PageSearchResultOverlayItem>("com.remarkable", 1, 0, "PageSearchResultOverlayItem");
    qmlRegisterSingletonType<ark::controls::ArkImageDataProvider>("ark.controls", 1, 0, "ArkImageDataProvider",
        [](QQmlEngine *, QJSEngine *) -> QObject * { return new ark::controls::ArkImageDataProvider; });

    // library (src/backend/libraryqml.h): data types are uncreatable, views are created by the QML
    for (const char *uri : {"com.remarkable", "xofm.libs.library"}) {
        const QString why = QStringLiteral("obtained from Library.entryForId()");
        qmlRegisterUncreatableType<Entry>(uri, 1, 0, "Entry", why);
        qmlRegisterUncreatableType<Document>(uri, 1, 0, "Document", why);
        qmlRegisterUncreatableType<Collection>(uri, 1, 0, "Collection", why);
        qmlRegisterUncreatableType<QmlEntryWrapper>(uri, 1, 0, "QmlEntryWrapper", why);
        qmlRegisterUncreatableType<QmlDocumentWrapper>(uri, 1, 0, "QmlDocumentWrapper", why);
        qmlRegisterUncreatableType<QmlCollectionWrapper>(uri, 1, 0, "QmlCollectionWrapper", why);
        qmlRegisterType<LibraryView>(uri, 1, 0, "LibraryView");
        qmlRegisterType<LibraryNavigator>(uri, 1, 0, "LibraryNavigator");
        qmlRegisterType<LibrarySearch>(uri, 1, 0, "LibrarySearch");
        qmlRegisterType<ThumbnailProvider>(uri, 1, 0, "ThumbnailProvider");
    }
    // document view (src/backend/sceneview.h)
    qmlRegisterType<SceneView>("com.remarkable", 1, 0, "SceneView");
    qmlRegisterType<SceneLinkHandler>("com.remarkable", 1, 0, "SceneLinkHandler");
    qmlRegisterType<SelectionImage>("com.remarkable", 1, 0, "SelectionImage");
    qmlRegisterType<::RecognitionJob>("com.remarkable", 1, 0, "RecognitionJob");
    qmlRegisterType<SceneController>("com.remarkable", 1, 0, "SceneController");
    qmlRegisterType<SceneTileManager>("com.remarkable", 1, 0, "SceneTileManager");
    for (const char *uri : {"com.remarkable", "xofm.libs.sceneview"})
        qmlRegisterType<xofm::libs::sceneview::SceneLayersModel>(uri, 1, 0, "SceneLayersModel");
    backend::LibraryStore::instance(); // loads the local library before the QML asks for it

    // Test hook: RM_RENDER_PAGES="<docId>:<page>:<out.png>[:<width>];..." renders pages with the
    // document renderer (no UI) and quits. Used to compare against the official app's thumbnails.
    const QString renderPages = qEnvironmentVariable("RM_RENDER_PAGES");
    if (!renderPages.isEmpty()) {
        for (const QString &job : renderPages.split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
            const QStringList f = job.split(QLatin1Char(':'));
            if (f.size() < 3)
                continue;
            const QString out = f.size() >= 4 && f[2].size() == 1 ? f[2] + QLatin1Char(':') + f[3] : f[2];
            const int width = f.size() >= 5 ? f[4].toInt() : (f.size() == 4 && f[2].size() != 1 ? f[3].toInt() : 702);
            const render::PageSource src = render::resolvePage(f[0], f[1].toInt());
            const QImage img = render::renderPage(src, QSize(width, int(width * src.paperSize.height() / std::max(1.0, src.paperSize.width()))));
            qInfo().noquote() << "RM_RENDER_PAGES:" << f[0] << f[1] << (img.save(out) ? "ok" : "failed") << out
                              << "template" << src.templateName << "source page" << src.sourcePage << "paper" << src.paperSize;
        }
        return 0;
    }

    // Test hook: RM_RM_SELFTEST=<file.rm> checks that the layer/text block writers reproduce the file's own blocks.
    const QString rmSelftest = qEnvironmentVariable("RM_RM_SELFTEST");
    if (!rmSelftest.isEmpty()) {
        QFile f(rmSelftest);
        const QByteArray bytes = f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
        rm::TextModel tm;
        const bool textOk = rm::readTextModel(bytes, tm) && (!tm.present || rm::writeTextModel(bytes, tm) == bytes);
        qInfo().noquote() << "RM_RM_SELFTEST: layer template" << (rm::layerBlocksMatchTemplate(bytes) ? "match" : "MISMATCH")
                          << "text roundtrip" << (tm.present ? (textOk ? "identical" : "DIFFERENT") : "no text block");
        return 0;
    }

    for (const auto &g : kGlobals)
        g.registerAs(g.qmlName, &app);

    QQmlApplicationEngine engine;
    engine.addImageProvider(QStringLiteral("ArkImageProvider"), new ark::controls::ArkImageProvider);
    engine.addImageProvider(QStringLiteral("dragicon"), new DragIconImageProvider);
    engine.addImportPath(QStringLiteral("qrc:/qml"));
    engine.addImportPath(QStringLiteral("qrc:/ark-imports"));
    engine.addImportPath(QStringLiteral("qrc:/qt/qml"));
    engine.addImportPath(QStringLiteral("qrc:/"));
    // plain context values set by the original main()/PlatformApp
    auto *ctx = engine.rootContext();
    ctx->setContextProperty(QStringLiteral("squishEnabled"), false);
    ctx->setContextProperty(QStringLiteral("appVersion"), QCoreApplication::applicationVersion());
    ctx->setContextProperty(QStringLiteral("appBuild"), QStringLiteral("1804"));
    ctx->setContextProperty(QStringLiteral("qtVersion"), QString::fromLatin1(qVersion()));
    ctx->setContextProperty(QStringLiteral("dpiScale"), 1.0);
    ctx->setContextProperty(QStringLiteral("debugBuild"), false);
    ctx->setContextProperty(QStringLiteral("itemInspector"), false);
    ctx->setContextProperty(QStringLiteral("dragicon"), QString());

    QObject::connect(&engine, &QQmlApplicationEngine::objectCreationFailed, &app,
                     [] { QCoreApplication::exit(1); }, Qt::QueuedConnection);
    if (auto *language = engine.singletonInstance<xofm::libs::localization::LanguageSettings *>("com.remarkable", "LanguageSettings"))
        QObject::connect(language, &xofm::libs::localization::LanguageSettings::languageCodeChanged, &engine, &QQmlEngine::retranslate);
    engine.load(QUrl(QStringLiteral("qrc:/qml/main.qml")));

    // Test hook: RM_TEST_LOGIN_CODE=<code> runs the pairing flow as if typed into the login page.
    const QString testCode = qEnvironmentVariable("RM_TEST_LOGIN_CODE");
    if (!testCode.isEmpty()) {
        QTimer::singleShot(2000, &app, [testCode] {
            for (QObject *o : QCoreApplication::instance()->children())
                if (auto *auth = qobject_cast<Authentication *>(o))
                    auth->legacyLogin(testCode);
        });
    }

    // Test hook: RM_TEST_JS="<js>;;<js>;;..." evaluates each step in the scope of main.qml (its ids are
    // visible, e.g. _entryModel; the global singletons are available as $<Name>, and $store keeps
    // values between steps), one step per second starting after 3 s, logging each result.
    const QString testJs = qEnvironmentVariable("RM_TEST_JS");
    if (!testJs.isEmpty()) {
        const QStringList steps = testJs.split(QStringLiteral(";;"));
        auto *store = new QQmlPropertyMap(&app);
        auto *scope = new QQmlContext(qmlContext(engine.rootObjects().value(0)), &app);
        scope->setContextProperty(QStringLiteral("$store"), store);
        for (const auto &g : kGlobals) {
            if (QObject *o = engine.singletonInstance<QObject *>("com.remarkable", g.qmlName))
                scope->setContextProperty(QLatin1Char('$') + QLatin1String(g.qmlName), o);
        }
        for (int i = 0; i < steps.size(); ++i) {
            QTimer::singleShot(3000 + 1000 * i, &app, [&engine, scope, step = steps.at(i)] {
                const auto roots = engine.rootObjects();
                if (roots.isEmpty())
                    return;
                QQmlExpression expr(scope, roots.first(), step);
                const QVariant result = expr.evaluate();
                if (expr.hasError())
                    qWarning().noquote() << "RM_TEST_JS error:" << step << "->" << expr.error().toString();
                else
                    qWarning().noquote() << "RM_TEST_JS:" << step << "->" << QJsonDocument::fromVariant(QVariantList{result}).toJson(QJsonDocument::Compact);
            });
        }
    }

    // Test hook: RM_SCREENSHOT=<file.png> saves the main window after a few seconds and quits.
    const QString shot = qEnvironmentVariable("RM_SCREENSHOT");
    if (!shot.isEmpty()) {
        QTimer::singleShot(qEnvironmentVariableIntValue("RM_SCREENSHOT_MS") > 0 ? qEnvironmentVariableIntValue("RM_SCREENSHOT_MS") : 6000, &app, [&engine, shot] {
            const auto roots = engine.rootObjects();
            if (auto *w = roots.isEmpty() ? nullptr : qobject_cast<QQuickWindow *>(roots.first()))
                w->grabWindow().save(shot);
            QCoreApplication::quit();
        });
    }
    return app.exec();
}
