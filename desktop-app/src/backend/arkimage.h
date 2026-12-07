#pragma once
// ark::controls::ArkImageDataProvider + ArkImageProvider: the icon pipeline of the ark UI library.
// Icon.qml asks resolveImageInfo() for an image URL and natural size; the URL points at the
// "ArkImageProvider" image provider, which renders the SVG recolored with the requested colors
// (icons are drawn in black and recolored at runtime).
#include "stubs.h"

#include <QQuickImageProvider>

namespace ark::controls {

class ArkImageDataProvider : public QObject
{
    Q_OBJECT
public:
    Q_INVOKABLE explicit ArkImageDataProvider(QObject *parent = nullptr);

    Q_INVOKABLE ::ark::controls::ArkImageInfo resolveImageInfo(const QString &source, bool blackAndWhite,
                                                               const QColor &borderColor, const QColor &fill);
};

class ArkImageProvider : public QQuickImageProvider
{
public:
    ArkImageProvider();
    QImage requestImage(const QString &id, QSize *size, const QSize &requestedSize) override;
};

// Shared with the provider: normalizes "qrc:/x", ":/x" and plain paths to a QFile path.
QString arkResolvePath(const QString &source);

} // namespace ark::controls
