// SceneView / SceneTileManager / SceneController: the document viewport.
//
// The original renders tiles on a DocumentWorker thread. Here the view paints directly: the
// background (paper, template, PDF/EPUB page) and the annotation scene are drawn with the tile
// manager's scene-to-view transform. PDF pages are rasterised for the visible region only and
// cached until the zoom or the visible region changes enough.
#include "sceneview.h"
#include "cloudsync.h"
#include "libraryqml.h"
#include "librarystore.h"
#include "pentool.h"

#include <QFile>
#include <QInputMethodEvent>
#include <QLoggingCategory>
#include <QPainter>
#include <QQuickWindow>

Q_LOGGING_CATEGORY(lcScene, "rm.sceneview")

using render::PageSource;

// =============================================================================================
// SceneTileManager

SceneTileManager::SceneTileManager(QObject *parent) : QObject(parent)
{
    rmstub::applyOverrides("SceneTileManager", m_props);
    m_props.insert(QStringLiteral("scale"), 1.0);
    m_props.insert(QStringLiteral("center"), QPointF());
    m_props.insert(QStringLiteral("tileSize"), QSize(1024, 1024));
    m_props.insert(QStringLiteral("pendingTiles"), false);
    applyTransform(QPointF(), 1.0);
}

::DocumentWorker *SceneTileManager::worker() const { return m_worker; }

void SceneTileManager::setViewportSize(const QSize &v)
{
    if (viewportSize() == v)
        return;
    m_props.insert(QStringLiteral("viewportSize"), v);
    Q_EMIT viewportSizeChanged();
    applyTransform(center(), scale());
}

void SceneTileManager::setSceneBoundingRect(const QRectF &v)
{
    if (sceneBoundingRect() == v)
        return;
    m_props.insert(QStringLiteral("sceneBoundingRect"), v);
    Q_EMIT sceneBoundingRectChanged();
    applyTransform(center(), scale());
}

void SceneTileManager::applyTransform(QPointF c, double s)
{
    if (!(s > 0) || !std::isfinite(s))
        s = 1.0;
    const QSize vp = viewportSize();
    // keep the content inside the scroll boundary
    const QRectF b = sceneBoundingRect();
    if (m_limit && b.isValid() && vp.width() > 0 && vp.height() > 0) {
        const double halfW = vp.width() / (2 * s), halfH = vp.height() / (2 * s);
        if (b.width() <= 2 * halfW)
            c.setX(b.center().x());
        else
            c.setX(std::clamp(c.x(), b.left() + halfW, b.right() - halfW));
        if (b.height() <= 2 * halfH)
            c.setY(b.center().y());
        else
            c.setY(std::clamp(c.y(), b.top() + halfH, b.bottom() - halfH));
    }
    QTransform t;
    t.translate(vp.width() / 2.0, vp.height() / 2.0);
    t.scale(s, s);
    t.translate(-c.x(), -c.y());
    const bool changed = center() != c || scale() != s || sceneToViewTransform() != t;
    m_props.insert(QStringLiteral("center"), c);
    m_props.insert(QStringLiteral("scale"), s);
    m_props.insert(QStringLiteral("sceneToViewTransform"), t);
    m_props.insert(QStringLiteral("viewToSceneTransform"), t.inverted());
    if (changed)
        Q_EMIT transformChanged();
}

void SceneTileManager::clampCenter() { applyTransform(center(), scale()); }

void SceneTileManager::setFocalPoint(const QPointF &sceneCenter, double s) { applyTransform(sceneCenter, s); }

void SceneTileManager::zoomOnPoint(const QPointF &pointInView, double zoomFactor)
{
    const double ns = scale() * zoomFactor;
    if (!(ns > 0))
        return;
    const QPointF sp = viewToScene(pointInView);
    const QSize vp = viewportSize();
    const QPointF fromCenter = pointInView - QPointF(vp.width() / 2.0, vp.height() / 2.0);
    applyTransform(sp - fromCenter / ns, ns);
}

void SceneTileManager::zoom(double zoomFactor)
{
    const QSize vp = viewportSize();
    zoomOnPoint(QPointF(vp.width() / 2.0, vp.height() / 2.0), zoomFactor);
}

void SceneTileManager::moveViewBy(const QPointF &viewOffset)
{
    applyTransform(center() - viewOffset / scale(), scale());
}

