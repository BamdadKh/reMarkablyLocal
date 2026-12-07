// xofm::libs::library::DocumentController: page operations on documents (the original queues
// AddPageTask, MovePagesTask, CopyPagesTask, DeletePagesTask, SetPageTemplateTask on the document
// worker). Here they run against the local store; callbacks fire on the next event-loop turn, as
// the original's do after the task completes.
#pragma once

#include "stubs.h"

#include <QJSValue>
#include <QSizeF>

namespace xofm::libs::library {

class DocumentController : public ::TaskTracker
{
    Q_OBJECT
    Q_PROPERTY(QObject *library READ library WRITE setLibrary NOTIFY libraryChanged)

public:
    Q_INVOKABLE explicit DocumentController(QObject *parent = nullptr);
    QObject *library() const { return m_library; }
    void setLibrary(QObject *v) { m_library = v; Q_EMIT libraryChanged(); }

    Q_INVOKABLE bool setTemplateForPage(const QVariant &documentId, int page, const QString &templateName,
                                        const QJSValue &paperSize = QJSValue());
    Q_INVOKABLE bool addPageWithTemplateAndPageSize(const QVariant &documentId, int insertIndex, const QString &templateName,
                                                    const QSizeF &explicitPaperSize, const QJSValue &callback = QJSValue(),
                                                    const QString &pageUuid = QString());
    Q_INVOKABLE bool addPageWithTemplateAndPaperSizeFromPage(const QVariant &documentId, int insertIndex,
                                                             const QString &templateName, int paperSizeFromPage,
                                                             const QJSValue &jsCallback = QJSValue());
    Q_INVOKABLE bool movePages(const QVariant &documentId, const QList<int> &pages, const QVariant &targetId, int position,
                               const QJSValue &jsCallback = QJSValue());
    Q_INVOKABLE bool copyPages(const QVariant &documentId, const QList<int> &pages, const QVariant &targetId, int position);
    Q_INVOKABLE bool deletePages(const QVariant &documentId, const QList<int> &pages, const QJSValue &jsCallback = QJSValue());
    Q_INVOKABLE bool setViewBackgroundFilter(const QVariant &documentId, const QString &value);
    Q_INVOKABLE bool setPaperSizeForQuickSheetPage(const QVariant &documentId, const QSizeF &paperSize,
                                                   const QJSValue &callback = QJSValue());

Q_SIGNALS:
    void libraryChanged();

private:
    void callLater(const QJSValue &callback, const QJSValueList &args = {});
    QObject *m_library = nullptr;
};

} // namespace xofm::libs::library
