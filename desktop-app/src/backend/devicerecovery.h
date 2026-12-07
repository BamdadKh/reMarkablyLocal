// Device recovery: re-flashing a tablet that is in recovery mode over USB. As in the official app,
// the work is done by reMarkable's own rm_recover.exe; this class runs it and reads its messages.
#pragma once

#include <QByteArray>
#include <QObject>
#include <QPointer>
#include <QProcess>

namespace xofm::libs::recovery {

class DeviceRecovery : public QObject
{
    Q_OBJECT
    Q_PROPERTY(double progress READ progress NOTIFY progressChanged)
    Q_PROPERTY(QString lastTask READ lastTask NOTIFY lastTaskChanged)
    Q_PROPERTY(Result discoverDeviceResult READ discoverDeviceResult NOTIFY discoverDeviceResultChanged)
    Q_PROPERTY(Result recoveryResult READ recoveryResult NOTIFY recoveryResultChanged)

public:
    enum Result {
        UNEXPECTED_MESSAGE = 0,
        OK = 1,
        FAIL = 2,
        PENDING = 3,
    };
    Q_ENUM(Result)

    explicit DeviceRecovery(QObject *parent = nullptr) : QObject(parent) {}

    double progress() const { return m_progress; }
    QString lastTask() const { return m_lastTask; }
    Result discoverDeviceResult() const { return m_discover; }
    Result recoveryResult() const { return m_recovery; }

public Q_SLOTS:
    void discoverDevice();
    void startRecovery(bool keepUserData);

Q_SIGNALS:
    void progressChanged();
    void lastTaskChanged();
    void discoverDeviceFinished();
    void recoveryFinished();
    void discoverDeviceResultChanged();
    void recoveryResultChanged();

private:
    void run(const QString &command);
    void handleLine(const QString &command, const QByteArray &line);
    void finish(const QString &command, bool processOk);
    void setDiscover(Result r);
    void setRecovery(Result r);

    double m_progress = 0;
    QString m_lastTask;
    Result m_discover = PENDING;
    Result m_recovery = PENDING;
    QByteArray m_buffer;
    bool m_busy = false;
};

} // namespace xofm::libs::recovery
