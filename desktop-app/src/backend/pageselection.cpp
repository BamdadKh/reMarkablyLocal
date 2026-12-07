#include "pageselection.h"

#include <algorithm>

#include "librarystore.h"

PageSelection::PageSelection(QObject *parent) : QObject(parent)
{
    auto *store = backend::LibraryStore::instance();
    connect(store, &backend::LibraryStore::changed, this, &PageSelection::followPages);
    connect(store, &backend::LibraryStore::entryChanged, this, [this](const QString &id) {
        if (id == m_documentId)
            followPages();
    });
}

void PageSelection::setLibrary(xofm::libs::library::qml::LibraryFacade *library)
{
    if (m_library == library)
        return;
    m_library = library;
    Q_EMIT libraryChanged();
}

void PageSelection::setDocumentId(const QString &id)
{
    if (m_documentId == id)
        return;
    clear(); // page numbers mean nothing in another document
    m_documentId = id;
    Q_EMIT documentIdChanged();
}

QmlDocumentWrapper *PageSelection::document() const
{
    if (m_documentId.isEmpty())
        return nullptr;
    return qobject_cast<QmlDocumentWrapper *>(backend::LibraryStore::instance()->wrapper(m_documentId));
}

void PageSelection::setPageNumbers(const QList<int> &pages)
{
    QList<int> next;
    for (int p : pages)
        if (p >= 0 && !next.contains(p))
            next.append(p);
    if (m_single && next.size() > 1)
        next = {next.last()};
    std::sort(next.begin(), next.end());

    QStringList ids;
    if (const QmlDocumentWrapper *doc = document())
        for (int p : std::as_const(next))
            ids.append(doc->idForPage(p));

    if (next == m_pages && ids == m_ids)
        return;
    const bool counted = next.size() != m_pages.size();
    m_pages = next;
    m_ids = ids;
    if (counted)
        Q_EMIT countChanged();
    Q_EMIT selectionChanged();
}

void PageSelection::setPageIds(const QStringList &pageIds)
{
    QList<int> pages;
    if (const QmlDocumentWrapper *doc = document())
        for (const QString &id : pageIds)
            pages.append(doc->pageForId(id)); // -1 (unknown) is dropped
    setPageNumbers(pages);
}

// Pages were added, moved or deleted: stay on the same pages, whatever their numbers are now.
void PageSelection::followPages()
{
    const QmlDocumentWrapper *doc = document();
    if (!doc || m_pages.isEmpty() || m_ids.size() != m_pages.size() || m_ids.contains(QString()))
        return;
    setPageIds(QStringList(m_ids));
}

void PageSelection::add(int pageNumber)
{
    QList<int> next = m_single ? QList<int>() : m_pages;
    next.append(pageNumber);
    setPageNumbers(next);
}

void PageSelection::remove(int pageNumber)
{
    QList<int> next = m_pages;
    next.removeAll(pageNumber);
    setPageNumbers(next);
}

void PageSelection::toggle(int pageNumber)
{
    if (isSelected(pageNumber))
        remove(pageNumber);
    else
        add(pageNumber);
}

void PageSelection::addRange(int from, int to)
{
    QList<int> next = m_pages;
    for (int p = std::min(from, to); p <= std::max(from, to); ++p)
        next.append(p);
    setPageNumbers(next);
}

// "1-3, 5", counting pages from 1
QString PageSelection::groupedSelectionString() const
{
    QStringList parts;
    for (qsizetype i = 0; i < m_pages.size();) {
        qsizetype j = i;
        while (j + 1 < m_pages.size() && m_pages.at(j + 1) == m_pages.at(j) + 1)
            ++j;
        parts.append(i == j ? QString::number(m_pages.at(i) + 1)
                            : QStringLiteral("%1-%2").arg(m_pages.at(i) + 1).arg(m_pages.at(j) + 1));
        i = j + 1;
    }
    return parts.join(QStringLiteral(", "));
}

QList<int> PageSelection::notePages() const
{
    QList<int> result;
    if (QmlDocumentWrapper *doc = document())
        for (int p : m_pages)
            if (doc->isNotepage(p))
                result.append(p);
    return result;
}
