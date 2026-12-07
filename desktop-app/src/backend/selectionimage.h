// QML SelectionImage: the strokes of the current selection, drawn inside the selection box so that they follow the
// box while it is dragged. The strokes themselves are hidden in the page view while they are selected
// (SceneOptions::hiddenItems), exactly as the original keeps them out of the tiles.
#pragma once
#include "stubs.h"
#include <QImage>
#include <QQuickPaintedItem>

class SelectionImage : public QQuickPaintedItem
{
    Q_OBJECT
    Q_PROPERTY(bool lightThemed READ lightThemed WRITE setLightThemed NOTIFY lightThemedChanged)
public:
    Q_INVOKABLE explicit SelectionImage(QObject *parent = nullptr);
    void paint(QPainter *p) override;
    bool lightThemed() const { return m_light; }
    void setLightThemed(bool v) { if (m_light != v) { m_light = v; Q_EMIT lightThemedChanged(); } }
    Q_INVOKABLE void updateImage(::DocumentWorker *worker, int page, int layer, const QRectF &sceneRect, const QTransform &previewTransform);
Q_SIGNALS:
    void lightThemedChanged();
private:
    QImage m_image;
    bool m_light = false;
};
