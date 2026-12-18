#pragma once

// Our own addition: keeps the app up to date from your server. The server publishes the files of the newest
// build; the ones that differ are downloaded in the background and put in place when the app closes.

#include <QList>
#include <QObject>
#include <QString>
#include <QTimer>
#include <functional>

class QNetworkAccessManager;

namespace backend {

class AppUpdater : public QObject
{
    Q_OBJECT
    // Kept with the other settings; on unless switched off.
    Q_PROPERTY(bool enabled READ enabled WRITE setEnabled NOTIFY changed)
    // Only your own server has builds to offer.
    Q_PROPERTY(bool available READ available NOTIFY changed)
    // A newer build has been downloaded and takes over when the app is next closed.
    Q_PROPERTY(bool ready READ ready NOTIFY changed)

public:
    static AppUpdater *instance();

    bool enabled() const;
    void setEnabled(bool on);
    bool available() const;
    bool ready() const;

signals:
    void changed();

private:
    struct File {
        QString path;
        QByteArray sha256;
    };

    explicit AppUpdater(QObject *parent);
    void check();
    void download(QList<File> files, int version);
    void get(const QString &path, std::function<void(bool ok, const QByteArray &data)> done);
    void applyOnQuit();

    QNetworkAccessManager *m_network;
    QTimer m_timer;
    bool m_busy = false;
};

} // namespace backend
