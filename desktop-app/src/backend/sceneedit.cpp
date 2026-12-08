// SceneController editing: selecting, deleting, moving, scaling and rotating strokes, undo/redo, saving.
//
// The page's .rm file is edited as raw bytes (rmlines.cpp: deleteItems / transformStrokes), so everything
// the app does not understand stays byte-identical. Every edit pushes the previous bytes on the undo stack
// and schedules a save of the .rm file (written atomically) plus a touch of the document's metadata so
// that sync uploads it.
#include "sceneview.h"
#include "librarystore.h"

#include <QBuffer>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QImageReader>
#include <QPainter>
#include <QLoggingCategory>
#include <QSaveFile>
#include <QUuid>

#include <cmath>

Q_LOGGING_CATEGORY(lcEdit, "rm.sceneedit")

using rm::CrdtId;

namespace {
void collectStrokes(const rm::Group &g, QList<const rm::Stroke *> &out, const QList<bool> *vis, int layer, int depth = 0)
{
    Q_UNUSED(vis) Q_UNUSED(layer)
    if (depth > 64 || !g.visible)
        return;
    for (const rm::Item &i : g.items) {
        if (i.kind == rm::Item::StrokeItem)
            out.append(&i.stroke);
        else if (i.kind == rm::Item::GroupItem && i.group)
            collectStrokes(*i.group, out, vis, layer, depth + 1);
    }
}
bool strokeInRect(const rm::Stroke &s, const QRectF &r)
{
    if (s.itemId.isNull() || s.points.isEmpty())
        return false;
    if (!s.bounds().intersects(r))
        return false;
    for (const rm::Point &p : s.points)
        if (r.contains(p.x, p.y))
            return true;
    // a stroke crossing the rectangle without a sampled point inside it
    for (int i = 1; i < s.points.size(); ++i) {
        const QLineF seg(s.points[i - 1].x, s.points[i - 1].y, s.points[i].x, s.points[i].y);
        const QLineF edges[4] = {QLineF(r.topLeft(), r.topRight()), QLineF(r.topRight(), r.bottomRight()),
                                 QLineF(r.bottomRight(), r.bottomLeft()), QLineF(r.bottomLeft(), r.topLeft())};
        for (const QLineF &e : edges)
            if (seg.intersects(e, nullptr) == QLineF::BoundedIntersection)
                return true;
    }
    return false;
}
} // namespace

QList<const rm::Stroke *> SceneController::strokesOf(const QSet<CrdtId> &ids) const
{
    QList<const rm::Stroke *> all, out;
    for (int l = 0; l < m_scene.layers.size(); ++l)
        collectStrokes(*m_scene.layers[l], all, nullptr, l);
    for (const rm::Stroke *s : all)
        if (ids.contains(s->itemId))
            out.append(s);
    return out;
}

QList<const rm::Image *> SceneController::imagesOf(const QSet<CrdtId> *ids) const
{
    QList<const rm::Image *> out;
    std::function<void(const rm::Group &, int)> walk = [&](const rm::Group &g, int depth) {
        if (depth > 64 || !g.visible)
            return;
        for (const rm::Item &i : g.items) {
            if (i.kind == rm::Item::ImageItem && (!ids || ids->contains(i.image.itemId)))
                out.append(&i.image);
            else if (i.kind == rm::Item::GroupItem && i.group)
                walk(*i.group, depth + 1);
        }
    };
    for (const auto &l : m_scene.layers)
        walk(*l, 0);
    return out;
}

QRectF SceneController::selectionBounds() const
{
    QRectF r;
    for (const rm::Stroke *s : strokesOf(m_selected))
        r |= s->bounds();
    for (const rm::Image *i : imagesOf(&m_selected))
        r |= i->bounds();
    return r;
}

void SceneController::emitSelection(bool resetHandler)
{
    Q_EMIT caretChanged(); // repaint: selected strokes are shown by the selection preview
    setProp("selectionItemCount", int(m_selected.size()));
    setProp("selectionContainsStroke", !strokesOf(m_selected).isEmpty());
    setProp("selectionContainsImage", !imagesOf(&m_selected).isEmpty());
    if (resetHandler)
        Q_EMIT areaSelected(currentLayer(), m_selected.isEmpty() ? QRectF() : selectionBounds());
}

