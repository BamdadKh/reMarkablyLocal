// Page-level operations of the local store (what DocumentController's tasks do in the original):
// add, move, copy, delete pages and change a page's template, in the xochitl "cPages" format.
#include "librarystore.h"
#include "libraryqml.h"
#include "pdfmerge.h"
#include "scenerender.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QUuid>

#include <algorithm>

namespace backend {

namespace {

QString newPageUuid() { return QUuid::createUuid().toString(QUuid::WithoutBraces); }

QJsonObject crdtValue(const QJsonValue &v)
{
    return {{QStringLiteral("timestamp"), QStringLiteral("1:2")}, {QStringLiteral("value"), v}};
}

// Display-order position strings. Fixed width keeps the lexicographic order of the CRDT index.
QString idxFor(int position)
{
    QString s = QStringLiteral("b");
    const int width = 3;
    QString digits;
    int n = position;
    for (int i = 0; i < width; ++i) {
        digits.prepend(QChar(u'a' + n % 26));
        n /= 26;
    }
    return s + digits;
}

QString readPagedataLine(const QString &path, int index)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    const QList<QByteArray> lines = f.readAll().split('\n');
    return index < lines.size() ? QString::fromUtf8(lines.at(index)).trimmed() : QString();
}

bool sameFile(const QString &a, const QString &b)
{
    if (QFileInfo(a).size() != QFileInfo(b).size())
        return false;
    QByteArray hashes[2];
    const QString paths[2] = {a, b};
    for (int i = 0; i < 2; ++i) {
        QFile f(paths[i]);
        QCryptographicHash h(QCryptographicHash::Sha256);
        if (!f.open(QIODevice::ReadOnly) || !h.addData(&f))
            return false;
        hashes[i] = h.result();
    }
    return hashes[0] == hashes[1];
}

} // namespace

