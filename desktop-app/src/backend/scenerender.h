// Page rendering shared by the document view, page overview thumbnails and library thumbnails.
//
// Scene coordinates follow the original app: x = 0 is the horizontal centre of the paper, y = 0 its
// top. A notebook page is 1404 x 1872 (or the page's explicit paper size); a PDF page is its size in
// points times 227/72 (the constant pair 227.0 / 0.31718 = 72/227 in the original exporter).
#pragma once

#include "rmlines.h"

#include <QHash>
#include <QImage>
#include <QMutex>
#include <QObject>
#include <QRectF>
#include <QSizeF>
#include <QString>

#include <functional>
#include <memory>

class QPainter;
class QPdfDocument;
namespace backend { struct EntryData; }

namespace render {

constexpr double kPdfScale = 227.0 / 72.0;
constexpr double kPaperWidth = 1404.0;
constexpr double kPaperHeight = 1872.0;

struct PageSource {
    bool valid = false;
    QString docId;
    QString pageId;
    int pageIndex = -1;
    QString rmPath;           // <doc>/<pageId>.rm
    QString templateName;     // "Blank", "P Grid medium", ...
    QString fileType;         // notebook / pdf / epub
    QString pdfPath;          // for pdf documents
    QString epubPath;         // for epub documents
    int sourcePage = -1;      // page in the PDF/EPUB, -1 for an inserted note page
    QSizeF paperSize;         // scene size of the paper
    bool isNotePage() const { return sourcePage < 0; }
    QRectF paperRect() const { return QRectF(-paperSize.width() / 2, 0, paperSize.width(), paperSize.height()); }
};

// Looks the page up in the library store (page order, redirection to the PDF page, template).
PageSource resolvePage(const QString &docId, int pageIndex);
PageSource resolvePageId(const QString &docId, const QString &pageId);
// The same for a document that is not in the library, e.g. an earlier version: fileFor(suffix) gives the
// path of "<id><suffix>" (".pdf", ".pagedata", "/<page>.rm").
PageSource resolveEntry(const backend::EntryData &entry, const std::function<QString(const QString &)> &fileFor,
                        int pageIndex);

// Cached, thread-safe PDF access.
class PdfCache
{
public:
    static PdfCache &instance();
    int pageCount(const QString &path);
    QSizeF pagePointSize(const QString &path, int page);
    QImage render(const QString &path, int page, const QSize &pixels);
    // part of the page rendered at fullSize: clip is in fullSize pixel coordinates
    QImage renderRegion(const QString &path, int page, const QSize &fullSize, const QRect &clip);
    // text selection between two points (PDF points); rects in points
    bool selection(const QString &path, int page, const QPointF &start, const QPointF &end, QList<QRectF> &rects, QString &text, int &startIndex, int &endIndex);
    bool wordAt(const QString &path, int page, const QPointF &pt, QList<QRectF> &rects, QString &text, int &startIndex, int &endIndex);
    QString pageText(const QString &path, int page);
    // case-insensitive search: one rect list (PDF points) per match
    QList<QList<QRectF>> find(const QString &path, int page, const QString &term);
    // link (external URL or internal page) under a point in PDF points; rect in points, index = position in the page's link list
    bool linkAt(const QString &path, int page, const QPointF &pt, QRectF &rect, QString &url, int &destPage, int &index);
    void forget(const QString &path);
    // password-protected files: locked() until unlock() succeeds; the password is only kept in memory
    bool locked(const QString &path);
    bool unlock(const QString &path, const QString &password);

private:
    QPdfDocument *doc(const QString &path);
    QMutex m_mutex;
    QHash<QString, QPdfDocument *> m_docs;
};

// EPUB documents are laid out into paper-sized pages (reflowable text).
class EpubCache
{
public:
    static EpubCache &instance();
    int pageCount(const QString &path, const QSizeF &paper);
    void paintPage(QPainter *p, const QString &path, int page, const QRectF &paperRect);
    // case-insensitive search of one page: one rect list (scene coordinates) per match, one rect per line
    QList<QList<QRectF>> find(const QString &path, const QRectF &paperRect, int page, const QString &term);

private:
    struct Book;
    Book *book(const QString &path, const QSizeF &paper);
    QMutex m_mutex;
    QHash<QString, std::shared_ptr<Book>> m_books;
};

// Notebook background templates (":/templates/<name>.template", JSON).
void paintTemplate(QPainter *p, const QString &name, const QRectF &paperRect, const QRectF &visibleScene);
bool templateIsLandscape(const QString &name);

struct SceneOptions {
    QList<bool> layerVisible;   // per layer; missing entries mean visible
    bool drawText = true;
    // typed-text caret and selection (live character indexes); cursor < 0 draws nothing
    int caret = -1;
    int caretAnchor = -1;
    bool caretVisible = false;
    QSet<rm::CrdtId> hiddenItems; // strokes/highlights not painted (selected items shown by the selection preview)
    QSet<rm::CrdtId> onlyItems;   // when not empty: paint only these items
};

// Text layout used for drawing and for anchoring groups to text lines.
struct TextLayoutInfo {
    QHash<rm::CrdtId, double> anchorY;
    QRectF bounds;
};
TextLayoutInfo layoutRootText(const rm::RootText &text);

// Geometry of the typed text. Indexes count characters of the text with "\n" between paragraphs.
struct TextCursorInfo {
    QPointF pos;                // top of the caret in scene coordinates
    double height = 71;         // line height
    QRectF paragraphRect;       // paragraph containing the caret
    bool onLastLine = true;
    bool atNewline = false;     // caret sits at the end of an empty paragraph
    int line = 0;               // line number inside the paragraph
};
TextCursorInfo textCursorInfo(const rm::RootText &text, int index);
int textHitTest(const rm::RootText &text, const QPointF &scenePos);
QList<QRectF> textSelectionRects(const rm::RootText &text, int from, int to);
int textLength(const rm::RootText &text);
// Checkbox marker of a typed checkbox paragraph under the point: returns the live index where the paragraph starts, or -1.
int textCheckboxAt(const rm::RootText &text, const QPointF &scenePos, QRectF *markerRect = nullptr);
// Start/end of the visual line containing index (for Home/End) and the index of the line above/below at the same x.
int textLineEdge(const rm::RootText &text, int index, bool end);
int textMoveVertical(const rm::RootText &text, int index, int direction, double wantedX);

void paintScene(QPainter *p, const rm::Scene &scene, const SceneOptions &opts = {});
void paintRootText(QPainter *p, const rm::RootText &text);

// Everything under the annotations: paper, template or PDF/EPUB page.
void paintBackground(QPainter *p, const PageSource &src, const QRectF &visibleScene, double pixelsPerUnit,
                     bool templateVisible = true);

// Complete page painted (vector where possible) into the target rectangle of any paint device (PDF export).
// backgroundScale: raster pixels per scene unit used for PDF/EPUB page backgrounds.
void paintPage(QPainter *p, const PageSource &src, const QRectF &target, double backgroundScale = 2.0);

// Complete page as an image of the given size (thumbnails, page overview).
QImage renderPage(const PageSource &src, const QSize &size, bool monochrome = false);

// Thumbnail file for a page: generates <doc>.thumbnails/<pageId>.png when missing or stale.
QString ensureThumbnail(const QString &docId, int pageIndex, bool force = false);

} // namespace render