QList<QRect> SceneController::getLineBoundingRectsToBeSelected(const QRect &area)
{
    QList<QRect> out;
    QList<const rm::Stroke *> all;
    for (int l = 0; l < m_scene.layers.size(); ++l)
        collectStrokes(*m_scene.layers[l], all, nullptr, l);
    for (const rm::Stroke *s : all)
        if (strokeInRect(*s, QRectF(area)))
            out.append(s->bounds().toAlignedRect());
    return out;
}

QList<QRect> SceneController::getLineBoundingRectsToBeSelected()
{
    QList<QRect> out;
    for (const rm::Stroke *s : strokesOf(m_selected))
        out.append(s->bounds().toAlignedRect());
    for (const rm::Image *i : imagesOf(&m_selected))
        out.append(i->bounds().toAlignedRect());
    return out;
}

void SceneController::addSelectionRect(const QRect &rect, int selectionMode)
{
    QList<const rm::Stroke *> all;
    for (int l = 0; l < m_scene.layers.size(); ++l)
        collectStrokes(*m_scene.layers[l], all, nullptr, l);
    QSet<CrdtId> hit;
    for (const rm::Stroke *s : all)
        if (strokeInRect(*s, QRectF(rect)))
            hit.insert(s->itemId);
    // an image is selected when the rectangle covers its centre
    for (const rm::Image *i : imagesOf(nullptr))
        if (QRectF(rect).contains(i->bounds().center()))
            hit.insert(i->itemId);
    if (selectionMode == ToggleSelection) {
        for (const CrdtId &id : std::as_const(hit)) {
            if (m_selected.contains(id))
                m_selected.remove(id);
            else
                m_selected.insert(id);
        }
    } else {
        m_selected = hit;
    }
    emitSelection(true);
}

bool SceneController::selectImageAtPoint(const QPointF &scenePosition, int layer)
{
    if (layer < 0 || layer >= m_scene.layers.size())
        return false;
    QSet<CrdtId> inLayer;
    for (const rm::Item &i : m_scene.layers[layer]->items)
        if (i.kind == rm::Item::ImageItem)
            inLayer.insert(i.image.itemId);
    CrdtId hit;
    for (const rm::Image *i : imagesOf(&inLayer)) // the last one is drawn on top
        if (i->bounds().contains(scenePosition))
            hit = i->itemId;
    if (hit.isNull())
        return false;
    m_selected = {hit};
    // after the caller has switched to selection mode, or the interface ignores it
    QMetaObject::invokeMethod(this, [this] { emitSelection(true); }, Qt::QueuedConnection);
    return true;
}

void SceneController::clearSelectedItems()
{
    if (m_selected.isEmpty())
        return;
    m_selected.clear();
    emitSelection(false);
}

void SceneController::applyPendingEdit(int layer) { Q_UNUSED(layer) }

// ---------------------------------------------------------------------------------------------

void SceneController::reloadSceneFromBytes()
{
    QString err;
    rm::Scene fresh;
    if (!rm::readSceneData(m_bytes, fresh, &err)) {
        qCWarning(lcEdit) << "edited scene does not parse:" << err;
        return;
    }
    m_scene = fresh;
    rm::resolveImagePaths(m_scene, pageImageDir());
    rebuildLayerLists();
    // keep layer names/visibility (they come from the file, edits do not change them)
    setProp("itemsBoundingRect", m_scene.contentBounds());
    setProp("hasAnnotations", m_scene.hasContent());
    updateTextState();
    // not updated(): the view takes that to mean another page was loaded and scrolls back to the top
    Q_EMIT repaintNeeded();
}

void SceneController::startBlankPage()
{
    if (!m_bytes.isEmpty() || !m_source.valid || m_source.rmPath.isEmpty())
        return;
    m_bytes = rm::blankPage();
    reloadSceneFromBytes();
}

void SceneController::applyEdit(const QByteArray &newBytes, const QString &what, bool coalesce)
{
    if (newBytes == m_bytes)
        return;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (what != QLatin1String("meta") && !(coalesce && what == m_lastEdit && now - m_lastEditMs < 700 && !m_undo.isEmpty()))
        m_undo.append(m_bytes);
    if (m_undo.size() > 100)
        m_undo.removeFirst();
    m_redo.clear();
    m_lastEdit = what;
    m_lastEditMs = now;
    m_bytes = newBytes;
    reloadSceneFromBytes();
    setProp("undoAvailable", !m_undo.isEmpty());
    setProp("redoAvailable", false);
    m_dirty = true;
    if (!m_saveTimer) {
        m_saveTimer = new QTimer(this);
        m_saveTimer->setSingleShot(true);
        m_saveTimer->setInterval(200);
        connect(m_saveTimer, &QTimer::timeout, this, &SceneController::flushSave);
    }
    if (!m_saveTimer->isActive()) // not restarted: continuous typing still saves, and so syncs
        m_saveTimer->start();
}