bool LibraryStore::updatePages(const QString &id, const std::function<bool(QList<QJsonObject> &live)> &fn)
{
    auto it = m_entries.find(id);
    if (it == m_entries.end() || it->deleted || it->isCollection)
        return false;
    EntryData &e = *it;
    QJsonObject cPages = e.content.value(QLatin1String("cPages")).toObject();
    QList<QJsonObject> live, dead;
    if (cPages.isEmpty()) {
        // legacy content ("pages" + "redirectionPageMap" + .pagedata): convert
        const bool imported = e.fileType != QLatin1String("notebook");
        const QJsonArray map = e.content.value(QLatin1String("redirectionPageMap")).toArray();
        int i = 0;
        for (const QString &pid : std::as_const(e.pageIds)) {
            QJsonObject p{{QStringLiteral("id"), pid}};
            const int redir = !map.isEmpty() ? (i < map.size() ? map.at(i).toInt(-1) : -1) : (imported ? i : -1);
            if (redir >= 0)
                p.insert(QStringLiteral("redir"), crdtValue(redir));
            QString tmpl = readPagedataLine(filePath(id, QStringLiteral(".pagedata")), i);
            if (tmpl.isEmpty())
                tmpl = QStringLiteral("Blank");
            p.insert(QStringLiteral("template"), crdtValue(tmpl));
            live.append(p);
            ++i;
        }
    } else {
        QList<QPair<QString, QJsonObject>> ordered;
        for (const QJsonValue &v : cPages.value(QLatin1String("pages")).toArray()) {
            const QJsonObject p = v.toObject();
            if (p.contains(QLatin1String("deleted")))
                dead.append(p);
            else
                ordered.append({p.value(QLatin1String("idx")).toObject().value(QLatin1String("value")).toString(), p});
        }
        std::stable_sort(ordered.begin(), ordered.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
        for (const auto &p : ordered)
            live.append(p.second);
    }

    if (!fn(live))
        return false;

    QJsonArray pages;
    QStringList ids;
    for (int i = 0; i < live.size(); ++i) {
        QJsonObject p = live[i];
        const QString want = idxFor(i);
        if (p.value(QLatin1String("idx")).toObject().value(QLatin1String("value")).toString() != want)
            p.insert(QStringLiteral("idx"), crdtValue(want));
        pages.append(p);
        ids.append(p.value(QLatin1String("id")).toString());
    }
    for (const QJsonObject &p : std::as_const(dead))
        pages.append(p);
    cPages.insert(QStringLiteral("pages"), pages);
    if (!cPages.contains(QLatin1String("original")))
        cPages.insert(QStringLiteral("original"), crdtValue(e.fileType == QLatin1String("notebook") ? -1 : int(live.size())));
    if (!cPages.contains(QLatin1String("uuids")))
        cPages.insert(QStringLiteral("uuids"), QJsonArray());
    e.content.insert(QStringLiteral("cPages"), cPages);
    e.content.insert(QStringLiteral("formatVersion"), 2);
    e.content.insert(QStringLiteral("pageCount"), int(live.size()));
    e.content.remove(QStringLiteral("pages"));
    e.content.remove(QStringLiteral("redirectionPageMap"));
    e.pageIds = ids;
    if (e.lastOpenedPage >= ids.size())
        e.lastOpenedPage = std::max(0, int(ids.size()) - 1);
    write(e, true);
    if (auto *w = qobject_cast<QmlDocumentWrapper *>(m_wrappers.value(id))) {
        Q_EMIT w->pageMapChanged();
        Q_EMIT w->redirectionPageMapChanged();
        Q_EMIT w->templatesChanged();
    }
    notify(id);
    return true;
}

QString LibraryStore::insertPage(const QString &id, int index, const QString &templateName, const QString &pageUuid)
{
    const QString pid = pageUuid.isEmpty() ? newPageUuid() : pageUuid;
    const bool ok = updatePages(id, [&](QList<QJsonObject> &live) {
        QJsonObject p{{QStringLiteral("id"), pid},
                      {QStringLiteral("template"), crdtValue(templateName.isEmpty() ? QStringLiteral("Blank") : templateName)}};
        const int at = (index < 0 || index > live.size()) ? int(live.size()) : index;
        live.insert(at, p);
        return true;
    });
    if (!ok)
        return {};
    QDir().mkpath(filePath(id, QString()));
    return pid;
}

bool LibraryStore::setPageTemplate(const QString &id, int page, const QString &templateName)
{
    return updatePages(id, [&](QList<QJsonObject> &live) {
        if (page < 0 || page >= live.size())
            return false;
        live[page].insert(QStringLiteral("template"), crdtValue(templateName));
        return true;
    });
}

bool LibraryStore::movePages(const QString &id, const QList<int> &pages, int position)
{
    return updatePages(id, [&](QList<QJsonObject> &live) {
        QList<int> sorted = pages;
        std::sort(sorted.begin(), sorted.end());
        sorted.erase(std::unique(sorted.begin(), sorted.end()), sorted.end());
        QList<QJsonObject> moving;
        int before = 0;
        int target = (position < 0 || position > live.size()) ? int(live.size()) : position;
        for (int i = sorted.size() - 1; i >= 0; --i) {
            const int p = sorted[i];
            if (p < 0 || p >= live.size())
                return false;
            moving.prepend(live.takeAt(p));
            if (p < target)
                ++before;
        }
        target = std::clamp(target - before, 0, int(live.size()));
        for (int i = 0; i < moving.size(); ++i)
            live.insert(target + i, moving[i]);
        return true;
    });
}

QStringList LibraryStore::copyPages(const QString &srcId, const QList<int> &pages, const QString &dstId, int position)
{
    const EntryData *src = entry(srcId);
    if (!src || !entry(dstId))
        return {};
    // which page of the source's PDF each copied page shows (-1: none)
    QList<int> backgrounds;
    for (int i : pages) {
        // an EPUB has a PDF rendering (what redir points into) only when the tablet made one
        backgrounds.append(render::resolvePage(srcId, i).sourcePage);
    }
    // source page objects in display order
    QList<QJsonObject> sourcePages;
    {
        const QStringList ids = src->pageIds;
        QHash<QString, QJsonObject> byId;
        for (const QJsonValue &v : src->content.value(QLatin1String("cPages")).toObject().value(QLatin1String("pages")).toArray())
            byId.insert(v.toObject().value(QLatin1String("id")).toString(), v.toObject());
        for (int p : pages) {
            if (p < 0 || p >= ids.size())
                return {};
            QJsonObject o = byId.value(ids.at(p));
            if (o.isEmpty())
                o = QJsonObject{{QStringLiteral("id"), ids.at(p)}, {QStringLiteral("template"), crdtValue(QStringLiteral("Blank"))}};
            sourcePages.append(o);
        }
    }
    // Between documents the PDF pages themselves go along: into the target's PDF, which a notebook
    // gets for the purpose. An EPUB target cannot take them. If they cannot go, nothing does: a move
    // deletes the originals afterwards.
    bool becomesPdf = false;
    if (srcId != dstId) {
        const EntryData *dst = entry(dstId);
        const QString fromPdf = filePath(srcId, QStringLiteral(".pdf"));
        const QString toPdf = filePath(dstId, QStringLiteral(".pdf"));
        QList<int> wanted;
        for (int b : std::as_const(backgrounds))
            if (b >= 0 && !wanted.contains(b))
                wanted.append(b);
        bool carried = false;
        int first = 0;
        if (!wanted.isEmpty() && dst->fileType != QLatin1String("epub") && QFileInfo::exists(fromPdf)) {
            const bool toIsPdf = dst->fileType == QLatin1String("pdf");
            if (toIsPdf && sameFile(fromPdf, toPdf)) {
                carried = true; // same PDF: the page numbers already mean the same thing
            } else {
                // a leftover .pdf beside a notebook is not part of it
                if (!toIsPdf)
                    QFile::remove(toPdf);
                render::PdfCache::instance().forget(toPdf);
                m_ignoreWatcherUntil = QDateTime::currentMSecsSinceEpoch() + 5000;
                if (appendPdfPages(toPdf, fromPdf, wanted, &first)) {
                    for (int &b : backgrounds)
                        if (b >= 0)
                            b = first + int(wanted.indexOf(b));
                    carried = true;
                    becomesPdf = !toIsPdf;
                }
                render::PdfCache::instance().forget(toPdf);
            }
        }
        if (!carried) {
            if (!wanted.isEmpty())
                return {};
            backgrounds.fill(-1);
        }
    }
    QStringList newIds;
    const QString fromDir = filePath(srcId, QString());
    const QString toDir = filePath(dstId, QString());
    const QString fromThumbs = filePath(srcId, QStringLiteral(".thumbnails"));
    const QString toThumbs = filePath(dstId, QStringLiteral(".thumbnails"));
    QDir().mkpath(toDir);
    m_ignoreWatcherUntil = QDateTime::currentMSecsSinceEpoch() + 5000;
    QList<QJsonObject> copies;
    for (qsizetype n = 0; n < sourcePages.size(); ++n) {
        const QJsonObject &o = sourcePages.at(n);
        const QString oldId = o.value(QLatin1String("id")).toString();
        const QString nid = newPageUuid();
        QJsonObject c{{QStringLiteral("id"), nid}};
        if (o.contains(QLatin1String("template")))
            c.insert(QStringLiteral("template"), crdtValue(o.value(QLatin1String("template")).toObject().value(QLatin1String("value"))));
        if (backgrounds.at(n) >= 0)
            c.insert(QStringLiteral("redir"), crdtValue(backgrounds.at(n)));
        if (QFileInfo::exists(fromDir + QLatin1Char('/') + oldId + QStringLiteral(".rm")))
            QFile::copy(fromDir + QLatin1Char('/') + oldId + QStringLiteral(".rm"), toDir + QLatin1Char('/') + nid + QStringLiteral(".rm"));
        const QDir images(fromDir + QLatin1Char('/') + oldId);
        if (images.exists()) {
            QDir().mkpath(toDir + QLatin1Char('/') + nid);
            for (const QString &f : images.entryList(QDir::Files))
                QFile::copy(images.filePath(f), toDir + QLatin1Char('/') + nid + QLatin1Char('/') + f);
        }
        if (QFileInfo::exists(fromThumbs + QLatin1Char('/') + oldId + QStringLiteral(".png"))) {
            QDir().mkpath(toThumbs);
            QFile::copy(fromThumbs + QLatin1Char('/') + oldId + QStringLiteral(".png"), toThumbs + QLatin1Char('/') + nid + QStringLiteral(".png"));
        }
        copies.append(c);
        newIds.append(nid);
    }
    const bool ok = updatePages(dstId, [&](QList<QJsonObject> &live) {
        const int at = (position < 0 || position > live.size()) ? int(live.size()) : position;
        for (int i = 0; i < copies.size(); ++i)
            live.insert(at + i, copies[i]);
        // here, after updatePages has read the old page list as the notebook it was
        if (becomesPdf) {
            EntryData &e = m_entries[dstId];
            e.fileType = QStringLiteral("pdf");
            e.content.insert(QStringLiteral("fileType"), QStringLiteral("pdf"));
        }
        return true;
    });
    return ok ? newIds : QStringList();
}

bool LibraryStore::deletePages(const QString &id, const QList<int> &pages)
{
    QStringList removed;
    const bool ok = updatePages(id, [&](QList<QJsonObject> &live) {
        QList<int> sorted = pages;
        std::sort(sorted.begin(), sorted.end());
        sorted.erase(std::unique(sorted.begin(), sorted.end()), sorted.end());
        if (sorted.isEmpty() || sorted.size() >= live.size()) // a document keeps at least one page
            return false;
        for (int i = sorted.size() - 1; i >= 0; --i) {
            if (sorted[i] < 0 || sorted[i] >= live.size())
                return false;
            removed.append(live.takeAt(sorted[i]).value(QLatin1String("id")).toString());
        }
        return true;
    });
    if (!ok)
        return false;
    // keep a tombstone in cPages (as xochitl does) and drop the page files
    auto it = m_entries.find(id);
    QJsonObject cPages = it->content.value(QLatin1String("cPages")).toObject();
    QJsonArray arr = cPages.value(QLatin1String("pages")).toArray();
    for (const QString &pid : std::as_const(removed)) {
        arr.append(QJsonObject{{QStringLiteral("id"), pid}, {QStringLiteral("deleted"), crdtValue(1)}});
        QFile::remove(filePath(id, QString()) + QLatin1Char('/') + pid + QStringLiteral(".rm"));
        QFile::remove(filePath(id, QStringLiteral(".thumbnails")) + QLatin1Char('/') + pid + QStringLiteral(".png"));
        if (!pid.isEmpty())
            QDir(filePath(id, QString()) + QLatin1Char('/') + pid).removeRecursively();
    }
    cPages.insert(QStringLiteral("pages"), arr);
    it->content.insert(QStringLiteral("cPages"), cPages);
    QList<PageTag> kept;
    for (const PageTag &t : std::as_const(it->pageTags))
        if (!removed.contains(t.pageId))
            kept.append(t);
    it->pageTags = kept;
    write(*it, true);
    return true;
}

bool LibraryStore::initSourcePages(const QString &id, int count)
{
    auto it = m_entries.find(id);
    if (it == m_entries.end() || count <= 0 || !it->pageIds.isEmpty())
        return false;
    it->content.insert(QStringLiteral("originalPageCount"), count);
    return updatePages(id, [&](QList<QJsonObject> &live) {
        for (int i = 0; i < count; ++i)
            live.append(QJsonObject{{QStringLiteral("id"), newPageUuid()},
                                    {QStringLiteral("redir"), crdtValue(i)},
                                    {QStringLiteral("template"), crdtValue(QStringLiteral("Blank"))}});
        return true;
    });
}

} // namespace backend
