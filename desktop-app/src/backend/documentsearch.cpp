#include "documentsearch.h"

#include "librarystore.h"
#include "rmlines.h"
#include "scenerender.h"
#include "sceneview.h"

#include <QPainter>

DocumentSearchController::DocumentSearchController(QObject *parent) : QObject(parent)
{
    m_timer.setSingleShot(true);
    m_timer.setInterval(0);
    connect(&m_timer, &QTimer::timeout, this, &DocumentSearchController::searchNextPage);
}

void DocumentSearchController::setDocument(QObject *value)
{
    if (m_document == value)
        return;
    cancel();
    m_document = value;
    Q_EMIT documentChanged();
}

void DocumentSearchController::setCurrentPageNumber(int value)
{
    if (m_page == value)
        return;
    m_page = value;
    Q_EMIT currentPageNumberChanged();
    Q_EMIT filteredResultsChanged();
    Q_EMIT filteredResultIndexChanged(filteredResultIndex());
    // the page we asked for is loading: scroll to the result once its view is set up
    if (m_scrollPending && m_current >= 0 && m_results.at(m_current).page == m_page) {
        m_scrollPending = false;
        QTimer::singleShot(250, this, [this] {
            if (m_current >= 0)
                Q_EMIT resultLocationChanged(resultLocation());
        });
    }
}

void DocumentSearchController::setRunning(bool running)
{
    if (m_running == running)
        return;
    m_running = running;
    Q_EMIT runningChanged(running);
}

// every property that depends on the result list or the current result
void DocumentSearchController::announce()
{
    Q_EMIT totalResultsChanged();
    Q_EMIT totalResultsCountUpdated(totalResults());
    Q_EMIT currentResultIndexChanged(m_current);
    Q_EMIT hasNextResultChanged();
    Q_EMIT hasPreviousResultChanged();
    Q_EMIT filteredResultsChanged();
    Q_EMIT filteredResultIndexChanged(filteredResultIndex());
}

void DocumentSearchController::cancel()
{
    m_timer.stop();
    m_queue.clear();
    m_results.clear();
    m_current = -1;
    m_scrollPending = false;
    m_lastSearched = 0;
    setRunning(false);
    Q_EMIT lastSearchedPageChanged(m_lastSearched);
    announce();
}

void DocumentSearchController::search(const QString &searchTerm, int page, bool pageOnly)
{
    cancel();
    m_term = searchTerm.trimmed();
    if (m_term.isEmpty() || !m_document)
        return;
    const QString id = m_document->property("id").toString();
    const backend::EntryData *e = backend::LibraryStore::instance()->entry(id);
    if (!e)
        return;
    int count = int(e->pageIds.size());
    if (count == 0 && e->content.value(QLatin1String("fileType")).toString() == QLatin1String("pdf"))
        count = render::PdfCache::instance().pageCount(backend::LibraryStore::instance()->filePath(id, QStringLiteral(".pdf")));
    if (pageOnly) {
        m_queue = {page};
    } else {
        for (int i = 0; i < count; ++i) // from the current page onwards, then wrap
            m_queue.append((std::max(0, page) + i) % count);
    }
    if (m_queue.isEmpty())
        return;
    setRunning(true);
    m_timer.start();
}

// one page per event-loop turn so typing and scrolling stay responsive
void DocumentSearchController::searchNextPage()
{
    if (m_queue.isEmpty() || !m_document) {
        setRunning(false);
        return;
    }
    const int page = m_queue.takeFirst();
    const QList<Result> found = searchPage(page);
    m_lastSearched = page;
    Q_EMIT lastSearchedPageChanged(page);
    if (!found.isEmpty()) {
        int at = 0;
        while (at < m_results.size() && m_results.at(at).page < page)
            ++at;
        for (int i = 0; i < found.size(); ++i)
            m_results.insert(at + i, found.at(i));
        const bool first = m_current < 0;
        if (first)
            m_current = at;
        else if (at <= m_current)
            m_current += int(found.size());
        announce();
        if (first)
            showCurrent();
    }
    if (m_queue.isEmpty())
        setRunning(false);
    else
        m_timer.start();
}