void SceneController::adoptDiskChanges()
{
    if (!m_source.valid || m_source.rmPath.isEmpty())
        return;
    QFile f(m_source.rmPath);
    if (!f.open(QIODevice::ReadOnly))
        return;
    const QByteArray disk = f.readAll();
    if (disk == m_disk) {
        rm::resolveImagePaths(m_scene, pageImageDir()); // a picture may have arrived after its page
        return;
    }
    const QByteArray merged = rm::mergePage(m_disk, m_bytes, disk);
    m_disk = disk;
    m_dirty = merged != disk;
    // undoing to an earlier snapshot would also undo the other side's edits
    m_undo.clear();
    m_redo.clear();
    setProp("undoAvailable", false);
    setProp("redoAvailable", false);
    m_bytes = merged;
    reloadSceneFromBytes();
    dropMissingFromSelection();
    if (m_dirty && m_saveTimer)
        m_saveTimer->start();
}

// drop selected items that no longer exist
void SceneController::dropMissingFromSelection()
{
    QSet<CrdtId> alive;
    for (const rm::Stroke *s : strokesOf(m_selected))
        alive.insert(s->itemId);
    for (const rm::Image *i : imagesOf(&m_selected))
        alive.insert(i->itemId);
    const bool changed = alive != m_selected;
    m_selected = alive;
    if (changed)
        Q_EMIT selectionCleared();
    emitSelection(false);
}

void SceneController::flushSave()
{
    if (!m_dirty || !m_source.valid || m_source.rmPath.isEmpty())
        return;
    adoptDiskChanges(); // never write over something that arrived meanwhile
    if (!m_dirty)
        return;
    m_dirty = false;
    QSaveFile f(m_source.rmPath);
    if (!f.open(QIODevice::WriteOnly) || f.write(m_bytes) != m_bytes.size() || !f.commit()) {
        qCWarning(lcEdit) << "cannot save" << m_source.rmPath << f.errorString();
        m_dirty = true;
        return;
    }
    m_disk = m_bytes;
    qCInfo(lcEdit) << "saved" << m_source.rmPath << m_bytes.size() << "bytes";
    backend::LibraryStore::instance()->touchDocument(m_source.docId);
    render::ensureThumbnail(m_source.docId, m_source.pageIndex, true);
}

void SceneController::restoreBytes(const QByteArray &bytes)
{
    m_bytes = bytes;
    reloadSceneFromBytes();
    dropMissingFromSelection();
    m_dirty = true;
    if (m_saveTimer)
        m_saveTimer->start();
}

void SceneController::undo()
{
    if (m_undo.isEmpty())
        return;
    m_redo.append(m_bytes);
    restoreBytes(m_undo.takeLast());
    setProp("undoAvailable", !m_undo.isEmpty());
    setProp("redoAvailable", !m_redo.isEmpty());
}

void SceneController::redo()
{
    if (m_redo.isEmpty())
        return;
    m_undo.append(m_bytes);
    restoreBytes(m_redo.takeLast());
    setProp("undoAvailable", !m_undo.isEmpty());
    setProp("redoAvailable", !m_redo.isEmpty());
}

void SceneController::deleteSelectedItems(int layer)
{
    Q_UNUSED(layer)
    if (m_selected.isEmpty())
        return;
    int n = 0;
    const QByteArray out = rm::deleteItems(m_bytes, m_selected, &n);
    if (!n)
        return;
    m_selected.clear();
    applyEdit(out, QStringLiteral("delete"));
    Q_EMIT selectionCleared();
    emitSelection(false);
}

void SceneController::moveSelectedItems(int layer, const QPointF &offset)
{
    Q_UNUSED(layer)
    if (m_selected.isEmpty() || (offset.isNull()))
        return;
    const float dx = float(offset.x()), dy = float(offset.y());
    int n = 0;
    const QByteArray out = rm::transformStrokes(m_bytes, m_selected,
                                                [&](float x, float y) { return rm::PointXform{x + dx, y + dy, 1.0f}; }, &n);
    if (n)
        applyEdit(out, QStringLiteral("move"));
}

