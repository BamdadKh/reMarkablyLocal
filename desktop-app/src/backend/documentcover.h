// DocumentCover: the outline of a document thumbnail (notebook / PDF / ebook shape), used both as the
// border drawn over a thumbnail and (fillMode Filled) as the opacity mask that clips it.
#pragma once
#include <QQuickPaintedItem>
#include <QColor>

class DocumentCover : public QQuickPaintedItem
{
    Q_OBJECT
    Q_PROPERTY(DocumentType documentType READ documentType WRITE setDocumentType NOTIFY propertyChanged)
    Q_PROPERTY(double borderWidth READ borderWidth WRITE setBorderWidth NOTIFY propertyChanged)
    Q_PROPERTY(double decorationScale READ decorationScale WRITE setDecorationScale NOTIFY propertyChanged)
    Q_PROPERTY(QColor color READ color WRITE setColor NOTIFY propertyChanged)
    Q_PROPERTY(QColor backgroundColor READ backgroundColor WRITE setBackgroundColor NOTIFY propertyChanged)
    Q_PROPERTY(QColor borderColor READ borderColor WRITE setBorderColor NOTIFY propertyChanged)
    Q_PROPERTY(FillMode fillMode READ fillMode WRITE setFillMode NOTIFY propertyChanged)
    Q_PROPERTY(bool smooth READ smooth WRITE setSmooth NOTIFY propertyChanged)
    Q_PROPERTY(bool cached READ cached WRITE setCached NOTIFY propertyChanged)

public:
    enum class DocumentType { Undefined = 0, Notebook = 1, Pdf = 2, Ebook = 3 };
    Q_ENUM(DocumentType)
    enum class FillMode { Transparent = 0, Filled = 1 };
    Q_ENUM(FillMode)

    explicit DocumentCover(QQuickItem *parent = nullptr);
    void paint(QPainter *painter) override;

    DocumentType documentType() const { return m_type; }
    void setDocumentType(DocumentType v) { set(m_type, v); }
    double borderWidth() const { return m_borderWidth; }
    void setBorderWidth(double v) { set(m_borderWidth, v); }
    double decorationScale() const { return m_decoScale; }
    void setDecorationScale(double v) { set(m_decoScale, v); }
    QColor color() const { return m_color; }
    void setColor(const QColor &v) { set(m_color, v); }
    QColor backgroundColor() const { return m_background; }
    void setBackgroundColor(const QColor &v) { set(m_background, v); }
    QColor borderColor() const { return m_borderColor; }
    void setBorderColor(const QColor &v) { set(m_borderColor, v); }
    FillMode fillMode() const { return m_fill; }
    void setFillMode(FillMode v) { set(m_fill, v); }
    bool smooth() const { return m_smooth; }
    void setSmooth(bool v) { set(m_smooth, v); }
    bool cached() const { return m_cached; }
    void setCached(bool v) { set(m_cached, v); }

Q_SIGNALS:
    void propertyChanged();

private:
    template<class T> void set(T &member, const T &v)
    {
        if (member == v)
            return;
        member = v;
        update();
        Q_EMIT propertyChanged();
    }
    DocumentType m_type = DocumentType::Undefined;
    double m_borderWidth = 0;
    double m_decoScale = 1;
    QColor m_color = Qt::black;
    QColor m_background = Qt::transparent;
    QColor m_borderColor = Qt::transparent;
    FillMode m_fill = FillMode::Transparent;
    bool m_smooth = true;
    bool m_cached = true;
};
