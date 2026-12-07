#include "scenelinkhandler.h"

void SceneLinkHandler::activate(SceneLink link)
{
    if (!link.m_valid)
        return;
    const QString u = link.m_destinationUrl;
    if (u.startsWith(QLatin1String("page:")))
        Q_EMIT goToPage(u.mid(5).toInt());
    else if (u.startsWith(QLatin1String("checkbox:")))
        Q_EMIT toggleCheckbox(u.mid(9).toInt());
    else if (!u.isEmpty())
        Q_EMIT openUrl(u);
}