void SceneController::scaleSelectedItems(int layer, const QPointF &origin, double xScale, double yScale)
{
    Q_UNUSED(layer)
    if (m_selected.isEmpty() || !(xScale > 0 || xScale < 0) || !(yScale > 0 || yScale < 0))
        return;
    const double ox = origin.x(), oy = origin.y();
    const float ws = float(std::sqrt(std::abs(xScale * yScale)));
    int n = 0;
    const QByteArray out = rm::transformStrokes(m_bytes, m_selected, [&](float x, float y) {
        return rm::PointXform{float(ox + (x - ox) * xScale), float(oy + (y - oy) * yScale), ws};
    }, &n);
    if (n) {
        applyEdit(out, QStringLiteral("scale"));
        emitSelection(true);
    }
}

void SceneController::rotateSelectedItems(int layer, const QPointF &origin, double rotation)
{
    Q_UNUSED(layer)
    if (m_selected.isEmpty() || rotation == 0.0)
        return;
    const double a = rotation * M_PI / 180.0, c = std::cos(a), s = std::sin(a);
    const double ox = origin.x(), oy = origin.y();
    int n = 0;
    const QByteArray out = rm::transformStrokes(m_bytes, m_selected, [&](float x, float y) {
        const double px = x - ox, py = y - oy;
        return rm::PointXform{float(ox + px * c - py * s), float(oy + px * s + py * c), 1.0f};
    }, &n);
    if (n) {
        applyEdit(out, QStringLiteral("rotate"));
        emitSelection(true);
    }
}

// ---------------------------------------------------------------------------------------------
// Copy / paste of strokes. A clip is {blocks: [raw .rm item blocks], bounds: QRectF}.

QVariant SceneController::cloneSelectedItems(int layer, double scaleFactor)
{
    Q_UNUSED(layer) Q_UNUSED(scaleFactor)
    if (m_selected.isEmpty())
        return QVariant();
    const QList<QByteArray> blocks = rm::extractStrokeBlocks(m_bytes, m_selected);
    if (blocks.isEmpty())
        return QVariant();
    QVariantList list;
    for (const QByteArray &b : blocks)
        list.append(b);
    QVariantMap clip;
    clip.insert(QStringLiteral("blocks"), list);
    clip.insert(QStringLiteral("bounds"), selectionBounds());
    // the strokes' points, for handwriting conversion of the selection
    QVariantList strokes;
    std::function<void(const rm::Group &)> walk = [&](const rm::Group &g) {
        for (const rm::Item &i : g.items) {
            if (i.kind == rm::Item::GroupItem && i.group)
                walk(*i.group);
            else if (i.kind == rm::Item::StrokeItem && m_selected.contains(i.stroke.itemId)) {
                QVariantList pts;
                for (const rm::Point &p : i.stroke.points)
                    pts.append(QPointF(p.x, p.y));
                strokes.append(QVariant(pts));
            }
        }
    };
    for (const auto &layer : m_scene.layers)
        walk(*layer);
    clip.insert(QStringLiteral("points"), strokes);
    QVariantList images;
    for (const rm::Image *i : imagesOf(&m_selected)) {
        QFile f(i->path);
        if (f.open(QIODevice::ReadOnly))
            images.append(QVariantMap{{QStringLiteral("asset"), i->asset}, {QStringLiteral("file"), i->file},
                                      {QStringLiteral("data"), f.readAll()}});
    }
    clip.insert(QStringLiteral("images"), images);
    return clip;
}

QRectF SceneController::getItemBoundingRect(const QVariant &items)
{
    return items.toMap().value(QStringLiteral("bounds")).toRectF();
}

QPointF SceneController::getSelectionPastePos(const QVariant &items, const QRectF &sceneBounds, const QPointF &pos)
{
    const QRectF b = getItemBoundingRect(items);
    QPointF p = pos;
    if (sceneBounds.isValid() && b.isValid()) {
        p.setX(qBound(sceneBounds.left() + b.width() / 2, p.x(), qMax(sceneBounds.left() + b.width() / 2, sceneBounds.right() - b.width() / 2)));
        p.setY(qBound(sceneBounds.top() + b.height() / 2, p.y(), qMax(sceneBounds.top() + b.height() / 2, sceneBounds.bottom() - b.height() / 2)));
    }
    return p;
}

