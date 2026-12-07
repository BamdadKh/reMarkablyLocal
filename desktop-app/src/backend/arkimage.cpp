#include "arkimage.h"

#include <QFile>
#include <QHash>
#include <QImageReader>
#include <QMutex>
#include <QPainter>
#include <QRegularExpression>
#include <QSvgRenderer>
#include <QUrl>

namespace ark::controls {

namespace {

struct SvgInfo {
    bool isSvg = false;
    QSize size;
};

QMutex g_cacheMutex;
QHash<QString, SvgInfo> g_infoCache;

QByteArray readFile(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

SvgInfo infoFor(const QString &path)
{
    QMutexLocker lock(&g_cacheMutex);
    auto it = g_infoCache.constFind(path);
    if (it != g_infoCache.cend())
        return *it;
    SvgInfo info;
    const QByteArray data = readFile(path);
    if (data.contains("<svg")) {
        info.isSvg = true;
        QSvgRenderer r(data);
        info.size = r.defaultSize();
    } else if (!data.isEmpty()) {
        QImageReader reader(path);
        info.size = reader.size();
    }
    g_infoCache.insert(path, info);
    return info;
}

QString colorToken(const QColor &c)
{
    return c.isValid() ? c.name(QColor::HexArgb).mid(1) : QStringLiteral("-");
}

QColor tokenColor(const QString &t)
{
    return t == QLatin1String("-") ? QColor() : QColor(QLatin1Char('#') + t);
}

// Icons are authored in black: black fills take the fill color, black strokes the border color.
QByteArray recolor(QByteArray svg, const QColor &border, const QColor &fill)
{
    auto apply = [&svg](const char *attr, const QColor &c) {
        if (!c.isValid())
            return;
        const QString rgb = c.name(QColor::HexRgb);
        static const QRegularExpression black(QStringLiteral(R"((?:black|#000000|#000)\b)"));
        QString s = QString::fromUtf8(svg);
        const QRegularExpression re(QStringLiteral(R"re(%1="([^"]*)")re").arg(QLatin1String(attr)));
        QString out;
        qsizetype last = 0;
        for (auto m = re.globalMatch(s); m.hasNext();) {
            const auto match = m.next();
            out += s.mid(last, match.capturedStart() - last);
            QString value = match.captured(1);
            if (black.match(value).hasMatch())
                value = rgb;
            out += QStringLiteral("%1=\"%2\"").arg(QLatin1String(attr), value);
            if (c.alphaF() < 1.0)
                out += QStringLiteral(" %1-opacity=\"%2\"").arg(QLatin1String(attr)).arg(c.alphaF());
            last = match.capturedEnd();
        }
        out += s.mid(last);
        svg = out.toUtf8();
    };
    apply("fill", fill);
    apply("stroke", border);
    return svg;
}

} // namespace

QString arkResolvePath(const QString &source)
{
    if (source.startsWith(QLatin1String("qrc:")))
        return QLatin1Char(':') + QUrl(source).path();
    if (source.startsWith(QLatin1String("file:")))
        return QUrl(source).toLocalFile();
    return source;
}

ArkImageDataProvider::ArkImageDataProvider(QObject *parent)
    : QObject(parent)
{
}

ArkImageInfo ArkImageDataProvider::resolveImageInfo(const QString &source, bool blackAndWhite,
                                                    const QColor &borderColor, const QColor &fill)
{
    ArkImageInfo info;
    if (source.isEmpty())
        return info;
    const QString path = arkResolvePath(source);
    const SvgInfo svg = infoFor(path);
    info.m_size = svg.size;
    if (!svg.isSvg) {
        info.m_source = source; // bitmaps are shown as they are
        return info;
    }
    // id: <bw>,<border>,<fill>,<path>  (path last: it may contain commas)
    info.m_source = QStringLiteral("image://ArkImageProvider/%1,%2,%3,%4")
                        .arg(blackAndWhite ? 1 : 0)
                        .arg(colorToken(borderColor), colorToken(fill),
                             QString::fromLatin1(QUrl::toPercentEncoding(path)));
    return info;
}

ArkImageProvider::ArkImageProvider()
    : QQuickImageProvider(QQuickImageProvider::Image)
{
}

QImage ArkImageProvider::requestImage(const QString &id, QSize *size, const QSize &requestedSize)
{
    const QStringList parts = id.split(QLatin1Char(','));
    if (parts.size() < 4) {
        qWarning() << "Invalid id to ArkImageProvider (comma not found):" << id;
        return {};
    }
    const bool blackAndWhite = parts.at(0) == QLatin1String("1");
    const QColor border = tokenColor(parts.at(1));
    const QColor fill = tokenColor(parts.at(2));
    const QString path = QUrl::fromPercentEncoding(parts.mid(3).join(QLatin1Char(',')).toLatin1());

    QSvgRenderer renderer(recolor(readFile(path), border, fill));
    if (!renderer.isValid())
        return {};
    QSize target = requestedSize.isValid() && !requestedSize.isEmpty() ? requestedSize : renderer.defaultSize();
    if (requestedSize.width() > 0 && requestedSize.height() <= 0)
        target = renderer.defaultSize().scaled(requestedSize.width(), INT_MAX, Qt::KeepAspectRatio);
    if (target.isEmpty())
        target = renderer.defaultSize();
    QImage img(target, QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::transparent);
    {
        QPainter p(&img);
        p.setRenderHint(QPainter::Antialiasing, !blackAndWhite);
        renderer.render(&p);
    }
    if (size)
        *size = img.size();
    return img;
}

} // namespace ark::controls
