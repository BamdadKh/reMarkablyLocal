#include "selectionimage.h"
#include "sceneview.h"

#include <QPainter>

SelectionImage::SelectionImage(QObject *parent) : QQuickPaintedItem(qobject_cast<QQuickItem *>(parent)) {}

void SelectionImage::paint(QPainter *p)
{
    if (m_image.isNull())
        return;
    p->setRenderHint(QPainter::SmoothPixmapTransform, true);
    p->drawImage(QRectF(0, 0, width(), height()), m_image);
}

void SelectionImage::updateImage(::DocumentWorker *worker, int page, int layer, const QRectF &sceneRect, const QTransform &previewTransform)
{
    Q_UNUSED(page) Q_UNUSED(layer) Q_UNUSED(previewTransform)
    SceneController *c = SceneController::forWorker(worker);
    m_image = c ? c->renderSelection(sceneRect, 1.0) : QImage();
    update();
}