void SceneTileManager::reset() { applyTransform(QPointF(), 1.0); }
void SceneTileManager::reload() { Q_EMIT changed(viewportRect(), QVariant()); }
void SceneTileManager::requestMissingTiles() {}

QPointF SceneTileManager::viewToScene(const QPointF &p) { return viewToSceneTransform().map(p); }
QRectF SceneTileManager::viewToScene(const QRectF &r) { return viewToSceneTransform().mapRect(r); }
QPointF SceneTileManager::sceneToView(const QPointF &p) { return sceneToViewTransform().map(p); }
QRectF SceneTileManager::sceneToView(const QRectF &r) { return sceneToViewTransform().mapRect(r); }

QRect SceneTileManager::viewportRect() { return QRect(QPoint(), viewportSize()); }

void SceneTileManager::scrollToMakeSceneRectangleVisible(const QRectF &rectInScene, int l, int t, int r, int b)
{
    const QRectF v = sceneToView(rectInScene);
    const QSize vp = viewportSize();
    constexpr int ignore = -100000;
    double dx = 0, dy = 0;
    if (t > ignore && v.top() < t) dy = t - v.top();
    else if (b > ignore && v.bottom() > vp.height() - b) dy = (vp.height() - b) - v.bottom();
    if (l > ignore && v.left() < l) dx = l - v.left();
    else if (r > ignore && v.right() > vp.width() - r) dx = (vp.width() - r) - v.right();
    if (dx != 0 || dy != 0)
        moveViewBy(QPointF(dx, dy));
}

void SceneTileManager::scrollToMakeScenePositionVisible(const QPointF &posInScene, int l, int t, int r, int b)
{
    scrollToMakeSceneRectangleVisible(QRectF(posInScene, QSizeF(0, 0)), l, t, r, b);
}

// =============================================================================================
// SceneController

SceneController::SceneController(QObject *parent) : QObject(parent)
{
    rmstub::applyOverrides("SceneController", m_props);
    connect(backend::CloudSync::instance(), &backend::CloudSync::filesChanged, this, &SceneController::adoptDiskChanges);
    const QRectF note(-render::kPaperWidth / 2, 0, render::kPaperWidth, render::kPaperHeight);
    m_props.insert(QStringLiteral("defaultNoteBounds"), note);
    m_props.insert(QStringLiteral("defaultPortraitBounds"), note);
    m_props.insert(QStringLiteral("paperNoteBounds"), note);
    m_props.insert(QStringLiteral("paperPortraitBounds"), note);
    m_props.insert(QStringLiteral("explicitPaperSize"), note.size());
    m_props.insert(QStringLiteral("boundingRect"), note);
    m_props.insert(QStringLiteral("primaryContentRect"), note);
    m_props.insert(QStringLiteral("backgroundVisible"), true);
    m_props.insert(QStringLiteral("isRootDocumentVisible"), true);
    m_props.insert(QStringLiteral("textLineHeight"), 71);
}

::DocumentWorker *SceneController::worker() const { return m_worker; }
::SceneKeyHandler *SceneController::sceneKeyHandler() const { return m_keyHandler; }

void SceneController::setProp(const char *name, const QVariant &v)
{
    const QString key = QString::fromLatin1(name);
    if (m_props.value(key) == v)
        return;
    m_props.insert(key, v);
    // emit "<name>Changed" (or the declared NOTIFY) via the meta object
    const QMetaObject *mo = metaObject();
    const int pi = mo->indexOfProperty(name);
    if (pi >= 0) {
        const QMetaProperty prop = mo->property(pi);
        if (prop.hasNotifySignal()) {
            const QMetaMethod sig = prop.notifySignal();
            if (sig.parameterCount() == 0)
                sig.invoke(this, Qt::DirectConnection);
        }
    }
}

