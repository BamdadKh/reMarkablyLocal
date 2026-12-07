#include "documentcover.h"
#include <QPainter>
#include <QPainterPath>

DocumentCover::DocumentCover(QQuickItem *parent) : QQuickPaintedItem(parent)
{
    setAntialiasing(true);
}

void DocumentCover::paint(QPainter *p)
{
    p->setRenderHint(QPainter::Antialiasing, true);
    const double bw = m_borderWidth;
    const QRectF r = QRectF(0, 0, width(), height()).adjusted(bw / 2, bw / 2, -bw / 2, -bw / 2);
    if (r.width() <= 0 || r.height() <= 0)
        return;
    const double d = m_decoScale;
    const double rad = 4 * d;       // corner radius
    const double fold = 24 * d;     // folded corner of a PDF

    QPainterPath path;
    switch (m_type) {
    case DocumentType::Pdf:
        path.moveTo(r.left() + rad, r.top());
        path.lineTo(r.right() - fold, r.top());
        path.lineTo(r.right(), r.top() + fold);
        path.lineTo(r.right(), r.bottom() - rad);
        path.quadTo(r.right(), r.bottom(), r.right() - rad, r.bottom());
        path.lineTo(r.left() + rad, r.bottom());
        path.quadTo(r.left(), r.bottom(), r.left(), r.bottom() - rad);
        path.lineTo(r.left(), r.top() + rad);
        path.quadTo(r.left(), r.top(), r.left() + rad, r.top());
        break;
    case DocumentType::Notebook:
        path.addRoundedRect(r, rad, rad);
        break;
    case DocumentType::Ebook:
        path.addRoundedRect(r, rad * 2, rad * 2);
        break;
    default:
        path.addRect(r);
        break;
    }

    if (m_fill == FillMode::Filled) {
        p->fillPath(path, Qt::black); // used as an alpha mask only
        return;
    }
    if (m_background.alpha() > 0)
        p->fillPath(path, m_background);
    if (bw > 0 && m_borderColor.alpha() > 0) {
        p->setPen(QPen(m_borderColor, bw, Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin));
        p->setBrush(Qt::NoBrush);
        p->drawPath(path);
    }
    p->setPen(QPen(m_color, qMax(1.0, bw), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    if (m_type == DocumentType::Pdf) {
        QPainterPath f;
        f.moveTo(r.right() - fold, r.top());
        f.lineTo(r.right() - fold, r.top() + fold);
        f.lineTo(r.right(), r.top() + fold);
        p->drawPath(f);
    } else if (m_type == DocumentType::Notebook) {
        const double x = r.left() + 14 * d;
        p->drawLine(QPointF(x, r.top() + 1), QPointF(x, r.bottom() - 1));
    } else if (m_type == DocumentType::Ebook) {
        const double x = r.left() + 10 * d;
        p->drawLine(QPointF(x, r.top() + 1), QPointF(x, r.bottom() - 1));
    }
}
