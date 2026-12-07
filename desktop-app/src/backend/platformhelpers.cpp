#include "platformhelpers.h"
#include "authentication.h"
#include "session.h"

#include "librarystore.h"
#include "scenerender.h"
#include <QBuffer>
#include <QDesktopServices>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QPageSize>
#include <QPainter>
#include <QPdfWriter>
#include <QRegularExpression>
#include <QUrl>
#include <private/qzipwriter_p.h>
#include <QFile>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QOperatingSystemVersion>
#include <QQmlEngine>
#include <QScreen>
#include <QStyleHints>
#include <QWindow>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace {

const char *settingsKeyName(int key)
{
    switch (key) {
    case PlatformHelpers::WindowWidth: return "window/width";
    case PlatformHelpers::WindowHeight: return "window/height";
    case PlatformHelpers::ListMode: return "library/listMode";
    case PlatformHelpers::Uninstalled: return "app/uninstalled";
    case PlatformHelpers::WhatsNewVersionRead: return "app/whatsNewVersionRead";
    case PlatformHelpers::LanguageCode: return "app/languageCode";
    }
    return nullptr;
}

} // namespace

PlatformHelpers::PlatformHelpers(QObject *parent)
    : QObject(parent)
    , m_settings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("reMarkablyLocal"),
                 QStringLiteral("reMarkablyLocal"))
{
}

int PlatformHelpers::doubleClickInterval() const
{
    return QGuiApplication::styleHints()->mouseDoubleClickInterval();
}

int PlatformHelpers::osVersionMajor() const { return QOperatingSystemVersion::current().majorVersion(); }
int PlatformHelpers::osVersionMinor() const { return QOperatingSystemVersion::current().minorVersion(); }
int PlatformHelpers::osVersionMicro() const { return QOperatingSystemVersion::current().microVersion(); }

namespace {
QString localPath(const QString &target)
{
    const QUrl u(target);
    return u.isLocalFile() ? u.toLocalFile() : target;
}
QString safeName(QString n)
{
    n.replace(QRegularExpression(QStringLiteral("[\\/:*?\"<>|]")), QStringLiteral("_"));
    n = n.trimmed();
    return n.isEmpty() ? QStringLiteral("document") : n;
}
} // namespace

// Exports as PDF (rasterised pages, one PDF page per notebook/PDF page), PNG (one file per page, in a
// folder named after the document), SVG (page image embedded in an SVG) or an rm bundle (zip of the raw files).
void PlatformHelpers::exportFile(const QString &filePath, const QVariant &documentId, int exportType, const QString &,
                                 bool, const QList<int> &pages)
{
    auto *store = backend::LibraryStore::instance();
    const QString id = documentId.toString();
    const backend::EntryData *e = store->entry(id);
    if (!e) {
        Q_EMIT errorMessage(tr("Export failed: unknown document"));
        return;
    }
    QString target = localPath(filePath);
    const QString name = safeName(e->visibleName);
    const bool targetIsFile = target.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive);
    QDir().mkpath(targetIsFile ? QFileInfo(target).absolutePath() : target);

    if (exportType == ExportRmBundle) {
        const QString out = QDir(target).filePath(name + QStringLiteral(".rmdoc"));
        QFile::remove(out);
        QZipWriter zip(out);
        if (zip.status() != QZipWriter::NoError) {
            Q_EMIT errorMessage(tr("Export failed: cannot write %1").arg(out));
            return;
        }
        const QDir root(store->root());
        const QStringList top = root.entryList({id + QStringLiteral(".*")}, QDir::Files);
        for (const QString &fn : top) {
            if (fn.endsWith(QStringLiteral(".local")) || fn.endsWith(QStringLiteral(".thumbnails")))
                continue;
            QFile in(root.filePath(fn));
            if (in.open(QIODevice::ReadOnly))
                zip.addFile(fn, in.readAll());
        }
        QDirIterator it(root.filePath(id), QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString p = it.next();
            QFile in(p);
            if (in.open(QIODevice::ReadOnly))
                zip.addFile(root.relativeFilePath(p), in.readAll());
        }
        zip.close();
        return;
    }

    QList<int> idx;
    if (pages.isEmpty())
        for (int i = 0; i < e->pageIds.size(); ++i)
            idx.append(i);
    else
        idx = pages;
    const QSize px(1404, 1872);
    auto page = [&](int i) {
        const render::PageSource src = render::resolvePage(id, i);
        return src.valid ? render::renderPage(src, px) : QImage();
    };

    if (exportType == ExportPdf) {
        const QString out = targetIsFile ? target : QDir(target).filePath(name + QStringLiteral(".pdf"));
        QPdfWriter w(out);
        w.setResolution(227); // 1404 px = 6.2 in, the paper's 227 dpi
        w.setPageSize(QPageSize(QSizeF(px.width() * 72.0 / 227, px.height() * 72.0 / 227), QPageSize::Point));
        w.setPageMargins(QMarginsF(0, 0, 0, 0));
        QPainter p;
        bool first = true;
        for (int i : std::as_const(idx)) {
            const render::PageSource src = render::resolvePage(id, i);
            if (!src.valid)
                continue;
            if (!first)
                w.newPage();
            if (first && !p.begin(&w)) {
                Q_EMIT errorMessage(tr("Export failed: cannot write %1").arg(out));
                return;
            }
            first = false;
            render::paintPage(&p, src, QRectF(0, 0, p.device()->width(), p.device()->height()));
        }
        if (!first)
            p.end();
        return;
    }
    const QString dir = QDir(target).filePath(name);
    QDir().mkpath(dir);
    for (int i : std::as_const(idx)) {
        const QImage img = page(i);
        if (img.isNull())
            continue;
        const QString base = QDir(dir).filePath(QStringLiteral("%1_%2").arg(name).arg(i + 1));
        if (exportType == ExportPng) {
            img.save(base + QStringLiteral(".png"), "PNG");
        } else {
            QByteArray png;
            QBuffer buf(&png);
            buf.open(QIODevice::WriteOnly);
            img.save(&buf, "PNG");
            QFile svg(base + QStringLiteral(".svg"));
            if (svg.open(QIODevice::WriteOnly)) {
                svg.write(QStringLiteral("<svg xmlns=\"http://www.w3.org/2000/svg\" xmlns:xlink=\"http://www.w3.org/1999/xlink\" width=\"%1\" height=\"%2\" viewBox=\"0 0 %1 %2\"><image width=\"%1\" height=\"%2\" xlink:href=\"data:image/png;base64,")
                              .arg(px.width()).arg(px.height()).toUtf8());
                svg.write(png.toBase64());
                svg.write("\"/></svg>");
            }
        }
    }
}

