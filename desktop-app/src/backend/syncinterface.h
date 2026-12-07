#pragma once
// ::xofm::libs::syncinterface::DocumentSyncInterface and Checker: the QML face of backend::CloudSync
// (reMarkable sync v3/v4, see cloudsync.h).
#include "stubs.h"

namespace xofm::libs::syncinterface {

class Checker : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool running READ running NOTIFY stateChanged)
    Q_PROPERTY(bool error READ error NOTIFY stateChanged)
    Q_PROPERTY(bool onDevice READ onDevice WRITE setOnDevice)
    Q_PROPERTY(xofm::libs::syncinterface::CheckerStatus status READ status NOTIFY statusChanged)
public:
    explicit Checker(QObject *parent = nullptr) : QObject(parent) {}
    bool running() const { return m_running; }
    bool error() const { return m_error; }
    bool onDevice() const { return m_onDevice; }
    void setOnDevice(bool v) { m_onDevice = v; }
    CheckerStatus status() const { return m_status; }
    Q_INVOKABLE void startCheck();
Q_SIGNALS:
    void statusChanged(const xofm::libs::syncinterface::CheckerStatus &status);
    void stateChanged(int state);
private:
    bool m_running = false, m_error = false, m_onDevice = false;
    CheckerStatus m_status;
};

class DocumentSyncInterface : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool isSyncing READ isSyncing NOTIFY syncStatusChanged)
    Q_PROPERTY(bool hasService READ hasService NOTIFY syncProtocolChanged)
    Q_PROPERTY(bool hasFailure READ hasFailure NOTIFY syncStatusChanged)
    Q_PROPERTY(bool canArchive READ canArchive NOTIFY protocolFlagChanged)
    Q_PROPERTY(bool hasLimitedSync READ hasLimitedSync NOTIFY protocolFlagChanged)
    Q_PROPERTY(xofm::libs::syncinterface::ProgressCounts progressCounts READ progressCounts NOTIFY progressCountsChanged)
    Q_PROPERTY(QObject *syncChecker READ syncChecker CONSTANT)
public:
    explicit DocumentSyncInterface(QObject *parent = nullptr);
    bool isSyncing() const;
    bool hasService() const;
    bool hasFailure() const;
    bool canArchive() const { return false; }
    bool hasLimitedSync() const { return false; }
    ProgressCounts progressCounts() const;
    QObject *syncChecker() const { return m_checker; }
Q_SIGNALS:
    void syncStatusChanged(int status, const QString &detail);
    void syncProtocolChanged();
    void progressCountsChanged(const xofm::libs::syncinterface::ProgressCounts &counts);
    void subscriptionTierChanged();
    void protocolFlagChanged();
public Q_SLOTS:
    void requestProtocol(const QVariant &, const QDateTime &) {}
    void suspend();
    void resume();
    void onDiskSpaceAvailableChangedSignificantly(qlonglong) {}
    void onNewClientRegistration();
    void onConnectedNotification();
    void onUpdateNotification();
private:
    Checker *m_checker;
};

} // namespace xofm::libs::syncinterface
