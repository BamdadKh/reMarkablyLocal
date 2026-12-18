#include "appupdater.h"

#include "session.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QSettings>

namespace backend {

namespace {

const auto kSetting = QStringLiteral("update/automatically");

QString appDir() { return QCoreApplication::applicationDirPath(); }
// everything an update needs is kept here until it is applied
QString updateDir() { return appDir() + QStringLiteral("/update"); }

QByteArray hashOf(const QString &file)
{
    QFile in(file);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!in.open(QIODevice::ReadOnly) || !hash.addData(&in))
        return {};
    return hash.result().toHex();
}

int installedVersion()
{
    QFile file(updateDir() + QStringLiteral("/version"));
    return file.open(QIODevice::ReadOnly) ? file.readAll().trimmed().toInt() : 0;
}

bool write(const QString &file, const QByteArray &data)
{
    QDir().mkpath(QFileInfo(file).path());
    QFile out(file);
    return out.open(QIODevice::WriteOnly) && out.write(data) == data.size();
}

// Run once the app has closed. The new program is started with --check first: if it cannot even load, the old
// files come back.
const auto kApply = R"($app = $args[0]; $id = [int]$args[1]
Wait-Process -Id $id -ErrorAction SilentlyContinue
$staged = Join-Path $app 'update\staged'; $old = Join-Path $app 'update\old'
if (-not (Test-Path (Join-Path $app 'update\ready'))) { return }
Remove-Item -Recurse -Force $old -ErrorAction SilentlyContinue
# another window of the app holds the files: leave it for when that one closes
if (Get-Process reMarkablyLocal -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq (Join-Path $app 'reMarkablyLocal.exe') }) { return }
$files = Get-ChildItem -Recurse -File $staged | ForEach-Object { $_.FullName.Substring($staged.Length + 1) }
foreach ($file in $files) {
    $now = Join-Path $app $file
    if (Test-Path $now) {
        New-Item -ItemType Directory -Force (Split-Path (Join-Path $old $file)) | Out-Null
        Copy-Item $now (Join-Path $old $file) -Force
    }
    New-Item -ItemType Directory -Force (Split-Path $now) | Out-Null
    Copy-Item (Join-Path $staged $file) $now -Force
    if (-not $?) { Copy-Item (Join-Path $old '*') $app -Recurse -Force; return }
}
$check = Start-Process (Join-Path $app 'reMarkablyLocal.exe') --check -PassThru -Wait
if ($check.ExitCode -ne 0) { Copy-Item (Join-Path $old '*') $app -Recurse -Force }
# noted either way, so a build that does not start is not fetched again
Move-Item (Join-Path $app 'update\ready') (Join-Path $app 'update\version') -Force
Remove-Item -Recurse -Force $staged
)";

} // namespace

AppUpdater *AppUpdater::instance()
{
    static AppUpdater *updater = new AppUpdater(qApp);
    return updater;
}

AppUpdater::AppUpdater(QObject *parent) : QObject(parent), m_network(new QNetworkAccessManager(this))
{
    connect(Session::instance(), &Session::userTokenChanged, this, &AppUpdater::changed);
    connect(&m_timer, &QTimer::timeout, this, &AppUpdater::check);
    connect(qApp, &QCoreApplication::aboutToQuit, this, &AppUpdater::applyOnQuit);
    m_timer.start(30 * 60 * 1000);
    QTimer::singleShot(30 * 1000, this, &AppUpdater::check); // once the app has settled and signed in
}

bool AppUpdater::enabled() const
{
    return QSettings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("reMarkablyLocal"),
                     QStringLiteral("reMarkablyLocal")).value(kSetting, true).toBool();
}

void AppUpdater::setEnabled(bool on)
{
    QSettings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("reMarkablyLocal"),
              QStringLiteral("reMarkablyLocal")).setValue(kSetting, on);
    emit changed();
    if (on)
        check();
}

