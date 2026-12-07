#pragma once
// DragIconImageProvider: "image://dragicon/<count>[/<width>/<height>]" draws the stack-of-pages
// icon shown while dragging documents or pages, with the item count in a badge.
#include <QQuickImageProvider>

class DragIconImageProvider : public QQuickImageProvider
{
public:
    DragIconImageProvider();
    QImage requestImage(const QString &id, QSize *size, const QSize &requestedSize) override;
};
