#pragma once
// ::LinkProviderWrapper (the QML "LinkProvider" global): online when the OS reports connectivity
// and the cloud answered the last sync request (backend::CloudSync).
#include "stubs.h"

class LinkProviderWrapper : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool isOnline READ isOnline NOTIFY availabilityChanged)
    Q_PROPERTY(LinkProvider::Availability availability READ availability NOTIFY availabilityChanged)
    Q_PROPERTY(bool connectionIsMetered READ connectionIsMetered CONSTANT)
public:
    explicit LinkProviderWrapper(QObject *parent = nullptr);
    ~LinkProviderWrapper() override = default;
    bool isOnline() const { return availability() == LinkProvider::Availability::Online; }
    LinkProvider::Availability availability() const;
    bool connectionIsMetered() const;
Q_SIGNALS:
    void availabilityChanged(const LinkProvider::Availability &availability);
    void meteredConnectionStatus(bool isMetered);
private:
    void update();
    LinkProvider::Availability m_last = LinkProvider::Availability::Online;
};