void SceneController::load(const PageSource &src)
{
    flushSave();
    m_source = src;
    m_undo.clear();
    m_redo.clear();
    m_selected.clear();
    m_live.reset();
    m_erasing.clear();
    m_bytes.clear();
    {
        QFile rf(src.rmPath);
        if (rf.open(QIODevice::ReadOnly))
            m_bytes = rf.readAll();
    }
    m_disk = m_bytes;
    QString err;
    if (!rm::readScene(src.rmPath, m_scene, &err)) // also resolves the page's image files
        qCWarning(lcScene) << "cannot read" << src.rmPath << err;
    m_layerVisible.clear();
    m_layerNames.clear();
    for (int i = 0; i < m_scene.layers.size(); ++i) {
        m_layerVisible.append(m_scene.layers[i]->visible);
        const QString label = m_scene.layers[i]->label;
        m_layerNames.append(label.isEmpty() ? QStringLiteral("Layer %1").arg(i + 1) : label);
    }
    if (m_layerNames.isEmpty()) {
        m_layerVisible.append(true);
        m_layerNames.append(QStringLiteral("Layer 1"));
    }
    const QRectF paper = src.paperRect();
    const QRectF items = m_scene.contentBounds();
    const render::TextLayoutInfo text = render::layoutRootText(m_scene.text);
    QRectF bounds = paper;
    if (src.isNotePage()) {
        bounds |= items;
        if (text.bounds.isValid())
            bounds |= text.bounds;
    }
    m_props.insert(QStringLiteral("pageId"), src.pageId);
    setProp("explicitPaperSize", src.paperSize);
    setProp("paperPortraitBounds", paper);
    setProp("paperNoteBounds", paper);
    setProp("primaryContentRect", paper);
    setProp("itemsBoundingRect", items);
    setProp("boundingRect", bounds);
    setProp("hasAnnotations", m_scene.hasContent());
    m_cursor = m_anchor = 0;
    m_textActive = false;
    updateTextState();
    emitLayers();
    setProp("currentLayer", int(m_layerNames.size() - 1));
    Q_EMIT updated();
    Q_EMIT repaintNeeded();
}

QList<bool> SceneController::layerVisibility() const { return m_layerVisible; }

void SceneController::emitLayers()
{
    m_props.insert(QStringLiteral("layerCount"), QVariant::fromValue(qsizetype(m_layerNames.size())));
    Q_EMIT layerStatesChanged();
}

void SceneController::requestDeferredCompleted()
{
    // closing the page: refresh its thumbnail if the page changed since the last one
    if (m_source.valid && !m_source.docId.isEmpty())
        render::ensureThumbnail(m_source.docId, m_source.pageIndex);
}

void SceneController::setCurrentLayer(int layer)
{
    if (layer >= 0 && layer < m_layerNames.size())
        setProp("currentLayer", layer);
}

QString SceneController::layerName(int layer) { return m_layerNames.value(layer); }

bool SceneController::isLayerVisible(int layer) { return m_layerVisible.value(layer, true); }

void SceneController::setBackgroundVisible(bool visible)
{
    setProp("backgroundVisible", visible);
    Q_EMIT repaintNeeded();
}

void SceneController::setRootDocumentVisible(bool visible)
{
    setProp("isRootDocumentVisible", visible);
    Q_EMIT repaintNeeded();
}

namespace {
QPointF sceneToPdf(const PageSource &s, const QPointF &p)
{
    return QPointF((p.x() - s.paperRect().left()) / render::kPdfScale, (p.y() - s.paperRect().top()) / render::kPdfScale);
}
QRectF pdfToScene(const PageSource &s, const QRectF &r)
{
    return QRectF(s.paperRect().left() + r.left() * render::kPdfScale, s.paperRect().top() + r.top() * render::kPdfScale,
                  r.width() * render::kPdfScale, r.height() * render::kPdfScale);
}
} // namespace

void SceneController::selectGlyphsFromPositions(const QPointF &anchorPosition, const QPointF &cursorPosition)
{
    if (m_source.pdfPath.isEmpty() || m_source.sourcePage < 0)
        return;
    QList<QRectF> rects;
    QString text;
    int s = 0, e = 0;
    render::PdfCache::instance().selection(m_source.pdfPath, m_source.sourcePage, sceneToPdf(m_source, anchorPosition),
                                           sceneToPdf(m_source, cursorPosition), rects, text, s, e);
    QList<QRectF> scene;
    for (const QRectF &r : rects)
        scene.append(pdfToScene(m_source, r));
    Q_EMIT glyphsSelected(scene, text, s, e, scene.isEmpty() ? QPointF() : scene.first().topLeft(),
                          scene.isEmpty() ? QPointF() : scene.last().bottomRight());
}

