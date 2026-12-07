#include "documentcontroller.h"
#include "libraryqml.h"
#include "librarystore.h"
#include "scenerender.h"

#include <QLoggingCategory>
#include <QTimer>

Q_LOGGING_CATEGORY(lcDocCtl, "rm.documentcontroller")

namespace xofm::libs::library {

using backend::LibraryStore;

DocumentController::DocumentController(QObject *parent) : ::TaskTracker(parent) {}

void DocumentController::callLater(const QJSValue &callback, const QJSValueList &args)
{
    if (!callback.isCallable())
        return;
    QTimer::singleShot(0, this, [callback, args] { QJSValue(callback).call(args); });
}

bool DocumentController::setTemplateForPage(const QVariant &documentId, int page, const QString &templateName,
                                            const QJSValue &paperSize)
{
    Q_UNUSED(paperSize)
    const QString id = entryIdString(documentId);
    const bool ok = LibraryStore::instance()->setPageTemplate(id, page, templateName);
    if (ok)
        render::ensureThumbnail(id, page, true);
    return ok;
}

bool DocumentController::addPageWithTemplateAndPageSize(const QVariant &documentId, int insertIndex, const QString &templateName,
                                                        const QSizeF &explicitPaperSize, const QJSValue &callback,
                                                        const QString &pageUuid)
{
    Q_UNUSED(explicitPaperSize)
    const QString id = entryIdString(documentId);
    const QString pid = LibraryStore::instance()->insertPage(id, insertIndex, templateName, pageUuid);
    qCDebug(lcDocCtl) << "add page" << id << insertIndex << templateName << "->" << pid;
    if (pid.isEmpty())
        return false;
    callLater(callback);
    return true;
}

bool DocumentController::addPageWithTemplateAndPaperSizeFromPage(const QVariant &documentId, int insertIndex,
                                                                 const QString &templateName, int paperSizeFromPage,
                                                                 const QJSValue &jsCallback)
{
    Q_UNUSED(paperSizeFromPage)
    return addPageWithTemplateAndPageSize(documentId, insertIndex, templateName, QSizeF(), jsCallback);
}

bool DocumentController::movePages(const QVariant &documentId, const QList<int> &pages, const QVariant &targetId,
                                   int position, const QJSValue &jsCallback)
{
    const QString src = entryIdString(documentId);
    const QString dst = targetId.isValid() ? entryIdString(targetId) : src;
    LibraryStore *store = LibraryStore::instance();
    bool ok;
    if (dst.isEmpty() || dst == src) {
        ok = store->movePages(src, pages, position);
    } else {
        ok = !store->copyPages(src, pages, dst, position).isEmpty() && store->deletePages(src, pages);
    }
    if (ok)
        callLater(jsCallback);
    return ok;
}

bool DocumentController::copyPages(const QVariant &documentId, const QList<int> &pages, const QVariant &targetId, int position)
{
    const QString src = entryIdString(documentId);
    const QString dst = targetId.isValid() ? entryIdString(targetId) : src;
    return !LibraryStore::instance()->copyPages(src, pages, dst.isEmpty() ? src : dst, position).isEmpty();
}

bool DocumentController::deletePages(const QVariant &documentId, const QList<int> &pages, const QJSValue &jsCallback)
{
    const bool ok = LibraryStore::instance()->deletePages(entryIdString(documentId), pages);
    if (ok)
        callLater(jsCallback);
    return ok;
}

bool DocumentController::setViewBackgroundFilter(const QVariant &documentId, const QString &value)
{
    Q_UNUSED(documentId) Q_UNUSED(value)
    return true;
}

bool DocumentController::setPaperSizeForQuickSheetPage(const QVariant &documentId, const QSizeF &paperSize,
                                                       const QJSValue &callback)
{
    Q_UNUSED(documentId) Q_UNUSED(paperSize)
    callLater(callback);
    return true;
}

} // namespace xofm::libs::library
