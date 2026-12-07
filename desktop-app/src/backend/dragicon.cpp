#include "dragicon.h"

#include <QPainter>
#include <QPainterPath>

DragIconImageProvider::DragIconImageProvider()
    : QQuickImageProvider(QQuickImageProvider::Image)
{
}

QImage DragIconImageProvider::requestImage(const QString &id, QSize *size, const QSize &requestedSize)
{
    const QStringList parts = id.split(QLatin1Char('/'));
    const int count = qMax(1, parts.value(0).toInt());
    QSize page(parts.value(1).toInt(), parts.value(2).toInt());
    if (page.isEmpty())
        page = QSize(108, 144);
    if (requestedSize.isValid() && !requestedSize.isEmpty())
        page = requestedSize;

    const int stack = count > 1 ? 8 : 0;
    const int badge = 36;
    QImage img(page.width() + stack + badge / 2, page.height() + stack + badge / 2, QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::transparent);
    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing);
    const QColor paper(0xfa, 0xfa, 0xf7), edge(0x22, 0x22, 0x22);
    if (count > 1) {
        p.setPen(QPen(edge, 1));
        p.setBrush(paper);
        p.drawRect(QRectF(stack + 0.5, 0.5 + badge / 2, page.width() - 1, page.height() - 1));
    }
    p.setPen(QPen(edge, 1));
    p.setBrush(paper);
    p.drawRect(QRectF(0.5, stack + 0.5 + badge / 2, page.width() - 1, page.height() - 1));
    if (count > 1) {
        const QRectF b(img.width() - badge, 0, badge, badge);
        p.setPen(Qt::NoPen);
        p.setBrush(edge);
        p.drawEllipse(b);
        p.setPen(Qt::white);
        QFont f = p.font();
        f.setPixelSize(badge / 2);
        f.setBold(true);
        p.setFont(f);
        p.drawText(b, Qt::AlignCenter, QString::number(count));
    }
    p.end();
    if (size)
        *size = img.size();
    return img;
}