void SceneController::selectGlyphWordAtPoint(const QPointF &scenePos)
{
    if (m_source.pdfPath.isEmpty() || m_source.sourcePage < 0)
        return;
    QList<QRectF> rects;
    QString text;
    int s = 0, e = 0;
    if (!render::PdfCache::instance().wordAt(m_source.pdfPath, m_source.sourcePage, sceneToPdf(m_source, scenePos), rects, text, s, e))
        return;
    QList<QRectF> scene;
    for (const QRectF &r : rects)
        scene.append(pdfToScene(m_source, r));
    Q_EMIT glyphsSelected(scene, text, s, e, scene.isEmpty() ? QPointF() : scene.first().topLeft(),
                          scene.isEmpty() ? QPointF() : scene.last().bottomRight());
}

void SceneController::clearPdfTextSelection() {}

::SceneLink SceneController::linkAt(const QPointF &scenePosition)
{
    ::SceneLink link;
    if (m_source.pdfPath.isEmpty() || m_source.sourcePage < 0) {
        QRectF r;
        const int idx = render::textCheckboxAt(m_scene.text, scenePosition, &r);
        if (idx >= 0) {
            link.m_valid = true;
            link.m_rect = r;
            link.m_index = idx;
            link.m_destinationUrl = QStringLiteral("checkbox:%1").arg(idx);
        }
        return link;
    }
    QRectF r;
    QString url;
    int page = -1, index = -1;
    if (!render::PdfCache::instance().linkAt(m_source.pdfPath, m_source.sourcePage, sceneToPdf(m_source, scenePosition), r, url, page, index))
        return link;
    link.m_valid = true;
    link.m_rect = pdfToScene(m_source, r);
    link.m_index = index;
    // internal links name a page of the PDF; map it to the page of the notebook that shows it
    if (page >= 0) {
        int target = page;
        if (const auto *e = backend::LibraryStore::instance()->entry(m_source.docId)) {
            for (int i = 0; i < e->pageIds.size(); ++i) {
                if (render::resolvePage(m_source.docId, i).sourcePage == page) {
                    target = i;
                    break;
                }
            }
        }
        link.m_destinationUrl = QStringLiteral("page:%1").arg(target);
    } else {
        link.m_destinationUrl = url;
    }
    return link;
}

void SceneController::dumpScene()
{
    qCInfo(lcScene) << "page" << m_source.pageId << "layers" << m_scene.layers.size() << "paragraphs"
                    << m_scene.text.paragraphs.size() << "bounds" << m_scene.contentBounds();
}

// =============================================================================================
// SceneView

class SceneView::Painter : public QQuickPaintedItem
{
public:
    explicit Painter(SceneView *view) : QQuickPaintedItem(view), m_view(view)
    {
        setAntialiasing(true);
        setOpaquePainting(false);
        m_refine.setSingleShot(true);
        m_refine.setInterval(120);
        QObject::connect(&m_refine, &QTimer::timeout, this, [this] { m_refineNow = true; update(); });
    }

    void invalidateBackground() { m_bg = QImage(); update(); }