qsizetype PlatformHelpers::topLevelWindowCount() const
{
    qsizetype n = 0;
    for (QWindow *w : QGuiApplication::topLevelWindows())
        if (w->isVisible())
            ++n;
    return n;
}

double PlatformHelpers::displayRefreshRate()
{
    QScreen *s = QGuiApplication::primaryScreen();
    return s ? s->refreshRate() : 60.0;
}

void PlatformHelpers::openUrl(const QUrl &url)
{
    QDesktopServices::openUrl(url);
}

bool PlatformHelpers::envVariableIsSet(const QString &envVariable)
{
    return qEnvironmentVariableIsSet(envVariable.toLocal8Bit().constData());
}

QString PlatformHelpers::buildDate() const
{
    return QStringLiteral(__DATE__);
}

QString PlatformHelpers::aboutText() const
{
    QFile f(QStringLiteral(":/misc/about.txt"));
    return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString();
}

void PlatformHelpers::openFileChooser()
{
    // The QML import dialog (FileDialog) is used on desktop; nothing to do natively.
}

void PlatformHelpers::setValue(int key, const QVariant &value)
{
    if (const char *name = settingsKeyName(key))
        m_settings.setValue(QLatin1String(name), value);
}

QVariant PlatformHelpers::getValue(int key, const QVariant &defaultValue)
{
    const char *name = settingsKeyName(key);
    if (!name)
        return defaultValue;
    QVariant v = m_settings.value(QLatin1String(name), defaultValue);
    // QSettings returns strings from INI files; give QML the type the default had.
    if (defaultValue.isValid() && v.metaType() != defaultValue.metaType() && v.canConvert(defaultValue.metaType()))
        v.convert(defaultValue.metaType());
    return v;
}

void PlatformHelpers::handleDocumentAccepted(const QUrl &selectedDocument, const QString &visualName,
                                             const QVariant &parentId, bool scanned, bool deleteLater)
{
    Q_EMIT documentAccepted(selectedDocument, visualName, parentId, scanned, deleteLater);
}

void PlatformHelpers::openFile(const QUrl &url)
{
    QDesktopServices::openUrl(url);
}

void PlatformHelpers::setInhibitSleep(bool inhibit, const QString &)
{
#ifdef Q_OS_WIN
    SetThreadExecutionState(inhibit ? (ES_CONTINUOUS | ES_SYSTEM_REQUIRED) : ES_CONTINUOUS);
#else
    Q_UNUSED(inhibit)
#endif
}

// --- PlatformApp -------------------------------------------------------------

PlatformApp::PlatformApp(QObject *parent)
    : XoApp(parent)
{
}

void PlatformApp::logout()
{
    // The QML-facing Authentication singleton owns the token lifecycle.
    for (QObject *o : QCoreApplication::instance()->children())
        if (auto *auth = qobject_cast<Authentication *>(o)) {
            auth->logout();
            return;
        }
    backend::Session::instance()->clear();
}

bool PlatformApp::shouldShowWhatsNew(const QString &version) const
{
    QSettings s(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("reMarkablyLocal"),
                QStringLiteral("reMarkablyLocal"));
    return s.value(QStringLiteral("app/whatsNewVersionRead")).toString() != version;
}

QJsonObject PlatformApp::whatsNewJson() const
{
    QFile f(QStringLiteral(":/misc/whatsnew_desktop.json"));
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return QJsonDocument::fromJson(f.readAll()).object();
}
