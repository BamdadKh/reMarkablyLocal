#include "syncmerge.h"

#include "rmlines.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>

namespace backend {
namespace {

QJsonValue merge(const QJsonValue &base, const QJsonValue &local, const QJsonValue &remote);

// "<author>:<counter>", as in {"timestamp": "1:7", "value": ...}
qint64 stampOf(const QJsonObject &o)
{
    const QString s = o.value(QLatin1String("timestamp")).toString();
    return s.section(QLatin1Char(':'), 1).toLongLong() * 256 + s.section(QLatin1Char(':'), 0, 0).toLongLong();
}

QJsonObject mergeObject(const QJsonObject &base, const QJsonObject &local, const QJsonObject &remote)
{
    QJsonObject out;
    QSet<QString> keys;
    for (const QJsonObject *o : {&local, &remote})
        for (const QString &k : o->keys())
            keys.insert(k);
    for (const QString &k : std::as_const(keys)) {
        const QJsonValue v = merge(base.value(k), local.value(k), remote.value(k));
        if (!v.isUndefined())
            out.insert(k, v);
    }
    return out;
}

// the key array entries are matched by: "id" for objects, the value itself for strings
QString entryKey(const QJsonValue &v)
{
    return v.isString() ? v.toString() : v.toObject().value(QLatin1String("id")).toString();
}

bool keyed(const QJsonArray &a)
{
    for (const QJsonValue &v : a)
        if (entryKey(v).isEmpty())
            return false;
    return true;
}

// Entries of both sides: the remote order, then what only we added.
QJsonArray mergeArray(const QJsonArray &base, const QJsonArray &local, const QJsonArray &remote)
{
    auto index = [](const QJsonArray &a) {
        QHash<QString, QJsonValue> h;
        for (const QJsonValue &v : a)
            h.insert(entryKey(v), v);
        return h;
    };
    const auto B = index(base), L = index(local), R = index(remote);
    QJsonArray out;
    for (const QJsonValue &v : remote) {
        const QString k = entryKey(v);
        if (L.contains(k))
            out.append(merge(B.value(k, QJsonValue::Undefined), L.value(k), v));
        else if (!B.contains(k) || B.value(k) != v)
            out.append(v);
    }
    for (const QJsonValue &v : local) {
        const QString k = entryKey(v);
        if (!R.contains(k) && (!B.contains(k) || B.value(k) != v))
            out.append(v);
    }
    return out;
}

QJsonValue merge(const QJsonValue &base, const QJsonValue &local, const QJsonValue &remote)
{
    if (local == remote || local == base)
        return remote;
    if (remote == base)
        return local;
    if (local.isObject() && remote.isObject()) {
        const QJsonObject l = local.toObject(), r = remote.toObject();
        if (l.contains(QLatin1String("timestamp")) && r.contains(QLatin1String("timestamp")))
            return stampOf(l) > stampOf(r) ? local : remote; // last write wins
        return mergeObject(base.toObject(), l, r);
    }
    if (local.isArray() && remote.isArray() && keyed(local.toArray()) && keyed(remote.toArray()))
        return mergeArray(base.toArray(), local.toArray(), remote.toArray());
    return remote.isUndefined() ? local : remote;
}

QByteArray mergeJson(const QByteArray &base, const QByteArray &local, const QByteArray &remote)
{
    const QJsonObject b = QJsonDocument::fromJson(base).object();
    const QJsonObject l = QJsonDocument::fromJson(local).object();
    const QJsonObject r = QJsonDocument::fromJson(remote).object();
    if (l.isEmpty() || r.isEmpty())
        return r.isEmpty() ? local : remote;
    QJsonObject out = mergeObject(b, l, r);
    // the times a document was changed or opened: the later one
    for (const char *k : {"lastModified", "lastOpened"}) {
        const QString key = QLatin1String(k);
        if (out.contains(key))
            out.insert(key, l.value(key).toString().toLongLong() > r.value(key).toString().toLongLong() ? l.value(key)
                                                                                                       : r.value(key));
    }
    const QJsonValue pages = out.value(QLatin1String("cPages")).toObject().value(QLatin1String("pages"));
    if (pages.isArray() && out.contains(QLatin1String("pageCount"))) {
        int live = 0;
        for (const QJsonValue &p : pages.toArray())
            if (!p.toObject().contains(QLatin1String("deleted")))
                ++live;
        out.insert(QStringLiteral("pageCount"), live);
    }
    return QJsonDocument(out).toJson(QJsonDocument::Indented);
}

} // namespace

bool canMergeSyncedFile(const QString &name)
{
    return !name.endsWith(QLatin1String(".pdf")) && !name.endsWith(QLatin1String(".epub"));
}

QByteArray mergeSyncedFile(const QString &name, const QByteArray &base, const QByteArray &local, const QByteArray &remote)
{
    if (local == remote || local == base)
        return remote;
    if (remote == base)
        return local;
    if (name.endsWith(QLatin1String(".rm")))
        return rm::mergePage(base, local, remote);
    if (name.endsWith(QLatin1String(".metadata")) || name.endsWith(QLatin1String(".content")))
        return mergeJson(base, local, remote);
    if (name.endsWith(QLatin1String(".pagedata"))) // one line per page: the side with more pages
        return local.count('\n') > remote.count('\n') ? local : remote;
    return remote; // thumbnails and other derived files
}

} // namespace backend