QList<DocumentSearchController::Result> DocumentSearchController::searchPage(int page) const
{
    QList<Result> out;
    const QString id = m_document->property("id").toString();
    const render::PageSource src = render::resolvePage(id, page);
    if (!src.valid)
        return out;

    if (src.sourcePage >= 0 && !src.pdfPath.isEmpty()) {
        const QPointF origin = src.paperRect().topLeft();
        for (const QList<QRectF> &match : render::PdfCache::instance().find(src.pdfPath, src.sourcePage, m_term)) {
            Result r{page, {}};
            for (const QRectF &pt : match)
                r.rects.append(QRectF(origin + pt.topLeft() * render::kPdfScale, pt.size() * render::kPdfScale));
            out.append(r);
        }
    } else if (src.sourcePage >= 0 && !src.epubPath.isEmpty()) {
        for (const QList<QRectF> &match : render::EpubCache::instance().find(src.epubPath, src.paperRect(), src.sourcePage, m_term))
            out.append({page, match});
    }

    rm::Scene scene;
    if (rm::readScene(src.rmPath, scene) && scene.text.present) {
        QStringList lines;
        for (const rm::Paragraph &p : scene.text.paragraphs)
            lines.append(p.text);
        const QString text = lines.join(QLatin1Char('\n'));
        for (qsizetype i = text.indexOf(m_term, 0, Qt::CaseInsensitive); i >= 0;
             i = text.indexOf(m_term, i + m_term.size(), Qt::CaseInsensitive)) {
            const QList<QRectF> rects = render::textSelectionRects(scene.text, int(i), int(i + m_term.size()));
            if (!rects.isEmpty())
                out.append({page, rects});
        }
    }
    return out;
}

void DocumentSearchController::step(int direction)
{
    const int n = totalResults();
    if (n == 0)
        return;
    int next = m_current + direction;
    if (next < 0 || next >= n) {
        if (m_running) // the list is not complete yet: do not wrap
            return;
        next = (next + n) % n;
    }
    m_current = next;
    announce();
    showCurrent();
}

void DocumentSearchController::showCurrent()
{
    if (m_current < 0)
        return;
    const int page = m_results.at(m_current).page;
    if (page != m_page) {
        m_scrollPending = true;
        Q_EMIT openPage(page);
    } else {
        Q_EMIT resultLocationChanged(resultLocation());
    }
}

QRectF DocumentSearchController::resultLocation() const
{
    QRectF r;
    if (m_current >= 0 && m_current < m_results.size()) {
        for (const QRectF &part : m_results.at(m_current).rects)
            r |= part;
    }
    return r;
}

QVariantList DocumentSearchController::filteredResults() const
{
    QVariantList out;
    for (const Result &r : m_results) {
        if (r.page != m_page)
            continue;
        QVariantList rects;
        for (const QRectF &rect : r.rects)
            rects.append(rect);
        out.append(QVariant(rects));
    }
    return out;
}

int DocumentSearchController::filteredResultIndex() const
{
    if (m_current < 0 || m_results.at(m_current).page != m_page)
        return -1;
    int index = 0;
    while (index < m_current && m_results.at(m_current - index - 1).page == m_page)
        ++index;
    return index;
}

// ---------------------------------------------------------------------------------------------

QObject *PageSearchResultOverlayItem::tileManager() const
{
    return m_tiles;
}

void PageSearchResultOverlayItem::setTileManager(QObject *value)
{
    auto *tiles = qobject_cast<SceneTileManager *>(value);
    if (m_tiles == tiles)
        return;
    if (m_tiles)
        m_tiles->disconnect(this);
    m_tiles = tiles;
    if (m_tiles)
        connect(m_tiles, &SceneTileManager::transformChanged, this, [this] { update(); });
    Q_EMIT tileManagerChanged();
    update();
}

void PageSearchResultOverlayItem::paint(QPainter *painter)
{
    if (!m_tiles)
        return;
    // multiply keeps the text readable under the highlight
    painter->setCompositionMode(QPainter::CompositionMode_SourceOver);
    for (int i = 0; i < m_results.size(); ++i) {
        QColor color = i == m_active ? m_activeColor : m_color;
        if (m_mode == InvertAndGrayHighlights)
            color = i == m_active ? QColor(Qt::black) : QColor(Qt::gray);
        color.setAlphaF(i == m_active ? 0.45f : 0.28f);
        for (const QVariant &v : m_results.at(i).toList())
            painter->fillRect(m_tiles->sceneToView(v.toRectF()).adjusted(-2, 0, 2, 0), color);
    }
}
