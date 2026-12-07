// QML SceneLinkHandler: activates a SceneLink returned by SceneController::linkAt.
// destinationUrl is "page:<n>" (internal PDF link, 0-based), "checkbox:<n>" (typed checkbox paragraph that starts at
// character n) or an external URL.
#pragma once
#include "stubs.h"
#include <QObject>

class SceneLinkHandler : public QObject
{
    Q_OBJECT
public:
    Q_INVOKABLE explicit SceneLinkHandler(QObject *parent = nullptr) : QObject(parent) {}
    Q_INVOKABLE void activate(SceneLink link);
Q_SIGNALS:
    void openUrl(const QString &url);
    void goToPage(int page);
    void toggleCheckbox(int index);
};
