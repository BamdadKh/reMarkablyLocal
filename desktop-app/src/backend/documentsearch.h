// Search inside the open document: typed text, PDF text and EPUB text. Handwriting is not searched
// (that needs handwriting recognition). Replaces the DocumentSearchController and
// PageSearchResultOverlayItem stubs; a result is a list of scene rectangles (one per text line).
#pragma once

#include <QColor>
#include <QObject>
#include <QPointer>
#include <QQuickPaintedItem>
#include <QRectF>
#include <QTimer>
#include <QVariantList>

class SceneTileManager;

class DocumentSearchController : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QObject *document READ document WRITE setDocument NOTIFY documentChanged)
    Q_PROPERTY(bool running READ running NOTIFY runningChanged)
    Q_PROPERTY(int currentResultIndex READ currentResultIndex NOTIFY currentResultIndexChanged)
    Q_PROPERTY(int filteredResultIndex READ filteredResultIndex NOTIFY filteredResultIndexChanged)
    Q_PROPERTY(bool hasNextResult READ hasNextResult NOTIFY hasNextResultChanged)
    Q_PROPERTY(bool hasPreviousResult READ hasPreviousResult NOTIFY hasPreviousResultChanged)
    Q_PROPERTY(QVariantList filteredResults READ filteredResults NOTIFY filteredResultsChanged)
    Q_PROPERTY(int totalResults READ totalResults NOTIFY totalResultsChanged)
    Q_PROPERTY(int lastSearchedPage READ lastSearchedPage NOTIFY lastSearchedPageChanged)
    Q_PROPERTY(int currentPageNumber READ currentPageNumber WRITE setCurrentPageNumber NOTIFY currentPageNumberChanged)

public:
    explicit DocumentSearchController(QObject *parent = nullptr);

    QObject *document() const { return m_document; }
    void setDocument(QObject *value);
    bool running() const { return m_running; }
    int currentResultIndex() const { return m_current; }
    int filteredResultIndex() const;
    bool hasNextResult() const { return m_current >= 0 && m_current + 1 < m_results.size(); }
    bool hasPreviousResult() const { return m_current > 0; }
    QVariantList filteredResults() const;
    int totalResults() const { return int(m_results.size()); }
    int lastSearchedPage() const { return m_lastSearched; }
    int currentPageNumber() const { return m_page; }
    void setCurrentPageNumber(int value);

    Q_INVOKABLE void incrementCurrentResultIndex() { step(1); }
    Q_INVOKABLE void decrementCurrentResultIndex() { step(-1); }
    Q_INVOKABLE void cancel();
    Q_INVOKABLE void search(const QString &searchTerm, int page, bool pageOnly);
    Q_INVOKABLE QRectF resultLocation() const;

Q_SIGNALS:
    void documentChanged();
    void runningChanged(bool isRunning);
    void currentResultIndexChanged(int currentResultIndex);
    void filteredResultIndexChanged(int filteredResultIndex);
    void filteredResultsChanged();
    void hasNextResultChanged();
    void hasPreviousResultChanged();
    void totalResultsChanged();
    void resultLocationChanged(const QRectF &resultLocation);
    void currentPageNumberChanged();
    void lastSearchedPageChanged(int lastSearchedPage);
    void openPage(int pageNumber);
    void totalResultsCountUpdated(int totalResultsCount);

private:
    struct Result {
        int page;
        QList<QRectF> rects;
    };
    void searchNextPage();
    QList<Result> searchPage(int page) const;
    void step(int direction);
    void showCurrent();
    void announce();
    void setRunning(bool running);

    QPointer<QObject> m_document;
    QString m_term;
    QList<Result> m_results; // in page order
    QList<int> m_queue;      // pages still to search
    QTimer m_timer;
    bool m_running = false;
    bool m_scrollPending = false;
    int m_current = -1;
    int m_page = -1;
    int m_lastSearched = 0;
};

class PageSearchResultOverlayItem : public QQuickPaintedItem
{
    Q_OBJECT
    Q_PROPERTY(QObject *tileManager READ tileManager WRITE setTileManager NOTIFY tileManagerChanged)
    Q_PROPERTY(QVariantList visibleResults READ visibleResults WRITE setVisibleResults NOTIFY visibleResultsChanged)
    Q_PROPERTY(int activeResultIndex READ activeResultIndex WRITE setActiveResultIndex NOTIFY activeResultIndexChanged)
    Q_PROPERTY(QColor highlightColor READ highlightColor WRITE setHighlightColor NOTIFY highlightColorChanged)
    Q_PROPERTY(QColor activeResultColor READ activeResultColor WRITE setActiveResultColor NOTIFY activeResultColorChanged)
    Q_PROPERTY(HighlightMode highlightMode READ highlightMode WRITE setHighlightMode NOTIFY highlightModeChanged)

public:
    enum HighlightMode { ColorHighlights = 0, InvertAndGrayHighlights = 1 };
    Q_ENUM(HighlightMode)

    explicit PageSearchResultOverlayItem(QQuickItem *parent = nullptr) : QQuickPaintedItem(parent) {}

    QObject *tileManager() const;
    void setTileManager(QObject *value);
    QVariantList visibleResults() const { return m_results; }
    void setVisibleResults(const QVariantList &value) { m_results = value; Q_EMIT visibleResultsChanged(); update(); }
    int activeResultIndex() const { return m_active; }
    void setActiveResultIndex(int value) { m_active = value; Q_EMIT activeResultIndexChanged(); update(); }
    QColor highlightColor() const { return m_color; }
    void setHighlightColor(const QColor &value) { m_color = value; Q_EMIT highlightColorChanged(); update(); }
    QColor activeResultColor() const { return m_activeColor; }
    void setActiveResultColor(const QColor &value) { m_activeColor = value; Q_EMIT activeResultColorChanged(); update(); }
    HighlightMode highlightMode() const { return m_mode; }
    void setHighlightMode(HighlightMode value) { m_mode = value; Q_EMIT highlightModeChanged(); update(); }

    void paint(QPainter *painter) override;

Q_SIGNALS:
    void tileManagerChanged();
    void visibleResultsChanged();
    void activeResultIndexChanged();
    void highlightColorChanged();
    void activeResultColorChanged();
    void highlightModeChanged();

private:
    QPointer<SceneTileManager> m_tiles;
    QVariantList m_results;
    int m_active = -1;
    QColor m_color{120, 170, 255};
    QColor m_activeColor{40, 110, 230};
    HighlightMode m_mode = ColorHighlights;
};