// position = where the centre of the pasted items goes.
void SceneController::cloneAddAndSelectItems(int layer, const QVariant &items, double scaleFactor, const QPointF &position)
{
    const QVariantMap clip = items.toMap();
    QList<QByteArray> blocks;
    for (const QVariant &v : clip.value(QStringLiteral("blocks")).toList())
        blocks.append(v.toByteArray());
    if (blocks.isEmpty())
        return;
    startBlankPage();
    if (layer < 0 || layer >= m_scene.layers.size())
        return;
    const rm::Group &g = *m_scene.layers[layer];
    const CrdtId left = lastItemOf(g);
    QByteArray base = m_bytes;
    for (const QVariant &v : clip.value(QStringLiteral("images")).toList()) {
        const QVariantMap img = v.toMap();
        const QString file = img.value(QStringLiteral("file")).toString();
        if (file.isEmpty() || !writePageImage(file, img.value(QStringLiteral("data")).toByteArray()))
            continue;
        base = rm::declareImage(base, img.value(QStringLiteral("asset")).toByteArray(), file);
    }
    QSet<CrdtId> fresh;
    QByteArray out = rm::insertStrokeBlocks(base, blocks, g.id, left, &fresh);
    if (fresh.isEmpty())
        return;
    const QRectF b = clip.value(QStringLiteral("bounds")).toRectF();
    const double s = (scaleFactor > 0 && scaleFactor < 0.999) ? scaleFactor : 1.0;
    const QPointF c = b.center();
    const double dx = position.x() - c.x(), dy = position.y() - c.y();
    int n = 0;
    out = rm::transformStrokes(out, fresh, [&](float x, float y) {
        return rm::PointXform{float(position.x() + (x - c.x()) * s), float(position.y() + (y - c.y()) * s), float(s)};
    }, &n);
    Q_UNUSED(dx) Q_UNUSED(dy)
    applyEdit(out, QStringLiteral("paste"));
    m_selected = fresh;
    emitSelection(true);
}

// ---------------------------------------------------------------------------------------------
// Images: a PNG in the page folder <doc>/<page>/, an entry in the image table and an image item.

CrdtId SceneController::lastItemOf(const rm::Group &g)
{
    CrdtId last;
    for (const rm::Item &i : g.items) {
        const CrdtId id = i.kind == rm::Item::StrokeItem ? i.stroke.itemId
            : i.kind == rm::Item::HighlightItem ? i.highlight.itemId
            : i.kind == rm::Item::ImageItem ? i.image.itemId
            : i.group ? i.group->itemId : CrdtId();
        if (!id.isNull())
            last = id;
    }
    return last;
}

QString SceneController::pageImageDir() const
{
    return m_source.rmPath.endsWith(QLatin1String(".rm")) ? m_source.rmPath.chopped(3) : QString();
}

bool SceneController::writePageImage(const QString &file, const QByteArray &data)
{
    const QString dir = pageImageDir();
    if (dir.isEmpty() || data.isEmpty() || file.contains(QLatin1Char('/')) || file.contains(QLatin1Char('\\')) || file.startsWith(QLatin1Char('.')))
        return false;
    const QString path = dir + QLatin1Char('/') + file;
    if (QFileInfo::exists(path))
        return true;
    QDir().mkpath(dir);
    QSaveFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(data) == data.size() && f.commit();
}

void SceneController::insertImageFileAsSceneItem(const QUrl &fileUrl, const QPointF &scenePosition)
{
    QImageReader reader(fileUrl.isLocalFile() ? fileUrl.toLocalFile() : fileUrl.toString());
    reader.setAutoTransform(true); // honour camera orientation
    const QImage image = reader.read();
    if (image.isNull()) {
        qCWarning(lcEdit) << "cannot read image" << fileUrl << reader.errorString();
        return;
    }
    insertImage(image, scenePosition);
}

void SceneController::insertImageAsSceneItem(const QImage &image)
{
    insertImage(image, m_source.paperRect().center());
}

void SceneController::pasteClipboardContentAsFloatingSceneImage(const QVariant &content, const QPointF &scenePosition)
{
    const QImage image = content.value<QImage>();
    if (image.isNull())
        return;
    insertImage(image, scenePosition);
    Q_EMIT imagePasted();
}