    void paint(QPainter *p) override
    {
        SceneTileManager *tm = m_view->m_tileManager;
        SceneController *sc = m_view->m_controller;
        if (!tm || !sc || !sc->source().valid)
            return;
        const PageSource &src = sc->source();
        const QTransform t = tm->sceneToViewTransform();
        const double s = tm->scale();
        const QRectF view(0, 0, width(), height());
        const QRectF visibleScene = t.inverted().mapRect(view);
        const QRectF paper = src.paperRect();

        const QTransform baseTransform = p->transform(); // Qt applies the window's device pixel ratio here
        p->setRenderHint(QPainter::Antialiasing, true);
        p->setRenderHint(QPainter::SmoothPixmapTransform, true);

        const bool rasterBackground = (!src.pdfPath.isEmpty() || !src.epubPath.isEmpty()) && src.sourcePage >= 0;
        if (rasterBackground) {
            p->fillRect(t.mapRect(paper), Qt::white);
            updateBackground(src, s, visibleScene);
            if (!m_bg.isNull())
                p->drawImage(t.mapRect(m_bgScene), m_bg);
            p->setTransform(t * baseTransform, false);
        } else {
            p->setTransform(t * baseTransform, false);
            render::paintBackground(p, src, visibleScene, s, sc->backgroundVisible());
        }
        render::SceneOptions opts;
        opts.layerVisible = sc->layerVisibility();
        opts.drawText = sc->isRootDocumentVisible();
        opts.hiddenItems = sc->selectedIds();
        opts.hiddenItems.unite(sc->erasing());
        if (sc->textActive()) {
            opts.caret = sc->caretIndex();
            opts.caretAnchor = sc->caretAnchor();
            opts.caretVisible = sc->caretVisible();
        }
        if (sc->composing()) {
            const rm::Scene composed = sc->composedScene(&opts.caret);
            opts.caretAnchor = opts.caret;
            render::paintScene(p, composed, opts);
        } else {
            render::paintScene(p, sc->scene(), opts);
        }
        if (const std::optional<rm::Stroke> &live = sc->liveStroke(); live && !live->points.isEmpty()) {
            // the stroke being drawn, on top until it is written into its layer
            rm::Scene liveScene;
            auto layer = std::make_shared<rm::Group>();
            rm::Item item;
            item.kind = rm::Item::StrokeItem;
            item.stroke = *live;
            layer->items.append(item);
            liveScene.layers.append(layer);
            render::SceneOptions liveOpts;
            liveOpts.drawText = false;
            render::paintScene(p, liveScene, liveOpts);
        }
    }

private:
    // Raster background for PDF/EPUB pages: the visible region (plus a margin) at screen resolution.
    void updateBackground(const PageSource &src, double s, const QRectF &visibleScene)
    {
        const QRectF paper = src.paperRect();
        const QRectF want = visibleScene.intersected(paper);
        if (want.isEmpty())
            return;
        const bool scaleOk = !m_bg.isNull() && std::abs(m_bgScale - s) / s < 0.01;
        const bool covered = m_bgScene.contains(want) && m_bgPage == src.pageId + src.docId;
        if (scaleOk && covered)
            return;
        // While zooming, keep showing the old image and refine shortly after the gesture settles.
        if (!m_bg.isNull() && covered && !m_refineNow && m_bgPage == src.pageId + src.docId) {
            m_refine.start();
            return;
        }
        m_refineNow = false;
        const QRectF region = (visibleScene.adjusted(-visibleScene.width() / 2, -visibleScene.height() / 2,
                                                     visibleScene.width() / 2, visibleScene.height() / 2)).intersected(paper);
        const QSize full(std::max(1, int(std::ceil(paper.width() * s))), std::max(1, int(std::ceil(paper.height() * s))));
        QRect clip(int(std::floor((region.left() - paper.left()) * s)), int(std::floor((region.top() - paper.top()) * s)),
                   int(std::ceil(region.width() * s)), int(std::ceil(region.height() * s)));
        clip = clip.intersected(QRect(QPoint(), full));
        if (clip.isEmpty())
            return;
        QImage img;
        if (!src.pdfPath.isEmpty()) {
            img = render::PdfCache::instance().renderRegion(src.pdfPath, src.sourcePage, full, clip);
        } else {
            img = QImage(clip.size(), QImage::Format_ARGB32_Premultiplied);
            img.fill(Qt::white);
            QPainter ip(&img);
            ip.setRenderHint(QPainter::Antialiasing, true);
            ip.translate(-clip.topLeft());
            ip.scale(s, s);
            ip.translate(-paper.topLeft());
            render::EpubCache::instance().paintPage(&ip, src.epubPath, src.sourcePage, paper);
        }
        m_bg = img;
        m_bgScale = s;
        m_bgPage = src.pageId + src.docId;
        m_bgScene = QRectF(paper.left() + clip.left() / s, paper.top() + clip.top() / s, clip.width() / s, clip.height() / s);
    }

    SceneView *m_view;
    QImage m_bg;
    QRectF m_bgScene;
    double m_bgScale = 0;
    QString m_bgPage;
    QTimer m_refine;
    bool m_refineNow = false;
};

namespace {
QList<SceneView *> &sceneViews()
{
    static QList<SceneView *> views;
    return views;
}
} // namespace

const QList<SceneView *> &SceneView::instances() { return sceneViews(); }