bool AppUpdater::available() const
{
    return !Session::instance()->cloudOverride().isEmpty() && !Session::instance()->userToken().isEmpty();
}

bool AppUpdater::ready() const { return QFile::exists(updateDir() + QStringLiteral("/ready")); }

void AppUpdater::get(const QString &path, std::function<void(bool, const QByteArray &)> done)
{
    const QString host = Session::instance()->storageHost();
    QNetworkRequest request(QUrl((host.contains(QLatin1String("://")) ? host : QStringLiteral("https://") + host) + path));
    request.setRawHeader("Authorization", "Bearer " + Session::instance()->userToken().toUtf8());
    request.setTransferTimeout(120000);
    QNetworkReply *reply = m_network->get(request);
    connect(reply, &QNetworkReply::finished, this, [reply, done] {
        reply->deleteLater();
        done(reply->error() == QNetworkReply::NoError, reply->readAll());
    });
}

void AppUpdater::check()
{
    // a folder with a CMake cache is a build in progress, not an installed app
    if (m_busy || !enabled() || !available() || QFile::exists(appDir() + QStringLiteral("/CMakeCache.txt")))
        return;
    m_busy = true;
    get(QStringLiteral("/update/v1/app/manifest"), [this](bool ok, const QByteArray &text) {
        int version = 0;
        QList<File> changed;
        for (const QByteArray &line : text.split('\n')) {
            if (line.startsWith("version "))
                version = line.mid(8).toInt();
            if (!line.startsWith("file "))
                continue;
            // file <sha256> <size> <path>, and the path may hold spaces
            const qsizetype size = line.indexOf(' ', 5), name = line.indexOf(' ', size + 1);
            const File file{QString::fromUtf8(line.mid(name + 1)), line.mid(5, size - 5)};
            // nothing outside the app's own folder
            const QString clean = QDir::cleanPath(file.path);
            if (size < 0 || name < 0 || clean != file.path || !QDir::isRelativePath(clean) || clean.startsWith(QLatin1String("..")))
                return void(m_busy = false);
            if (hashOf(appDir() + QLatin1Char('/') + file.path) != file.sha256)
                changed.append(file);
        }
        if (!ok || version <= installedVersion() || changed.isEmpty()) {
            m_busy = false;
            return;
        }
        QFile::remove(updateDir() + QStringLiteral("/ready"));
        QDir(updateDir() + QStringLiteral("/staged")).removeRecursively();
        download(changed, version);
    });
}

void AppUpdater::download(QList<File> files, int version)
{
    if (files.isEmpty()) {
        write(updateDir() + QStringLiteral("/ready"), QByteArray::number(version));
        m_busy = false;
        emit changed();
        return;
    }
    const File file = files.takeFirst();
    get(QStringLiteral("/update/v1/app/") + QString::fromLatin1(file.sha256),
        [this, file, files, version](bool ok, const QByteArray &data) {
            if (!ok || QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex() != file.sha256
                || !write(updateDir() + QStringLiteral("/staged/") + file.path, data)) {
                m_busy = false; // the next check starts over
                return;
            }
            download(files, version);
        });
}

void AppUpdater::applyOnQuit()
{
    if (!ready() || !enabled())
        return;
    const QString script = updateDir() + QStringLiteral("/apply.ps1");
    if (!write(script, QByteArray(kApply)))
        return;
    QProcess process;
    process.setProgram(QStringLiteral("powershell.exe"));
    process.setArguments({QStringLiteral("-NoProfile"), QStringLiteral("-ExecutionPolicy"), QStringLiteral("Bypass"),
                          QStringLiteral("-WindowStyle"), QStringLiteral("Hidden"), QStringLiteral("-File"),
                          QDir::toNativeSeparators(script), QDir::toNativeSeparators(appDir()),
                          QString::number(QCoreApplication::applicationPid())});
    process.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments *args) {
        args->flags |= 0x08000000; // CREATE_NO_WINDOW
    });
    process.startDetached();
}

} // namespace backend