void SceneController::insertImage(const QImage &image, const QPointF &center)
{
    if (image.isNull() || !m_source.valid || pageImageDir().isEmpty())
        return;
    startBlankPage();
    if (!m_bytes.startsWith("reMarkable .lines file, version=6") || m_scene.layers.isEmpty())
        return;
    const rm::Group &g = *m_scene.layers[qBound(0, currentLayer(), int(m_scene.layers.size()) - 1)];

    // keep the stored picture and its size on the page reasonable
    QImage stored = image;
    if (stored.width() > 2808 || stored.height() > 3744)
        stored = stored.scaled(2808, 3744, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    const QRectF paper = m_source.paperRect();
    QSizeF size = stored.size();
    const QSizeF limit(paper.width() * 0.8, paper.height() * 0.8);
    if (size.width() > limit.width() || size.height() > limit.height())
        size.scale(limit, Qt::KeepAspectRatio);

    const QUuid uuid = QUuid::createUuid();
    const QString file = uuid.toString(QUuid::WithoutBraces) + QStringLiteral(".png");
    QByteArray png;
    QBuffer buffer(&png);
    buffer.open(QIODevice::WriteOnly);
    if (!stored.save(&buffer, "PNG") || !writePageImage(file, png))
        return;

    CrdtId id;
    QByteArray out = rm::declareImage(m_bytes, uuid.toRfc4122(), file);
    out = rm::insertImageItem(out, uuid.toRfc4122(), QRectF(center - QPointF(size.width() / 2, size.height() / 2), size),
                              g.id, lastItemOf(g), &id);
    if (id.isNull())
        return;
    applyEdit(out, QStringLiteral("image"));
    m_selected = {id};
    emitSelection(true);
}

// ---------------------------------------------------------------------------------------------
// Layers. Changes are written to the scene tree blocks of the page's .rm file (v6). Pages without a
// scene tree (new empty pages, v3/v5 files) keep the layer list in memory only.

namespace {
void idsInGroup(const rm::Group &g, QSet<CrdtId> &out, bool includeGroupItems, int depth = 0)
{
    if (depth > 64)
        return;
    for (const rm::Item &i : g.items) {
        if (i.kind == rm::Item::StrokeItem && !i.stroke.itemId.isNull())
            out.insert(i.stroke.itemId);
        else if (i.kind == rm::Item::HighlightItem && !i.highlight.itemId.isNull())
            out.insert(i.highlight.itemId);
        else if (i.kind == rm::Item::GroupItem && i.group) {
            if (includeGroupItems && !i.group->itemId.isNull())
                out.insert(i.group->itemId);
            idsInGroup(*i.group, out, includeGroupItems, depth + 1);
        }
    }
}
bool realLayer(const rm::Group &g) { return g.id.part2 != quint64(-1); } // the synthetic layer for stray items has no node
} // namespace

void SceneController::rebuildLayerLists()
{
    if (m_scene.layers.isEmpty() && !m_layerNames.isEmpty() && m_bytes.isEmpty())
        return; // empty page: keep the in-memory list
    QStringList names;
    QList<bool> vis;
    for (int i = 0; i < m_scene.layers.size(); ++i) {
        const QString label = m_scene.layers[i]->label;
        names.append(label.isEmpty() ? QStringLiteral("Layer %1").arg(i + 1) : label);
        vis.append(m_scene.layers[i]->visible);
    }
    if (names.isEmpty()) {
        names.append(QStringLiteral("Layer 1"));
        vis.append(true);
    }
    const bool changed = names != m_layerNames || vis != m_layerVisible;
    m_layerNames = names;
    m_layerVisible = vis;
    if (changed) {
        emitLayers();
        setProp("currentLayer", qBound(0, currentLayer(), int(m_layerNames.size() - 1)));
    }
}

void SceneController::setLayerName(int layer, const QString &name)
{
    if (layer < 0 || layer >= m_layerNames.size())
        return;
    if (layer < m_scene.layers.size() && realLayer(*m_scene.layers[layer]) && m_bytes.startsWith("reMarkable .lines file, version=6")) {
        applyEdit(rm::setNodeProps(m_bytes, m_scene.layers[layer]->id, &name, nullptr), QStringLiteral("meta"));
        return;
    }
    m_layerNames[layer] = name;
    emitLayers();
}

void SceneController::setLayerVisible(int layer, bool visible)
{
    if (layer < 0 || layer >= m_layerVisible.size())
        return;
    if (layer < m_scene.layers.size() && realLayer(*m_scene.layers[layer]) && m_bytes.startsWith("reMarkable .lines file, version=6")) {
        applyEdit(rm::setNodeProps(m_bytes, m_scene.layers[layer]->id, nullptr, &visible), QStringLiteral("meta"));
        Q_EMIT repaintNeeded();
        return;
    }
    m_layerVisible[layer] = visible;
    emitLayers();
    Q_EMIT repaintNeeded();
}

void SceneController::addLayer()
{
    startBlankPage();
    if (!m_scene.layers.isEmpty() && realLayer(*m_scene.layers.last()) && m_bytes.startsWith("reMarkable .lines file, version=6")) {
        const QString label = QStringLiteral("Layer %1").arg(m_scene.layers.size() + 1);
        applyEdit(rm::addLayerBlocks(m_bytes, m_scene.layers.last()->itemId, label), QStringLiteral("add layer"));
        setProp("currentLayer", int(m_layerNames.size() - 1));
        return;
    }
    m_layerNames.append(QStringLiteral("Layer %1").arg(m_layerNames.size() + 1));
    m_layerVisible.append(true);
    emitLayers();
    setProp("currentLayer", int(m_layerNames.size() - 1));
}

void SceneController::clearLinesInLayer(int layer)
{
    if (layer < 0 || layer >= m_scene.layers.size())
        return;
    QSet<CrdtId> ids;
    idsInGroup(*m_scene.layers[layer], ids, false);
    int n = 0;
    const QByteArray out = rm::deleteItems(m_bytes, ids, &n);
    if (n) {
        m_selected.clear();
        applyEdit(out, QStringLiteral("clear layer"));
        Q_EMIT selectionCleared();
    }
}

void SceneController::deleteLayer(int layer)
{
    if (layer < 0 || m_layerNames.size() <= 1)
        return;
    if (layer < m_scene.layers.size() && realLayer(*m_scene.layers[layer]) && !m_scene.layers[layer]->itemId.isNull()) {
        QSet<CrdtId> ids;
        idsInGroup(*m_scene.layers[layer], ids, true);
        ids.insert(m_scene.layers[layer]->itemId);
        int n = 0;
        const QByteArray out = rm::deleteItems(m_bytes, ids, &n);
        if (n) {
            m_selected.clear();
            applyEdit(out, QStringLiteral("delete layer"));
            Q_EMIT selectionCleared();
            setProp("currentLayer", qBound(0, currentLayer(), int(m_layerNames.size() - 1)));
        }
        return;
    }
    if (layer < m_layerNames.size()) {
        m_layerNames.removeAt(layer);
        m_layerVisible.removeAt(layer);
        emitLayers();
        setProp("currentLayer", std::min(currentLayer(), int(m_layerNames.size() - 1)));
    }
}

void SceneController::mergeLayerDown(int layer)
{
    if (layer <= 0 || layer >= m_scene.layers.size())
        return;
    const rm::Group &src = *m_scene.layers[layer];
    const rm::Group &dst = *m_scene.layers[layer - 1];
    if (!realLayer(src) || !realLayer(dst))
        return;
    QSet<CrdtId> strokeIds, allIds;
    idsInGroup(src, allIds, true);
    allIds.insert(src.itemId);
    for (const rm::Stroke *s : strokesOf(allIds))
        strokeIds.insert(s->itemId);
    QByteArray out = m_bytes;
    if (!strokeIds.isEmpty()) {
        CrdtId left;
        for (const rm::Item &i : dst.items) {
            if (i.kind == rm::Item::StrokeItem && !i.stroke.itemId.isNull()) left = i.stroke.itemId;
            else if (i.kind == rm::Item::HighlightItem && !i.highlight.itemId.isNull()) left = i.highlight.itemId;
        }
        out = rm::insertStrokeBlocks(out, rm::extractStrokeBlocks(m_bytes, strokeIds), dst.id, left);
    }
    out = rm::deleteItems(out, allIds);
    m_selected.clear();
    applyEdit(out, QStringLiteral("merge layer"));
    Q_EMIT selectionCleared();
    setProp("currentLayer", layer - 1);
}

void SceneController::moveLayer(int layer, int newPosition)
{
    const int n = int(m_scene.layers.size());
    if (layer < 0 || layer >= n || newPosition < 0 || newPosition >= n || layer == newPosition)
        return;
    QList<CrdtId> order;
    for (const auto &g : std::as_const(m_scene.layers)) {
        if (!realLayer(*g) || g->itemId.isNull())
            return; // synthetic layers cannot be reordered
        order.append(g->itemId);
    }
    order.move(layer, newPosition);
    applyEdit(rm::reorderGroupItems(m_bytes, order), QStringLiteral("move layer"));
    setProp("currentLayer", newPosition);
}

// ---------------------------------------------------------------------------------------------
// Selection preview

namespace {
QHash<const QObject *, SceneController *> &workerRegistry()
{
    static QHash<const QObject *, SceneController *> r;
    return r;
}
} // namespace

SceneController *SceneController::forWorker(const QObject *worker) { return workerRegistry().value(worker); }

void SceneController::setWorker(::DocumentWorker *w)
{
    if (m_worker)
        workerRegistry().remove(m_worker);
    m_worker = w;
    if (w)
        workerRegistry().insert(w, this);
}

QImage SceneController::renderSelection(const QRectF &sceneRect, double scale) const
{
    if (m_selected.isEmpty() || sceneRect.isEmpty())
        return {};
    const QSize px(qMax(1, int(std::ceil(sceneRect.width() * scale))), qMax(1, int(std::ceil(sceneRect.height() * scale))));
    QImage img(px, QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::transparent);
    QPainter p(&img);
    p.scale(scale, scale);
    p.translate(-sceneRect.topLeft());
    render::SceneOptions opts;
    opts.drawText = false;
    opts.onlyItems = m_selected;
    render::paintScene(&p, m_scene, opts);
    return img;
}

// ---------------------------------------------------------------------------------------------
// Pen drawing. The stroke being drawn lives in m_live and is painted on top of the page; on release it is
// written into the current layer as a new line item (rm::insertStroke), which is one undo step. The eraser marks
// whole strokes while it moves (they disappear at once) and deletes them on release, as one undo step.

bool SceneController::canDraw() const
{
    return m_source.valid && !m_source.rmPath.isEmpty()
        && (m_bytes.isEmpty() || m_bytes.startsWith("reMarkable .lines file, version=6"));
}

void SceneController::beginStroke(const rm::Stroke &style)
{
    m_live = style;
    m_live->points.clear();
    m_live->itemId = CrdtId{};
}

void SceneController::extendStroke(const rm::Point &point)
{
    if (!m_live)
        return;
    m_live->points.append(point);
    Q_EMIT caretChanged(); // repaint
}

void SceneController::cancelStroke()
{
    if (!m_live && m_erasing.isEmpty())
        return;
    m_live.reset();
    m_erasing.clear();
    Q_EMIT caretChanged();
}

void SceneController::finishStroke()
{
    if (!m_live)
        return;
    const rm::Stroke stroke = *m_live;
    m_live.reset();
    if (stroke.points.isEmpty() || !canDraw()) {
        Q_EMIT caretChanged();
        return;
    }
    startBlankPage();
    // the current layer; a page whose layers are all synthetic (stray items) takes the last real one
    int layer = qBound(0, currentLayer(), int(m_scene.layers.size()) - 1);
    if (layer >= 0 && !realLayer(*m_scene.layers[layer])) {
        layer = -1;
        for (int i = int(m_scene.layers.size()) - 1; i >= 0 && layer < 0; --i)
            if (realLayer(*m_scene.layers[i]))
                layer = i;
    }
    if (layer < 0) {
        qCWarning(lcEdit) << "no layer to draw into on" << m_source.rmPath;
        Q_EMIT caretChanged();
        return;
    }
    const rm::Group &g = *m_scene.layers[layer];
    CrdtId id;
    const QByteArray out = rm::insertStroke(m_bytes, stroke, g.id, lastItemOf(g), m_scene.author(), &id);
    if (id.isNull()) {
        Q_EMIT caretChanged();
        return;
    }
    applyEdit(out, QStringLiteral("draw"));
}

void SceneController::eraseAlong(const QPointF &from, const QPointF &to, double radius)
{
    if (!canDraw())
        return;
    QList<const rm::Stroke *> all;
    for (int l = 0; l < m_scene.layers.size(); ++l)
        if (m_layerVisible.value(l, true))
            collectStrokes(*m_scene.layers[l], all, nullptr, l);
    bool changed = false;
    for (const rm::Stroke *s : std::as_const(all)) {
        if (s->itemId.isNull() || m_erasing.contains(s->itemId))
            continue;
        if (rm::strokeTouches(*s, from, to, radius)) {
            m_erasing.insert(s->itemId);
            changed = true;
        }
    }
    if (changed)
        Q_EMIT caretChanged();
}

void SceneController::finishErase()
{
    if (m_erasing.isEmpty())
        return;
    const QSet<CrdtId> ids = m_erasing;
    m_erasing.clear();
    int n = 0;
    const QByteArray out = rm::deleteItems(m_bytes, ids, &n);
    if (!n) {
        Q_EMIT caretChanged();
        return;
    }
    const bool hadSelection = m_selected.intersects(ids);
    m_selected.subtract(ids);
    applyEdit(out, QStringLiteral("erase"));
    if (hadSelection) {
        Q_EMIT selectionCleared();
        emitSelection(false);
    }
}
