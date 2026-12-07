#include "rmstub.h"

Q_LOGGING_CATEGORY(rmStub, "rm.stub", QtWarningMsg)

void rmstub::trace(const char *what)
{
    qCDebug(rmStub) << "stub called:" << what;
}

void rmstub::applyOverrides(const char *className, QVariantMap &props)
{
    // Built-in values for stubs the QML reads (production environment), then RM_STUB_PROPS (later wins).
    // loginUrl: Values.loginUrl = "https://" + loginUrl, the strings my./qa./staging.my.remarkable.com are in the exe.
    static const QStringList entries = QStringList{
        QStringLiteral("AbstractNetworkClient.loginUrl=my.remarkable.com"),
        QStringLiteral("NetworkClient.loginUrl=my.remarkable.com"),
        QStringLiteral("AbstractNetworkClient.userAgent=desktop/3.29.0.1804 (windows)"),
        QStringLiteral("NetworkClient.userAgent=desktop/3.29.0.1804 (windows)"),
        // a stub job must not look "Processing" (0): that disabled the page buttons via hwcSelection.inProgress
        QStringLiteral("RecognitionJob.status=1"),
        // notebook editing is gated by this account toggle in the original; the clone always allows it
        QStringLiteral("xofm::libs::user::FeatureToggles.clientEdit=1"),
    } + qEnvironmentVariable("RM_STUB_PROPS").split(QLatin1Char(';'), Qt::SkipEmptyParts);
    const QString prefix = QLatin1String(className) + QLatin1Char('.');
    for (const QString &e : entries) {
        const qsizetype eq = e.indexOf(QLatin1Char('='));
        if (eq < 0 || !e.startsWith(prefix))
            continue;
        props.insert(e.mid(prefix.size(), eq - prefix.size()), e.mid(eq + 1));
    }
}