SceneView::SceneView(QObject *parent) : QQuickItem(qobject_cast<QQuickItem *>(parent))
{
    rmstub::applyOverrides("SceneView", m_props);
    m_props.insert(QStringLiteral("status"), int(Status::Inactive));
    m_props.insert(QStringLiteral("pageStatus"), 0);
    m_props.insert(QStringLiteral("defaultScale"), 1.0);
    m_props.insert(QStringLiteral("penScale"), 1.0);
    m_props.insert(QStringLiteral("limitScrollingToPaper"), true);
    m_props.insert(QStringLiteral("tileSize"), QSize(1024, 1024));
    setFlag(QQuickItem::ItemAcceptsInputMethod, true);
    connect(this, &SceneView::textModeEnabledChanged, this, [this] {
        if (!textModeEnabled() && m_controller->composing())
            m_controller->setPreedit(QString(), 0);
        updateInputMethod(Qt::ImEnabled);
    });
    m_worker = new ::DocumentWorker(this);
    m_keyHandler = new ::SceneKeyHandler(this);
    m_controller = new SceneController(this);
    m_controller->setWorker(m_worker);
    m_controller->setKeyHandlerObject(m_keyHandler);
    m_tileManager = new SceneTileManager(this);
    m_tileManager->setWorker(m_worker);
    m_painter = new Painter(this);
    connect(m_tileManager, &SceneTileManager::transformChanged, m_painter, [this] { m_painter->update(); });
    connect(m_tileManager, &SceneTileManager::changed, m_painter, [this] { m_painter->update(); });
    connect(m_controller, &SceneController::repaintNeeded, m_painter, [this] { m_painter->invalidateBackground(); });
    connect(m_controller, &SceneController::caretChanged, m_painter, [this] { m_painter->update(); });
    connect(m_controller, &SceneController::backgroundVisibleChanged, m_painter, [this] { m_painter->update(); });
    sceneViews().append(this);
    // typing and the pen exclude each other: entering text mode puts the pen away
    connect(this, &SceneView::textModeEnabledChanged, this, [this] {
        if (textModeEnabled())
            PenTool::instance()->setActive(false);
    });
}

SceneView::~SceneView() { sceneViews().removeAll(this); }

::SceneKeyHandler *SceneView::keyHandler() const { return m_keyHandler; }
::SceneController *SceneView::controller() const { return m_controller; }
::SceneTileManager *SceneView::tileManager() const { return m_tileManager; }
::DocumentWorker *SceneView::worker() const { return m_worker; }

void SceneView::setProp(const char *name, const QVariant &v)
{
    const QString key = QString::fromLatin1(name);
    if (m_props.value(key) == v)
        return;
    m_props.insert(key, v);
    const int pi = metaObject()->indexOfProperty(name);
    if (pi >= 0 && metaObject()->property(pi).hasNotifySignal()) {
        const QMetaMethod sig = metaObject()->property(pi).notifySignal();
        if (sig.parameterCount() == 0)
            sig.invoke(this, Qt::DirectConnection);
    }
}

void SceneView::setPageId(const QString &v)
{
    if (pageId() == v)
        return;
    m_props.insert(QStringLiteral("pageId"), v);
    Q_EMIT pageIdChanged();
    scheduleLoad();
}

void SceneView::setDocument(QObject *v)
{
    if (document() == v)
        return;
    m_props.insert(QStringLiteral("document"), QVariant::fromValue(v));
    Q_EMIT documentWrapperChanged();
    scheduleLoad();
}

void SceneView::componentComplete()
{
    QQuickItem::componentComplete();
    scheduleLoad();
}

void SceneView::scheduleLoad()
{
    if (m_loadScheduled)
        return;
    m_loadScheduled = true;
    QTimer::singleShot(0, this, [this] { m_loadScheduled = false; load(); });
}

void SceneView::load()
{
    QObject *doc = document();
    const QString pid = pageId();
    if (!doc || pid.isEmpty())
        return;
    const QString docId = doc->property("id").toString();
    setProp("status", int(Status::Updating));
    const PageSource src = render::resolvePageId(docId, pid);
    if (!src.valid) {
        setProp("pageStatusDetails", QStringLiteral("page %1 not found").arg(pid));
        setProp("pageStatus", 3); // LoadError
        Q_EMIT pageStatusChanged();
        return;
    }
    m_tileManager->setFixedPageId(pid);
    m_tileManager->setViewportSize(size().toSize());
    m_controller->setPreedit(QString(), 0);
    m_controller->load(src);
    const QRectF paper = src.paperRect();
    m_tileManager->setScrollLimit(paper, limitScrollingToPaper());
    m_tileManager->setSceneBoundingRect(src.isNotePage() ? m_controller->boundingRect() : paper);
    updateFocalPoint();
    setProp("sceneExteriorBoundary", paper);
    setProp("textContentBoundary", m_controller->rootDocumentBoundingRect());
    setProp("pageStatus", 8); // Ready
    setProp("awaitingInitialTileSet", false);
    setProp("status", int(Status::Active));
    m_painter->invalidateBackground();
}

