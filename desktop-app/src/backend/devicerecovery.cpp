#include "devicerecovery.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

Q_LOGGING_CATEGORY(lcRecovery, "rm.recovery")

namespace xofm::libs::recovery {

namespace {

// Next to the app, else the official app's install folder. RM_RECOVER_EXE (tests) replaces both,
// so that a test with a wrong path can never reach the real tool.
QString toolPath()
{
    const QString set = qEnvironmentVariable("RM_RECOVER_EXE");
    if (!set.isEmpty())
        return QFileInfo(set).isFile() ? set : QString();
    const QStringList paths{QCoreApplication::applicationDirPath() + QStringLiteral("/rm_recover.exe"),
                            qEnvironmentVariable("ProgramFiles", QStringLiteral("C:/Program Files"))
                                + QStringLiteral("/reMarkable/rm_recover.exe")};
    for (const QString &p : paths)
        if (!p.isEmpty() && QFileInfo(p).isFile())
            return p;
    return {};
}

void keepAwake(bool on)
{
#ifdef Q_OS_WIN
    SetThreadExecutionState(on ? ES_CONTINUOUS | ES_SYSTEM_REQUIRED : ES_CONTINUOUS);
#else
    Q_UNUSED(on)
#endif
}

} // namespace

void DeviceRecovery::discoverDevice()
{
    if (m_busy)
        return;
    setDiscover(PENDING);
    run(QStringLiteral("discover-device"));
}

void DeviceRecovery::startRecovery(bool keepUserData)
{
    if (m_busy)
        return;
    m_progress = 0;
    m_lastTask.clear();
    Q_EMIT progressChanged();
    Q_EMIT lastTaskChanged();
    setRecovery(PENDING);
    // flashing only ever follows a successful discovery
    if (m_discover != OK) {
        finish(QStringLiteral("restore"), false);
        return;
    }
    // "restore" rewrites the system and leaves the user partition; "reset" erases that too
    run(keepUserData ? QStringLiteral("restore") : QStringLiteral("reset"));
}

void DeviceRecovery::run(const QString &command)
{
    m_busy = true;
    m_buffer.clear();
    const QString tool = toolPath();
    if (tool.isEmpty()) {
        qCWarning(lcRecovery) << "rm_recover.exe not found (install the official reMarkable app)";
        QMetaObject::invokeMethod(this, [this, command] { finish(command, false); }, Qt::QueuedConnection);
        return;
    }
    // No parent: closing the settings page must not kill a flash half way. It deletes itself.
    auto *process = new QProcess;
    process->setProcessChannelMode(QProcess::MergedChannels);
    const bool flashing = command != QLatin1String("discover-device");
    const QPointer<DeviceRecovery> self(this);
    const auto drain = [self, process, command](bool all) {
        const QByteArray data = process->readAll();
        if (!self)
            return;
        self->m_buffer += data;
        qsizetype end;
        while ((end = self->m_buffer.indexOf('\n')) >= 0) {
            const QByteArray line = self->m_buffer.left(end);
            self->m_buffer.remove(0, end + 1);
            self->handleLine(command, line);
        }
        if (all && !self->m_buffer.isEmpty()) {
            self->handleLine(command, self->m_buffer);
            self->m_buffer.clear();
        }
    };
    const auto done = [self, process, command, flashing](bool ok) {
        if (flashing)
            keepAwake(false);
        process->deleteLater();
        if (self)
            self->finish(command, ok);
    };
    QObject::connect(process, &QProcess::readyRead, process, [drain] { drain(false); });
    QObject::connect(process, &QProcess::finished, process, [drain, done](int code, QProcess::ExitStatus status) {
        drain(true);
        qCInfo(lcRecovery) << "tool finished with" << code << status;
        done(status == QProcess::NormalExit && code == 0);
    });
    QObject::connect(process, &QProcess::errorOccurred, process, [done, process](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart)
            return; // finished() follows
        qCWarning(lcRecovery) << "cannot start the tool:" << process->errorString();
        done(false);
    });
    if (flashing)
        keepAwake(true);
    qCInfo(lcRecovery) << "running" << tool << command;
    process->start(tool, {QStringLiteral("--trace-json"), command});
}

// One tracing record: {"fields": {"command", "status": "OK"|"FAIL"|..., "progress", "task"}, ...}
void DeviceRecovery::handleLine(const QString &command, const QByteArray &line)
{
    qCDebug(lcRecovery) << "tool says:" << line;
    const qsizetype from = line.indexOf('{'), to = line.lastIndexOf('}');
    if (from < 0 || to < from)
        return;
    const QJsonObject fields = QJsonDocument::fromJson(line.mid(from, to - from + 1)).object()
                                   .value(QLatin1String("fields")).toObject();
    if (fields.value(QLatin1String("command")).toString() != command)
        return;
    const QString status = fields.value(QLatin1String("status")).toString();
    const Result result = status == QLatin1String("OK") ? OK : status == QLatin1String("FAIL") ? FAIL : PENDING;
    if (command == QLatin1String("discover-device")) {
        setDiscover(result);
        return;
    }
    const double progress = fields.value(QLatin1String("progress")).toDouble(-1);
    if (progress >= 0) {
        m_progress = progress;
        Q_EMIT progressChanged();
    }
    const QString task = fields.value(QLatin1String("task")).toString();
    if (!task.isEmpty()) {
        m_lastTask = task;
        Q_EMIT lastTaskChanged();
    }
    setRecovery(result);
}

void DeviceRecovery::finish(const QString &command, bool processOk)
{
    m_busy = false;
    // success needs both: the tool said OK and it exited cleanly
    if (command == QLatin1String("discover-device")) {
        if (!processOk || m_discover != OK)
            setDiscover(FAIL);
        Q_EMIT discoverDeviceFinished();
        return;
    }
    if (!processOk || m_recovery != OK)
        setRecovery(FAIL);
    // a new discovery is needed before another flash
    setDiscover(PENDING);
    Q_EMIT recoveryFinished();
}

void DeviceRecovery::setDiscover(Result r)
{
    if (m_discover == r)
        return;
    m_discover = r;
    Q_EMIT discoverDeviceResultChanged();
}

void DeviceRecovery::setRecovery(Result r)
{
    if (m_recovery == r)
        return;
    m_recovery = r;
    Q_EMIT recoveryResultChanged();
}

} // namespace xofm::libs::recovery
