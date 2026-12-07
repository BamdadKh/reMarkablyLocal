#pragma once
// Helpers for generated stub classes.
#include <QLoggingCategory>
#include <QVariantMap>

Q_DECLARE_LOGGING_CATEGORY(rmStub)

namespace rmstub {

// Called by every stubbed method; enable with QT_LOGGING_RULES="rm.stub.debug=true"
// to see which parts of the original backend the UI actually exercises.
void trace(const char *what);

// Test hook: RM_STUB_PROPS="Authentication.loggedIn=true;Class.prop=value" seeds stub
// property values at construction (class name as in metaobjects.json).
void applyOverrides(const char *className, QVariantMap &props);

template <typename T>
T get(const QVariantMap &props, const char *name)
{
    const auto it = props.constFind(QLatin1String(name));
    if (it == props.cend())
        return T{};
    return it->template value<T>();
}

} // namespace rmstub