void SceneView::updateFocalPoint()
{
    const QRectF paper = m_controller->paperPortraitBounds();
    const QSizeF vs = size();
    if (paper.isEmpty() || vs.isEmpty())
        return;
    const double fit = std::min(vs.width() / paper.width(), vs.height() / paper.height());
    m_props.insert(QStringLiteral("defaultScale"), fit);
    m_props.insert(QStringLiteral("penScale"), fit);
    m_props.insert(QStringLiteral("defaultCenter"), paper.center());
    Q_EMIT defaultFocalPointChanged();
    if (!m_initialFocalSet) {
        m_initialFocalSet = true;
        m_tileManager->setFocalPoint(QPointF(paper.center().x(), paper.height() / 2), fit);
    }
}

void SceneView::geometryChange(const QRectF &newGeometry, const QRectF &oldGeometry)
{
    QQuickItem::geometryChange(newGeometry, oldGeometry);
    m_painter->setSize(newGeometry.size());
    m_tileManager->setViewportSize(newGeometry.size().toSize());
    if (status() == int(Status::Active))
        updateFocalPoint();
}

void SceneView::setFocalPoint(const QPointF &sceneCenter, double scale) { m_tileManager->setFocalPoint(sceneCenter, scale); }

void SceneView::setFocalPointToContent()
{
    const QRectF b = m_controller->boundingRect();
    m_tileManager->setFocalPoint(b.center(), defaultScale());
}

bool SceneView::isNotePage() { return m_controller->source().isNotePage(); }

void SceneView::recenter()
{
    const QRectF paper = m_controller->paperPortraitBounds();
    m_tileManager->setFocalPoint(QPointF(paper.center().x(), m_tileManager->center().y()), m_tileManager->scale());
}

void SceneView::updateStatus() {}

::SceneKeyHandlerAction SceneView::processKey(int key, int modifiers, bool isAutoRepeat, const QString &text)
{
    Q_UNUSED(isAutoRepeat)
    using T = ::SceneKeyHandlerAction::Type;
    ::SceneKeyHandlerAction a;
    auto set = [&](T t) { a.m_type = int(t); return a; };
    const bool ctrl = modifiers & Qt::ControlModifier;
    const bool shift = modifiers & Qt::ShiftModifier;
    const bool alt = (modifiers & Qt::AltModifier) && !ctrl; // AltGr arrives as Ctrl+Alt
    switch (key) {
    case Qt::Key_PageUp: return set(T::PageUp);
    case Qt::Key_PageDown: return set(T::PageDown);
    case Qt::Key_Return: case Qt::Key_Enter: return set(shift ? T::LineBreak : T::Enter);
    case Qt::Key_Backspace: return set(ctrl ? T::DeleteStartOfWord : T::Backspace);
    case Qt::Key_Delete: return set(ctrl ? T::DeleteEndOfWord : T::Delete);
    case Qt::Key_Left: case Qt::Key_Right: case Qt::Key_Up: case Qt::Key_Down: case Qt::Key_Home: case Qt::Key_End:
        return set(T::CursorMove);
    case Qt::Key_Tab: return set(T::Indent);
    case Qt::Key_Backtab: return set(T::Unindent);
    default: break;
    }
    if (ctrl && !alt) {
        switch (key) {
        case Qt::Key_A: return set(T::SelectAll);
        case Qt::Key_Z: return set(shift ? T::Redo : T::Undo);
        case Qt::Key_Y: return set(T::Redo);
        case Qt::Key_C: return set(T::Copy);
        case Qt::Key_X: return set(T::Cut);
        case Qt::Key_V: return set(shift ? T::PasteAndMatchStyle : T::Paste);
        case Qt::Key_B: return set(T::BoldStyle);
        case Qt::Key_I: return set(T::ItalicStyle);
        default: break;
        }
        if (!(modifiers & Qt::AltModifier))
            return a;
    }
    if (!text.isEmpty() && !text.at(0).isNonCharacter() && text.at(0).unicode() >= 0x20 && text.at(0).unicode() != 0x7f)
        return set(T::KeyStroke);
    return a;
}

