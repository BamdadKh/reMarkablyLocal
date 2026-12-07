#include "syncinterface.h"

#include "cloudsync.h"

#include <QCoreApplication>
#include <QQmlEngine>
#include <QTimer>

using backend::CloudSync;

namespace xofm::libs::syncinterface {

void Checker::startCheck()
{
    if (m_running)
        return;
    m_running = true;
    Q_EMIT stateChanged(1);
    CloudSync::instance()->check([this](bool ok, const QString &detail) {
        m_running = false;
        m_error = !ok;
        m_status.m_text = ok ? QCoreApplication::translate("CheckSyncDialog", "Sync is working")
                             : QCoreApplication::translate("CheckSyncDialog", "Unable to sync");
        m_status.m_detail = detail;
        m_status.m_icon = ok ? QStringLiteral("qrc:/ark/icons/checkmark") : QStringLiteral("qrc:/ark/icons/warning_circle");
        Q_EMIT statusChanged(m_status);
        Q_EMIT stateChanged(0);
    });
}

DocumentSyncInterface::DocumentSyncInterface(QObject *parent) : QObject(parent), m_checker(new Checker(this))
{
    QQmlEngine::setObjectOwnership(m_checker, QQmlEngine::CppOwnership);
    auto *sync = CloudSync::instance();
    connect(sync, &CloudSync::statusChanged, this, [this](int status, const QString &detail) {
        Q_EMIT syncStatusChanged(status, detail);
    });
    connect(sync, &CloudSync::progressChanged, this, [this] { Q_EMIT progressCountsChanged(progressCounts()); });
    connect(sync, &CloudSync::availabilityChanged, this, &DocumentSyncInterface::syncProtocolChanged);
}

bool DocumentSyncInterface::isSyncing() const { return CloudSync::instance()->isSyncing(); }
bool DocumentSyncInterface::hasService() const { return CloudSync::instance()->available(); }
bool DocumentSyncInterface::hasFailure() const { return CloudSync::instance()->hasFailure(); }

ProgressCounts DocumentSyncInterface::progressCounts() const
{
    auto *sync = CloudSync::instance();
    ProgressCounts c;
    c.m_scheduled = sync->scheduled();
    c.m_transferred = sync->transferred();
    c.m_progress = c.m_scheduled > 0 ? double(c.m_transferred) / c.m_scheduled : 0.0;
    c.m_state = sync->isSyncing() && c.m_scheduled > 0 ? QCoreApplication::translate("SyncNotification", "Syncing") : QString();
    return c;
}

void DocumentSyncInterface::suspend() { CloudSync::instance()->suspend(); }
void DocumentSyncInterface::resume() { CloudSync::instance()->resume(); }
void DocumentSyncInterface::onNewClientRegistration() { CloudSync::instance()->requestSync(); }
void DocumentSyncInterface::onConnectedNotification() { CloudSync::instance()->requestSync(); }
void DocumentSyncInterface::onUpdateNotification() { CloudSync::instance()->requestSync(); }

} // namespace xofm::libs::syncinterface
