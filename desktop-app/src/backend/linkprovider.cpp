#include "linkprovider.h"

#include "cloudsync.h"

#include <QNetworkInformation>

LinkProviderWrapper::LinkProviderWrapper(QObject *parent) : QObject(parent)
{
    if (QNetworkInformation::loadDefaultBackend() && QNetworkInformation::instance()) {
        auto *ni = QNetworkInformation::instance();
        connect(ni, &QNetworkInformation::reachabilityChanged, this, &LinkProviderWrapper::update);
        connect(ni, &QNetworkInformation::isMeteredChanged, this, &LinkProviderWrapper::meteredConnectionStatus);
    }
    connect(backend::CloudSync::instance(), &backend::CloudSync::reachabilityChanged, this, &LinkProviderWrapper::update);
    m_last = availability();
}

LinkProvider::Availability LinkProviderWrapper::availability() const
{
    if (auto *ni = QNetworkInformation::instance()) {
        const auto r = ni->reachability();
        if (r == QNetworkInformation::Reachability::Disconnected || r == QNetworkInformation::Reachability::Local)
            return LinkProvider::Availability::Offline;
    }
    return backend::CloudSync::instance()->cloudReachable() ? LinkProvider::Availability::Online
                                                            : LinkProvider::Availability::Offline;
}

bool LinkProviderWrapper::connectionIsMetered() const
{
    auto *ni = QNetworkInformation::instance();
    return ni && ni->isMetered();
}

void LinkProviderWrapper::update()
{
    const auto a = availability();
    if (a == m_last)
        return;
    m_last = a;
    Q_EMIT availabilityChanged(a);
    if (a == LinkProvider::Availability::Online)
        backend::CloudSync::instance()->requestSync(1000);
}