void SceneView::inputMethodEvent(QInputMethodEvent *event)
{
    if (!textModeEnabled()) {
        event->ignore();
        return;
    }
    // Committed text goes into the page; the composition string is only drawn at the caret.
    if (!event->commitString().isEmpty() || event->replacementLength() > 0) {
        m_controller->setPreedit(QString(), 0);
        const int pos = m_controller->caretIndex(), anchor = m_controller->caretAnchor();
        if (event->replacementStart() == 0 && event->replacementLength() == 0)
            m_controller->replaceText(event->commitString(), std::min(pos, anchor), std::abs(pos - anchor)); // over the selection
        else
            m_controller->replaceText(event->commitString(), pos + event->replacementStart(), event->replacementLength());
    }
    int cursor = int(event->preeditString().size());
    for (const QInputMethodEvent::Attribute &a : event->attributes())
        if (a.type == QInputMethodEvent::Cursor)
            cursor = a.start;
    m_controller->setPreedit(event->preeditString(), cursor);
    event->accept();
    updateInputMethod(Qt::ImCursorRectangle | Qt::ImCursorPosition | Qt::ImAnchorPosition | Qt::ImSurroundingText);
}

QVariant SceneView::inputMethodQuery(Qt::InputMethodQuery query) const
{
    switch (query) {
    case Qt::ImEnabled: return textModeEnabled();
    case Qt::ImHints: return int(Qt::ImhMultiLine);
    case Qt::ImSurroundingText: return m_controller->textContent();
    case Qt::ImCursorPosition: return m_controller->caretIndex();
    case Qt::ImAnchorPosition: return m_controller->caretAnchor();
    case Qt::ImCursorRectangle: return m_tileManager->sceneToViewTransform().mapRect(m_controller->caretRect());
    default: return QQuickItem::inputMethodQuery(query);
    }
}

void SceneView::keyPressEvent(QKeyEvent *event)
{
    const ::SceneKeyHandlerAction a = processKey(event->key(), int(event->modifiers()), event->isAutoRepeat(), event->text());
    qCDebug(lcScene) << "key" << event->key() << event->text() << "action" << a.m_type << "textMode" << textModeEnabled();
    if (a.m_type == int(::SceneKeyHandlerAction::Type::None) || !textModeEnabled()) {
        event->ignore();
        return;
    }
    m_controller->setPendingKey(event->key(), int(event->modifiers()), event->text());
    Q_EMIT sceneKeyActionReceived(a);
    event->accept();
}

// =============================================================================================
// SceneLayersModel

namespace xofm::libs::sceneview {

SceneLayersModel::SceneLayersModel(QObject *parent) : QAbstractListModel(parent) {}

void SceneLayersModel::setController(QObject *v)
{
    auto *c = qobject_cast<::SceneController *>(v);
    if (m_controller == c)
        return;
    if (m_controller)
        disconnect(m_controller, nullptr, this, nullptr);
    m_controller = c;
    if (c) {
        connect(c, &::SceneController::layerStatesChanged, this, &SceneLayersModel::reload);
        connect(c, &::SceneController::currentLayerChanged, this, &SceneLayersModel::reload);
    }
    Q_EMIT controllerChanged();
    reload();
}

void SceneLayersModel::reload()
{
    beginResetModel();
    const int old = m_count;
    m_count = m_controller ? int(m_controller->layerCount()) : 0;
    endResetModel();
    if (old != m_count)
        Q_EMIT countChanged();
}

int SceneLayersModel::rowCount(const QModelIndex &parent) const { return parent.isValid() ? 0 : m_count; }

QVariant SceneLayersModel::data(const QModelIndex &index, int role) const
{
    if (!m_controller || !index.isValid() || index.row() >= m_count)
        return {};
    const int i = index.row();
    switch (role) {
    case LayerIndex: return i;
    case LayerName: return m_controller->layerName(i);
    case LayerVisible: return m_controller->isLayerVisible(i);
    case LayerSelected: return m_controller->currentLayer() == i;
    case LayerMoveUpEnabled: return i < m_count - 1;
    case LayerMoveDownEnabled: return i > 0;
    case LayerMergeEnabled: return i > 0;
    case LayerTrashEnabled: return m_count > 1;
    default: return {};
    }
}

QHash<int, QByteArray> SceneLayersModel::roleNames() const
{
    return {{LayerIndex, "layerIndex"}, {LayerName, "layerName"}, {LayerVisible, "layerVisible"},
            {LayerSelected, "layerSelected"}, {LayerMoveUpEnabled, "layerMoveUpEnabled"},
            {LayerMoveDownEnabled, "layerMoveDownEnabled"}, {LayerMergeEnabled, "layerMergeEnabled"},
            {LayerTrashEnabled, "layerTrashEnabled"}};
}

} // namespace xofm::libs::sceneview
