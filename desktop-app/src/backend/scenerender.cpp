#include "scenerender.h"
#include "librarystore.h"

#include <QCache>
#include <QMutex>
#include <QDir>
#include <QDomDocument>
#include <QFile>
#include <QFileInfo>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QJSEngine>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QPainter>
#include <QPainterPath>
#include <QPdfDocument>
#include <QPdfDocumentRenderOptions>
#include <QPdfSelection>
#include <QPdfLinkModel>
#include <QRegularExpression>
#include <QAbstractTextDocumentLayout>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextLayout>
#include <QThread>
#include <QUrl>
#include <private/qzipreader_p.h>

#include <cmath>
#include <functional>

Q_LOGGING_CATEGORY(lcRender, "rm.render")

namespace render {

using backend::LibraryStore;

// ---------------------------------------------------------------------------------------------
// page lookup

namespace {

QJsonObject pageObject(const QJsonObject &content, const QString &pageId)
{
    for (const QJsonValue &v : content.value(QLatin1String("cPages")).toObject().value(QLatin1String("pages")).toArray()) {
        const QJsonObject p = v.toObject();
        if (p.value(QLatin1String("id")).toString() == pageId)
            return p;
    }
    return {};
}

int legacyRedirect(const QJsonObject &content, int pageIndex, bool imported)
{
    const QJsonArray map = content.value(QLatin1String("redirectionPageMap")).toArray();
    if (!map.isEmpty())
        return pageIndex < map.size() ? map.at(pageIndex).toInt(-1) : -1;
    return imported ? pageIndex : -1;
}

} // namespace

PageSource resolvePageId(const QString &docId, const QString &pageId)
{
    const backend::EntryData *e = LibraryStore::instance()->entry(docId);
    if (!e)
        return {};
    return resolvePage(docId, e->pageIds.indexOf(pageId));
}

PageSource resolvePage(const QString &docId, int pageIndex)
{
    LibraryStore *store = LibraryStore::instance();
    const backend::EntryData *e = store->entry(docId);
    if (!e)
        return {};
    return resolveEntry(*e, [store, docId](const QString &suffix) { return store->filePath(docId, suffix); }, pageIndex);
}

PageSource resolveEntry(const backend::EntryData &entry, const std::function<QString(const QString &)> &fileFor,
                        int pageIndex)
{
    PageSource s;
    const backend::EntryData *e = &entry;
    if (e->isCollection)
        return s;
    s.docId = e->id;
    s.fileType = e->fileType;
    const bool imported = e->fileType == QLatin1String("pdf") || e->fileType == QLatin1String("epub");
    if (e->fileType == QLatin1String("pdf"))
        s.pdfPath = fileFor(QStringLiteral(".pdf"));
    else if (e->fileType == QLatin1String("epub"))
        s.epubPath = fileFor(QStringLiteral(".epub"));

    if (pageIndex >= 0 && pageIndex < e->pageIds.size()) {
        s.pageIndex = pageIndex;
        s.pageId = e->pageIds.at(pageIndex);
        const QJsonObject p = pageObject(e->content, s.pageId);
        if (!p.isEmpty()) {
            s.templateName = p.value(QLatin1String("template")).toObject().value(QLatin1String("value")).toString();
            const QJsonObject redir = p.value(QLatin1String("redir")).toObject();
            s.sourcePage = redir.isEmpty() ? -1 : redir.value(QLatin1String("value")).toInt(-1);
        } else {
            s.sourcePage = legacyRedirect(e->content, pageIndex, imported);
            const QString pagedata = fileFor(QStringLiteral(".pagedata"));
            QFile f(pagedata);
            if (f.open(QIODevice::ReadOnly)) {
                const QList<QByteArray> lines = f.readAll().split('\n');
                if (pageIndex < lines.size())
                    s.templateName = QString::fromUtf8(lines.at(pageIndex)).trimmed();
            }
        }
        s.rmPath = fileFor(QLatin1Char('/') + s.pageId + QStringLiteral(".rm"));
    } else if (imported && e->pageIds.isEmpty() && pageIndex >= 0) {
        // freshly imported document without a page map yet: identity mapping
        s.pageIndex = pageIndex;
        s.sourcePage = pageIndex;
    } else {
        return s;
    }
    if (!imported)
        s.sourcePage = -1;
    if (s.templateName.isEmpty())
        s.templateName = QStringLiteral("Blank");

    s.paperSize = QSizeF(kPaperWidth, kPaperHeight);
    if (!s.pdfPath.isEmpty() && s.sourcePage >= 0) {
        const QSizeF pt = PdfCache::instance().pagePointSize(s.pdfPath, s.sourcePage);
        if (pt.isValid() && !pt.isEmpty())
            s.paperSize = pt * kPdfScale;
    } else if (s.isNotePage() && templateIsLandscape(s.templateName)) {
        s.paperSize = QSizeF(kPaperWidth, kPaperHeight); // landscape templates are drawn rotated on portrait paper
    }
    s.valid = true;
    return s;
}

// ---------------------------------------------------------------------------------------------
// PDF

PdfCache &PdfCache::instance()
{
    static PdfCache c;
    return c;
}

QPdfDocument *PdfCache::doc(const QString &path)
{
    auto it = m_docs.find(path);
    if (it != m_docs.end())
        return *it;
    auto *d = new QPdfDocument();
    d->moveToThread(QCoreApplication::instance()->thread());
    d->load(path);
    if (d->status() != QPdfDocument::Status::Ready)
        qCWarning(lcRender) << "cannot load pdf" << path << int(d->error());
    m_docs.insert(path, d);
    return d;
}

int PdfCache::pageCount(const QString &path)
{
    QMutexLocker l(&m_mutex);
    return doc(path)->pageCount();
}

QSizeF PdfCache::pagePointSize(const QString &path, int page)
{
    QMutexLocker l(&m_mutex);
    QPdfDocument *d = doc(path);
    if (page < 0 || page >= d->pageCount())
        return {};
    return d->pagePointSize(page);
}

QImage PdfCache::render(const QString &path, int page, const QSize &pixels)
{
    QMutexLocker l(&m_mutex);
    QPdfDocument *d = doc(path);
    if (page < 0 || page >= d->pageCount() || pixels.isEmpty())
        return {};
    QPdfDocumentRenderOptions opts;
    opts.setRenderFlags(QPdfDocumentRenderOptions::RenderFlag::Annotations);
    return d->render(page, pixels, opts);
}

QImage PdfCache::renderRegion(const QString &path, int page, const QSize &fullSize, const QRect &clip)
{
    QMutexLocker l(&m_mutex);
    QPdfDocument *d = doc(path);
    if (page < 0 || page >= d->pageCount() || fullSize.isEmpty() || clip.isEmpty())
        return {};
    QPdfDocumentRenderOptions opts;
    opts.setRenderFlags(QPdfDocumentRenderOptions::RenderFlag::Annotations);
    opts.setScaledSize(fullSize);
    opts.setScaledClipRect(clip);
    return d->render(page, clip.size(), opts);
}

namespace {
void fromSelection(const QPdfSelection &sel, QList<QRectF> &rects, QString &text, int &startIndex, int &endIndex)
{
    rects.clear();
    for (const QPolygonF &poly : sel.bounds())
        rects.append(poly.boundingRect());
    text = sel.text();
    startIndex = sel.startIndex();
    endIndex = sel.endIndex();
}
} // namespace

bool PdfCache::selection(const QString &path, int page, const QPointF &start, const QPointF &end, QList<QRectF> &rects,
                         QString &text, int &startIndex, int &endIndex)
{
    QMutexLocker l(&m_mutex);
    QPdfDocument *d = doc(path);
    if (page < 0 || page >= d->pageCount())
        return false;
    const QPdfSelection sel = d->getSelection(page, start, end);
    fromSelection(sel, rects, text, startIndex, endIndex);
    return sel.isValid();
}

bool PdfCache::wordAt(const QString &path, int page, const QPointF &pt, QList<QRectF> &rects, QString &text,
                      int &startIndex, int &endIndex)
{
    QMutexLocker l(&m_mutex);
    QPdfDocument *d = doc(path);
    if (page < 0 || page >= d->pageCount())
        return false;
    // find the character under the point, then grow to word boundaries
    const QPdfSelection all = d->getAllText(page);
    const QString full = all.text();
    QPdfSelection hit = d->getSelection(page, pt, pt + QPointF(0.5, 0.5));
    if (!hit.isValid() || full.isEmpty())
        return false;
    int s = hit.startIndex(), e = std::max(hit.endIndex(), s + 1);
    while (s > 0 && full.at(s - 1).isLetterOrNumber()) --s;
    while (e < full.size() && full.at(e).isLetterOrNumber()) ++e;
    const QPdfSelection sel = d->getSelectionAtIndex(page, s, e - s);
    fromSelection(sel, rects, text, startIndex, endIndex);
    return sel.isValid();
}

bool PdfCache::linkAt(const QString &path, int page, const QPointF &pt, QRectF &rect, QString &url, int &destPage, int &index)
{
    QMutexLocker l(&m_mutex);
    QPdfDocument *d = doc(path);
    if (page < 0 || page >= d->pageCount())
        return false;
    QPdfLinkModel model;
    model.setDocument(d);
    model.setPage(page);
    for (int row = 0; row < model.rowCount(QModelIndex()); ++row) {
        const QModelIndex mi = model.index(row, 0);
        const QRectF r = model.data(mi, int(QPdfLinkModel::Role::Rectangle)).toRectF();
        if (!r.contains(pt))
            continue;
        const QUrl u = model.data(mi, int(QPdfLinkModel::Role::Url)).toUrl();
        const int pg = model.data(mi, int(QPdfLinkModel::Role::Page)).toInt();
        if (u.isEmpty() && pg < 0)
            continue;
        rect = r;
        url = u.toString();
        destPage = u.isEmpty() ? pg : -1;
        index = row;
        return true;
    }
    return false;
}

QString PdfCache::pageText(const QString &path, int page)
{
    QMutexLocker l(&m_mutex);
    QPdfDocument *d = doc(path);
    if (page < 0 || page >= d->pageCount())
        return {};
    return d->getAllText(page).text();
}

QList<QList<QRectF>> PdfCache::find(const QString &path, int page, const QString &term)
{
    QMutexLocker l(&m_mutex);
    QList<QList<QRectF>> out;
    QPdfDocument *d = doc(path);
    if (page < 0 || page >= d->pageCount() || term.isEmpty())
        return out;
    const QString text = d->getAllText(page).text();
    for (qsizetype i = text.indexOf(term, 0, Qt::CaseInsensitive); i >= 0;
         i = text.indexOf(term, i + term.size(), Qt::CaseInsensitive)) {
        QList<QRectF> rects;
        for (const QPolygonF &poly : d->getSelectionAtIndex(page, int(i), int(term.size())).bounds())
            rects.append(poly.boundingRect());
        if (!rects.isEmpty())
            out.append(rects);
    }
    return out;
}

bool PdfCache::locked(const QString &path)
{
    QMutexLocker l(&m_mutex);
    return doc(path)->error() == QPdfDocument::Error::IncorrectPassword;
}

bool PdfCache::unlock(const QString &path, const QString &password)
{
    QMutexLocker l(&m_mutex);
    QPdfDocument *d = doc(path);
    if (d->status() == QPdfDocument::Status::Ready)
        return true;
    d->close();
    d->setPassword(password);
    d->load(path);
    return d->status() == QPdfDocument::Status::Ready;
}

void PdfCache::forget(const QString &path)
{
    QMutexLocker l(&m_mutex);
    delete m_docs.take(path); // at once: the file may be rewritten next
}

// ---------------------------------------------------------------------------------------------
// EPUB

struct EpubCache::Book {
    QSizeF paper;
    std::unique_ptr<QTextDocument> doc;
    QRectF content;
    int pages = 0;
};

EpubCache &EpubCache::instance()
{
    static EpubCache c;
    return c;
}

namespace {
QString resolveRelative(const QString &base, const QString &rel)
{
    const QString dir = QFileInfo(base).path();
    const QString joined = (dir == QLatin1String(".") || dir.isEmpty()) ? rel : dir + QLatin1Char('/') + rel;
    return QDir::cleanPath(QUrl::fromPercentEncoding(joined.toUtf8()));
}
} // namespace

EpubCache::Book *EpubCache::book(const QString &path, const QSizeF &paper)
{
    auto it = m_books.find(path);
    if (it != m_books.end() && (*it)->paper == paper)
        return it->get();

    auto b = std::make_shared<Book>();
    b->paper = paper;
    const double margin = 100;
    b->content = QRectF(margin, margin, paper.width() - 2 * margin, paper.height() - 2 * margin);
    b->doc = std::make_unique<QTextDocument>();
    b->doc->moveToThread(QCoreApplication::instance()->thread());

    QZipReader zip(path);
    // some zip tools on Windows store entry names with backslashes
    auto fileData = [&](const QString &name) {
        QByteArray d = zip.fileData(name);
        if (d.isEmpty())
            d = zip.fileData(QString(name).replace(QLatin1Char(0x2f), QLatin1Char(0x5c)));
        return d;
    };
    QDomDocument container;
    container.setContent(fileData(QStringLiteral("META-INF/container.xml")));
    const QString opfPath = container.documentElement().elementsByTagName(QStringLiteral("rootfile"))
                                .item(0).toElement().attribute(QStringLiteral("full-path"));
    QDomDocument opf;
    opf.setContent(fileData(opfPath));
    QHash<QString, QString> manifest; // id -> href
    QHash<QString, QString> mediaTypes;
    const QDomNodeList items = opf.elementsByTagName(QStringLiteral("item"));
    for (int i = 0; i < items.size(); ++i) {
        const QDomElement el = items.item(i).toElement();
        const QString href = resolveRelative(opfPath, el.attribute(QStringLiteral("href")));
        manifest.insert(el.attribute(QStringLiteral("id")), href);
        mediaTypes.insert(href, el.attribute(QStringLiteral("media-type")));
    }
    QFont font(QStringLiteral("reMarkable Serif Small"));
    font.setPixelSize(32);
    b->doc->setDefaultFont(font);
    b->doc->setDocumentMargin(0);
    b->doc->setDefaultStyleSheet(QStringLiteral("p { margin-top: 0; margin-bottom: 16px; line-height: 130%; } "
                                                "img { max-width: 100%; }"));
    for (auto mit = mediaTypes.cbegin(); mit != mediaTypes.cend(); ++mit) {
        if (mit.value().startsWith(QLatin1String("image/"))) {
            QImage img;
            img.loadFromData(fileData(mit.key()));
            if (!img.isNull()) {
                if (img.width() > b->content.width())
                    img = img.scaledToWidth(int(b->content.width()), Qt::SmoothTransformation);
                b->doc->addResource(QTextDocument::ImageResource, QUrl(mit.key()), img);
            }
        }
    }
    QString html;
    const QDomNodeList spine = opf.elementsByTagName(QStringLiteral("itemref"));
    static const QRegularExpression bodyRe(QStringLiteral("<body[^>]*>(.*)</body>"),
                                           QRegularExpression::DotMatchesEverythingOption | QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression srcRe(QStringLiteral("(src|xlink:href)=\"([^\"]+)\""));
    for (int i = 0; i < spine.size(); ++i) {
        const QString href = manifest.value(spine.item(i).toElement().attribute(QStringLiteral("idref")));
        QString chapter = QString::fromUtf8(fileData(href));
        const auto m = bodyRe.match(chapter);
        if (m.hasMatch())
            chapter = m.captured(1);
        // make image references absolute within the archive
        QString fixed;
        qsizetype last = 0;
        auto mi = srcRe.globalMatch(chapter);
        while (mi.hasNext()) {
            const auto mm = mi.next();
            fixed += chapter.mid(last, mm.capturedStart(2) - last);
            fixed += resolveRelative(href, mm.captured(2));
            last = mm.capturedEnd(2);
        }
        fixed += chapter.mid(last);
        if (i > 0)
            html += QStringLiteral("<p style=\"page-break-before: always\"></p>");
        html += fixed;
    }
    qCDebug(lcRender) << "epub" << path << "opf" << opfPath << "spine" << spine.size() << "html" << html.size();
    b->doc->setHtml(html);
    b->doc->setPageSize(b->content.size());
    b->pages = std::max(1, b->doc->pageCount());
    m_books.insert(path, b);
    return b.get();
}

int EpubCache::pageCount(const QString &path, const QSizeF &paper)
{
    QMutexLocker l(&m_mutex);
    return book(path, paper)->pages;
}

void EpubCache::paintPage(QPainter *p, const QString &path, int page, const QRectF &paperRect)
{
    QMutexLocker l(&m_mutex);
    Book *b = book(path, paperRect.size());
    if (page < 0 || page >= b->pages)
        return;
    p->save();
    p->translate(paperRect.topLeft() + b->content.topLeft());
    const QRectF clip(0, page * b->content.height(), b->content.width(), b->content.height());
    p->translate(0, -clip.top());
    b->doc->drawContents(p, clip);
    p->restore();
}

QList<QList<QRectF>> EpubCache::find(const QString &path, const QRectF &paperRect, int page, const QString &term)
{
    QMutexLocker l(&m_mutex);
    QList<QList<QRectF>> out;
    Book *b = book(path, paperRect.size());
    if (page < 0 || page >= b->pages || term.isEmpty())
        return out;
    const double top = page * b->content.height(), bottom = top + b->content.height();
    const QPointF origin = paperRect.topLeft() + b->content.topLeft() - QPointF(0, top);
    for (QTextCursor c = b->doc->find(term); !c.isNull(); c = b->doc->find(term, c)) {
        const QTextBlock block = b->doc->findBlock(c.selectionStart());
        const QTextLayout *layout = block.layout();
        const QPointF blockPos = b->doc->documentLayout()->blockBoundingRect(block).topLeft();
        const int from = c.selectionStart() - block.position(), to = c.selectionEnd() - block.position();
        QList<QRectF> rects;
        for (int li = 0; li < layout->lineCount(); ++li) {
            const QTextLine line = layout->lineAt(li);
            const int s = std::max(from, line.textStart()), e = std::min(to, line.textStart() + line.textLength());
            if (s >= e)
                continue;
            const double x1 = line.cursorToX(s), x2 = line.cursorToX(e);
            const double y = blockPos.y() + line.y();
            if (y + line.height() / 2 >= top && y + line.height() / 2 < bottom)
                rects.append(QRectF(origin + QPointF(blockPos.x() + x1, y), QSizeF(x2 - x1, line.height())));
        }
        if (!rects.isEmpty())
            out.append(rects);
    }
    return out;
}

// ---------------------------------------------------------------------------------------------
// templates

namespace {

struct Template {
    bool valid = false;
    bool landscape = false;
    QJsonArray constants;
    QJsonArray items;
};

const Template &loadTemplate(const QString &name)
{
    static QHash<QString, Template> cache;
    static QMutex mutex;
    QMutexLocker l(&mutex);
    auto it = cache.find(name);
    if (it != cache.end())
        return *it;
    Template t;
    QFile f(QStringLiteral(":/templates/%1.template").arg(name));
    if (f.open(QIODevice::ReadOnly)) {
        const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
        t.valid = !o.isEmpty();
        t.landscape = o.value(QLatin1String("orientation")).toString() == QLatin1String("landscape");
        t.constants = o.value(QLatin1String("constants")).toArray();
        t.items = o.value(QLatin1String("items")).toArray();
    }
    return *cache.insert(name, t);
}

// Default template ink, matched against the official thumbnails (lines are light grey).
const QColor kTemplateInk(220, 220, 220);

class TemplatePainter
{
public:
    TemplatePainter(QPainter *p, double w, double h, const QRectF &area) : m_p(p), m_area(area)
    {
        m_engine.globalObject().setProperty(QStringLiteral("templateWidth"), w);
        m_engine.globalObject().setProperty(QStringLiteral("templateHeight"), h);
        m_engine.globalObject().setProperty(QStringLiteral("paperOriginX"), w / 2);
        m_engine.globalObject().setProperty(QStringLiteral("paperOriginY"), 0);
    }

    void defineConstants(const QJsonArray &constants)
    {
        for (const QJsonValue &c : constants) {
            const QJsonObject o = c.toObject();
            for (auto it = o.begin(); it != o.end(); ++it)
                m_engine.globalObject().setProperty(it.key(), eval(it.value()));
        }
    }

    double eval(const QJsonValue &v)
    {
        if (v.isDouble())
            return v.toDouble();
        if (v.isBool())
            return v.toBool() ? 1 : 0;
        if (v.isString()) {
            const QString expr = v.toString();
            auto it = m_exprCache.constFind(expr + m_scopeKey);
            if (it != m_exprCache.cend())
                return *it;
            const QJSValue r = m_engine.evaluate(expr);
            const double d = r.isError() ? 0 : r.toNumber();
            m_exprCache.insert(expr + m_scopeKey, d);
            return d;
        }
        return 0;
    }

    void setParent(double w, double h)
    {
        m_engine.globalObject().setProperty(QStringLiteral("parentWidth"), w);
        m_engine.globalObject().setProperty(QStringLiteral("parentHeight"), h);
        m_scopeKey = QStringLiteral("|%1x%2").arg(w).arg(h);
    }

    void paintItems(const QJsonArray &items, double pw, double ph)
    {
        for (const QJsonValue &v : items)
            paintItem(v.toObject(), pw, ph);
    }

    void paintItem(const QJsonObject &it, double pw, double ph)
    {
        setParent(pw, ph);
        const QString type = it.value(QLatin1String("type")).toString();
        if (type == QLatin1String("group")) {
            const QJsonObject bb = it.value(QLatin1String("boundingBox")).toObject();
            const double x = eval(bb.value(QLatin1String("x")));
            const double y = eval(bb.value(QLatin1String("y")));
            const double w = eval(bb.value(QLatin1String("width")));
            const double h = eval(bb.value(QLatin1String("height")));
            const QJsonObject rep = it.value(QLatin1String("repeat")).toObject();
            auto range = [&](const QJsonValue &spec, double origin, double step, double lo, double hi, int &first, int &last) {
                first = 0; last = 0;
                if (spec.isUndefined() || step <= 0)
                    return;
                if (spec.isDouble() || (spec.isString() && spec.toString() != QLatin1String("infinite")
                                        && spec.toString() != QLatin1String("down") && spec.toString() != QLatin1String("up")
                                        && spec.toString() != QLatin1String("right") && spec.toString() != QLatin1String("left"))) {
                    last = std::max(0, int(eval(spec)) - 1);
                    return;
                }
                const QString s = spec.toString();
                const int before = int(std::ceil((origin - lo) / step));
                const int after = int(std::ceil((hi - origin) / step));
                if (s == QLatin1String("infinite")) { first = -before; last = after; }
                else if (s == QLatin1String("down") || s == QLatin1String("right")) { first = 0; last = after; }
                else { first = -before; last = 0; }
                first = std::max(first, -2000);
                last = std::min(last, 2000);
            };
            int r0, r1, c0, c1;
            range(rep.value(QLatin1String("rows")), y, h, m_area.top(), m_area.bottom(), r0, r1);
            range(rep.value(QLatin1String("columns")), x, w, m_area.left(), m_area.right(), c0, c1);
            const QJsonArray children = it.value(QLatin1String("children")).toArray();
            for (int r = r0; r <= r1; ++r) {
                for (int c = c0; c <= c1; ++c) {
                    const QRectF cell(x + c * w, y + r * h, w, h);
                    if (!cell.adjusted(-2, -2, 2, 2).intersects(m_area) && !(w <= 0 || h <= 0))
                        continue;
                    m_p->save();
                    m_p->translate(cell.topLeft());
                    const QRectF saveArea = m_area;
                    m_area.translate(-cell.topLeft());
                    paintItems(children, w, h);
                    m_area = saveArea;
                    m_p->restore();
                }
            }
        } else if (type == QLatin1String("path")) {
            const QJsonArray data = it.value(QLatin1String("data")).toArray();
            QPainterPath path;
            QVector<double> args;
            QString op;
            auto flush = [&]() {
                if (op == QLatin1String("M") && args.size() >= 2) path.moveTo(args[0], args[1]);
                else if (op == QLatin1String("L") && args.size() >= 2) path.lineTo(args[0], args[1]);
                else if (op == QLatin1String("C") && args.size() >= 6) path.cubicTo(args[0], args[1], args[2], args[3], args[4], args[5]);
                else if (op == QLatin1String("Z")) path.closeSubpath();
                args.clear();
            };
            for (const QJsonValue &d : data) {
                if (d.isString() && d.toString().size() == 1 && d.toString().at(0).isLetter()) {
                    flush();
                    op = d.toString();
                    if (op == QLatin1String("Z")) flush();
                } else {
                    args.append(eval(d));
                }
            }
            flush();
            const double sw = it.contains(QLatin1String("strokeWidth")) ? eval(it.value(QLatin1String("strokeWidth"))) : 1.0;
            QColor stroke = it.contains(QLatin1String("strokeColor")) ? QColor(it.value(QLatin1String("strokeColor")).toString())
                                                                       : kTemplateInk;
            if (it.contains(QLatin1String("fillColor"))) {
                const QColor fill(it.value(QLatin1String("fillColor")).toString());
                m_p->fillPath(path, fill);
                if (!it.contains(QLatin1String("strokeColor")) && !it.contains(QLatin1String("strokeWidth")))
                    return;
            }
            QPen pen(stroke, sw);
            pen.setCosmetic(false);
            m_p->strokePath(path, pen);
        } else if (type == QLatin1String("text")) {
            const QJsonObject pos = it.value(QLatin1String("position")).toObject();
            QFont f(QStringLiteral("reMarkable Sans"));
            f.setPixelSize(std::max(1, int(eval(it.value(QLatin1String("fontSize"))))));
            m_p->setFont(f);
            m_p->setPen(Qt::black);
            const double tx = eval(pos.value(QLatin1String("x")));
            const double ty = eval(pos.value(QLatin1String("y")));
            m_p->drawText(QPointF(tx, ty + QFontMetricsF(f).ascent()), it.value(QLatin1String("text")).toString());
        }
    }

private:
    QPainter *m_p;
    QRectF m_area;
    QJSEngine m_engine;
    QHash<QString, double> m_exprCache;
    QString m_scopeKey;
};

} // namespace

bool templateIsLandscape(const QString &name)
{
    return loadTemplate(name).landscape;
}

void paintTemplate(QPainter *p, const QString &name, const QRectF &paperRect, const QRectF &visibleScene)
{
    if (name.isEmpty() || name == QLatin1String("Blank"))
        return;
    const Template &t = loadTemplate(name);
    if (!t.valid)
        return;
    p->save();
    double w = paperRect.width(), h = paperRect.height();
    QRectF area = visibleScene.translated(-paperRect.left(), -paperRect.top());
    p->translate(paperRect.topLeft());
    if (t.landscape) {
        // landscape templates are authored for a rotated page: draw them turned 90 degrees
        std::swap(w, h);
        p->translate(paperRect.width(), 0);
        p->rotate(90);
        area = QRectF(area.top(), paperRect.width() - area.right(), area.height(), area.width());
    }
    p->setRenderHint(QPainter::Antialiasing, true);
    TemplatePainter tp(p, w, h, area);
    tp.defineConstants(t.constants);
    tp.paintItems(t.items, w, h);
    p->restore();
}

// ---------------------------------------------------------------------------------------------
// strokes

namespace {

bool isHighlighter(int tool) { return tool == rm::Highlighter1 || tool == rm::Highlighter2; }

// Pencil grain: a tile in scene pixels where a fraction level/kGrainLevels of the cells is inked. Cells are
// either inked or not, so the overlapping segments of one stroke do not darken each other.
constexpr int kGrainLevels = 16;
QImage grainTile(int level, const QColor &color)
{
    static QMutex mutex;
    static QHash<quint64, QImage> cache;
    const quint64 key = (quint64(level) << 32) | color.rgba();
    QMutexLocker lock(&mutex);
    auto it = cache.constFind(key);
    if (it != cache.cend())
        return *it;
    constexpr int kSize = 128;
    QImage img(kSize, kSize, QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::transparent);
    const QRgb ink = qPremultiply(color.rgba());
    quint32 seed = 0x9E3779B9u;
    for (int y = 0; y < kSize; ++y) {
        auto *line = reinterpret_cast<QRgb *>(img.scanLine(y));
        for (int x = 0; x < kSize; ++x) {
            seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; // xorshift: same grain every run
            if (int(seed % kGrainLevels) < level)
                line[x] = ink;
        }
    }
    cache.insert(key, img);
    return img;
}

void paintPencil(QPainter *p, const rm::Stroke &s, const QColor &color)
{
    // each stroke gets its own grain offset, so that strokes drawn over each other build up
    const quint64 h = (s.itemId.part2 + 1) * 2654435761ULL;
    const QTransform offset = QTransform::fromTranslate(double(h % 127), double((h >> 8) % 113));
    p->save();
    p->setRenderHint(QPainter::SmoothPixmapTransform, true);
    // a single-point stroke (a tap) is drawn as a zero-length segment
    for (int i = s.points.size() > 1 ? 1 : 0; i < s.points.size(); ++i) {
        const rm::Point &a = s.points[std::max(0, i - 1)];
        const rm::Point &b = s.points[i];
        const double w = std::max(1.0, double(b.width));
        // light pressure and a tilted (wide) tip leave less graphite
        const double ink = std::clamp(b.pressure * 0.95, 0.03, 0.9) * std::clamp(std::sqrt(6.0 / w), 0.3, 1.0);
        QBrush brush(grainTile(std::clamp(int(std::lround(ink * kGrainLevels)), 1, kGrainLevels), color));
        brush.setTransform(offset);
        p->setPen(QPen(brush, w, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p->drawLine(QPointF(a.x, a.y), QPointF(b.x, b.y));
    }
    p->restore();
}

void paintStroke(QPainter *p, const rm::Stroke &s)
{
    const int n = s.points.size();
    if (n == 0 || s.tool == rm::EraseArea)
        return;
    QColor color = rm::penColor(s.color, s.argb);
    if (s.tool == rm::Eraser)
        color = Qt::white;

    if (isHighlighter(s.tool) || s.tool == rm::Shader) {
        QPainterPath path(QPointF(s.points[0].x, s.points[0].y));
        double w = 0;
        for (int i = 1; i < n; ++i)
            path.lineTo(s.points[i].x, s.points[i].y);
        for (const rm::Point &pt : s.points)
            w = std::max<double>(w, pt.width);
        if (w <= 0)
            w = 30 * s.thicknessScale;
        if (!s.argb) {
            if (s.color == 0 || s.color == 3) color = QColor(255, 237, 117);
            else if (s.color == 4) color = QColor(172, 255, 133);
            else if (s.color == 5) color = QColor(255, 143, 214);
            else if (s.color == 1 || s.color == 8) color = QColor(200, 200, 200);
        }
        if (s.tool == rm::Shader)
            color.setAlphaF(0.12f);
        else if (color.alpha() == 255)
            color.setAlphaF(0.45f);
        QPen pen(color, w, Qt::SolidLine, isHighlighter(s.tool) ? Qt::SquareCap : Qt::RoundCap, Qt::RoundJoin);
        p->save();
        p->setCompositionMode(QPainter::CompositionMode_Multiply);
        p->strokePath(path, pen);
        p->restore();
        return;
    }

    if (n == 1 && s.tool != rm::Pencil1 && s.tool != rm::Pencil2) {
        const double w = std::max(1.0, double(s.points[0].width));
        p->setPen(Qt::NoPen);
        p->setBrush(color);
        p->drawEllipse(QPointF(s.points[0].x, s.points[0].y), w / 2, w / 2);
        return;
    }

    const bool pencil = s.tool == rm::Pencil1 || s.tool == rm::Pencil2;
    const bool mechanical = s.tool == rm::MechanicalPencil1 || s.tool == rm::MechanicalPencil2;
    const bool constantWidth = s.tool == rm::Fineliner1 || s.tool == rm::Fineliner2 || mechanical;
    if (constantWidth) {
        QPainterPath path(QPointF(s.points[0].x, s.points[0].y));
        double w = 0;
        for (int i = 1; i < n; ++i)
            path.lineTo(s.points[i].x, s.points[i].y);
        for (const rm::Point &pt : s.points)
            w += pt.width;
        w = std::max(1.0, w / n);
        if (mechanical)
            color.setAlphaF(0.8f);
        p->strokePath(path, QPen(color, w, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        return;
    }

    if (pencil) {
        paintPencil(p, s, color);
        return;
    }

    // pressure-sensitive pens: one segment per point pair
    QPen pen(color, 1, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    for (int i = 1; i < n; ++i) {
        const rm::Point &a = s.points[i - 1];
        const rm::Point &b = s.points[i];
        double w = b.width;
        if (s.tool == rm::Ballpoint1 || s.tool == rm::Ballpoint2)
            w = std::max(1.0, double(b.width) * (0.6 + 0.4 * b.pressure));
        else if (s.tool == rm::Calligraphy)
            w = std::max(1.0, double(b.width) * (0.5 + 0.5 * std::abs(std::sin(b.direction + 0.6))));
        pen.setWidthF(std::max(0.8, w));
        p->setPen(pen);
        p->drawLine(QPointF(a.x, a.y), QPointF(b.x, b.y));
    }
}

QImage cachedImage(const QString &path)
{
    static QMutex mutex;
    static QCache<QString, QImage> cache(128 * 1024); // cost in KiB
    QMutexLocker lock(&mutex);
    if (const QImage *hit = cache.object(path))
        return *hit;
    const QImage img(path);
    if (!img.isNull())
        cache.insert(path, new QImage(img), int(img.sizeInBytes() / 1024) + 1);
    return img;
}

void paintImage(QPainter *p, const rm::Image &image)
{
    const QImage img = cachedImage(image.path);
    if (image.vertices.size() < 16) // three corners define the placement
        return;
    if (img.isNull()) { // not downloaded (yet): show where it goes
        p->save();
        p->setPen(QPen(Qt::gray, 2, Qt::DashLine));
        p->setBrush(Qt::NoBrush);
        p->drawRect(image.bounds());
        p->restore();
        return;
    }
    QPolygonF from, to;
    for (int i = 0; i < 16; i += 4) {
        to << QPointF(image.vertices[i], image.vertices[i + 1]);
        from << QPointF(image.vertices[i + 2] * img.width(), image.vertices[i + 3] * img.height());
    }
    QTransform t;
    if (!QTransform::quadToQuad(from, to, t))
        return;
    p->save();
    p->setRenderHint(QPainter::SmoothPixmapTransform, true);
    p->setTransform(t, true);
    p->drawImage(0, 0, img);
    p->restore();
}

void paintHighlight(QPainter *p, const rm::Highlight &h)
{
    QColor c = h.argb ? QColor::fromRgba(*h.argb) : QColor();
    if (!h.argb) {
        switch (h.color) {
        case 4: c = QColor(172, 255, 133); break;
        case 5: c = QColor(255, 143, 214); break;
        case 1: case 8: c = QColor(200, 200, 200); break;
        default: c = QColor(255, 237, 117); break;
        }
    }
    if (c.alpha() == 255)
        c.setAlphaF(0.5f);
    p->save();
    p->setCompositionMode(QPainter::CompositionMode_Multiply);
    for (const QRectF &r : h.rects)
        p->fillRect(r, c);
    p->restore();
}

// anchor ids used by the format for "start/end of the text"
constexpr quint64 kAnchorStart = 281474976710654ULL;
constexpr quint64 kAnchorEnd = 281474976710655ULL;

thread_local const SceneOptions *tlOpts = nullptr;
bool itemShown(const rm::CrdtId &id)
{
    if (!tlOpts)
        return true;
    if (!tlOpts->onlyItems.isEmpty() && !tlOpts->onlyItems.contains(id))
        return false;
    return !tlOpts->hiddenItems.contains(id);
}

void paintGroup(QPainter *p, const rm::Group &g, const TextLayoutInfo &text, const rm::RootText &root)
{
    p->save();
    if (g.anchorId || g.anchorOriginX) {
        double dx = g.anchorOriginX.value_or(0);
        double dy = 0;
        if (g.anchorId) {
            const rm::CrdtId a = *g.anchorId;
            if (a.part1 == 0 && a.part2 == kAnchorStart) dy = root.pos.y();
            else if (a.part1 == 0 && a.part2 == kAnchorEnd) dy = text.bounds.bottom();
            else dy = text.anchorY.value(a, 0);
        }
        p->translate(dx, dy);
    }
    for (const rm::Item &i : g.items) {
        if (i.kind == rm::Item::StrokeItem) { if (itemShown(i.stroke.itemId)) paintStroke(p, i.stroke); }
        else if (i.kind == rm::Item::HighlightItem) { if (itemShown(i.highlight.itemId)) paintHighlight(p, i.highlight); }
        else if (i.kind == rm::Item::ImageItem) { if (itemShown(i.image.itemId)) paintImage(p, i.image); }
        else if (i.group && i.group->visible) paintGroup(p, *i.group, text, root);
    }
    p->restore();
}

struct StyleMetrics {
    QFont font;
    double spaceBefore;
    double lineHeight;
    double indent;
    QString bullet;
};

StyleMetrics styleMetrics(int style)
{
    StyleMetrics m;
    m.font = QFont(QStringLiteral("reMarkable Serif Small"));
    m.font.setPixelSize(32);
    m.spaceBefore = 0;
    m.lineHeight = 71;
    m.indent = 0;
    switch (style) {
    case 2: // heading
        m.font.setPixelSize(52);
        m.font.setBold(true);
        m.lineHeight = 104;
        break;
    case 3: // bold
        m.font.setBold(true);
        break;
    case 4: m.indent = 48; m.bullet = QStringLiteral("•"); break;
    case 5: m.indent = 96; m.bullet = QStringLiteral("◦"); break;
    case 6: m.indent = 56; m.bullet = QStringLiteral("☐"); break;
    case 7: m.indent = 56; m.bullet = QStringLiteral("☑"); break;
    case 10: m.indent = 56; break;
    default: break;
    }
    return m;
}

template <typename Fn>
void layoutText(const rm::RootText &text, Fn &&perLine)
{
    double y = text.pos.y();
    int number = 0;
    for (int pi = 0; pi < text.paragraphs.size(); ++pi) {
        const rm::Paragraph &para = text.paragraphs[pi];
        const StyleMetrics m = styleMetrics(para.style);
        number = para.style == 10 ? number + 1 : 0;
        QTextLayout layout(para.text, m.font);
        QTextOption opt;
        opt.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        layout.setTextOption(opt);
        {
            QList<QTextLayout::FormatRange> ranges;
            for (int i = 0; i < para.charFlags.size();) {
                const quint8 f = para.charFlags[i];
                int j = i;
                while (j < para.charFlags.size() && para.charFlags[j] == f)
                    ++j;
                if (f) {
                    QTextLayout::FormatRange r;
                    r.start = i;
                    r.length = j - i;
                    if (f & 1) r.format.setFontWeight(QFont::Bold);
                    if (f & 2) r.format.setFontItalic(true);
                    if (f & 4) r.format.setFontUnderline(true); // input-method composition
                    ranges.append(r);
                }
                i = j;
            }
            layout.setFormats(ranges);
        }
        layout.beginLayout();
        int lineNo = 0;
        while (true) {
            QTextLine line = layout.createLine();
            if (!line.isValid())
                break;
            line.setLineWidth(std::max(10.0, text.width - m.indent));
            line.setPosition(QPointF(0, lineNo * m.lineHeight));
            ++lineNo;
        }
        layout.endLayout();
        if (lineNo == 0)
            lineNo = 1;
        perLine(pi, para, m, layout, y, number);
        y += lineNo * m.lineHeight;
    }
}

} // namespace

TextLayoutInfo layoutRootText(const rm::RootText &text)
{
    TextLayoutInfo info;
    if (!text.present)
        return info;
    double bottom = text.pos.y();
    layoutText(text, [&](int, const rm::Paragraph &para, const StyleMetrics &m, QTextLayout &layout, double y, int) {
        for (int c = 0; c < para.charIds.size(); ++c) {
            const QTextLine line = layout.lineForTextPosition(c);
            info.anchorY.insert(para.charIds[c], y + (line.isValid() ? line.y() : 0) + m.lineHeight);
        }
        bottom = y + std::max(1, layout.lineCount()) * m.lineHeight;
    });
    info.bounds = QRectF(text.pos.x(), text.pos.y(), text.width, bottom - text.pos.y());
    return info;
}

void paintRootText(QPainter *p, const rm::RootText &text)
{
    if (!text.present)
        return;
    p->save();
    p->setPen(Qt::black);
    layoutText(text, [&](int, const rm::Paragraph &para, const StyleMetrics &m, QTextLayout &layout, double y, int number) {
        const QFontMetricsF fm(m.font);
        const double baselineShift = (m.lineHeight - fm.height()) / 2;
        const QPointF origin(text.pos.x() + m.indent, y + baselineShift);
        layout.draw(p, origin);
        QString marker = m.bullet;
        if (para.style == 10)
            marker = QString::number(number) + QLatin1Char('.');
        if (!marker.isEmpty()) {
            p->setFont(m.font);
            p->drawText(QPointF(text.pos.x() + m.indent - fm.horizontalAdvance(marker) - 14, origin.y() + fm.ascent()), marker);
        }
    });
    p->restore();
}


int textCheckboxAt(const rm::RootText &text, const QPointF &scenePos, QRectF *markerRect)
{
    if (!text.present)
        return -1;
    int start = 0, result = -1;
    layoutText(text, [&](int, const rm::Paragraph &para, const StyleMetrics &m, QTextLayout &, double y, int) {
        if ((para.style == 6 || para.style == 7) && result < 0) {
            const QRectF r(text.pos.x() + m.indent - 76, y, 76, m.lineHeight);
            if (r.contains(scenePos)) {
                result = start;
                if (markerRect) *markerRect = r;
            }
        }
        start += int(para.text.size()) + 1;
    });
    return result;
}

int textLength(const rm::RootText &text)
{
    int n = 0;
    for (int i = 0; i < text.paragraphs.size(); ++i)
        n += int(text.paragraphs[i].text.size()) + (i + 1 < text.paragraphs.size() ? 1 : 0);
    return n;
}

TextCursorInfo textCursorInfo(const rm::RootText &text, int index)
{
    TextCursorInfo info;
    info.pos = QPointF(text.pos.x(), text.pos.y());
    info.paragraphRect = QRectF(text.pos.x(), text.pos.y(), text.width, info.height);
    if (!text.present || text.paragraphs.isEmpty())
        return info;
    int start = 0;
    bool found = false;
    layoutText(text, [&](int pi, const rm::Paragraph &para, const StyleMetrics &m, QTextLayout &layout, double y, int) {
        const int len = int(para.text.size());
        if (!found && index >= start && index <= start + len) {
            const int off = index - start;
            const QTextLine line = layout.lineForTextPosition(off);
            const double x = line.isValid() ? line.cursorToX(off) : 0;
            const double ly = line.isValid() ? line.y() : 0;
            const int lines = std::max(1, int(layout.lineCount()));
            info.pos = QPointF(text.pos.x() + m.indent + x, y + ly);
            info.height = m.lineHeight;
            info.paragraphRect = QRectF(text.pos.x(), y, text.width, lines * m.lineHeight);
            info.line = line.isValid() ? line.lineNumber() : 0;
            info.onLastLine = pi == text.paragraphs.size() - 1 && info.line == lines - 1;
            info.atNewline = len == 0;
            found = true;
        }
        start += len + 1;
    });
    return info;
}

int textHitTest(const rm::RootText &text, const QPointF &scenePos)
{
    if (!text.present || text.paragraphs.isEmpty())
        return 0;
    int start = 0, result = -1;
    layoutText(text, [&](int pi, const rm::Paragraph &para, const StyleMetrics &m, QTextLayout &layout, double y, int) {
        const int lines = std::max(1, int(layout.lineCount()));
        const double bottom = y + lines * m.lineHeight;
        if (result < 0 && (scenePos.y() < bottom || pi == text.paragraphs.size() - 1)) {
            const int lineNo = std::clamp(int((scenePos.y() - y) / m.lineHeight), 0, lines - 1);
            const QTextLine line = layout.lineAt(lineNo);
            const int off = line.isValid() ? line.xToCursor(scenePos.x() - text.pos.x() - m.indent) : 0;
            result = start + std::min(off, int(para.text.size()));
        }
        start += int(para.text.size()) + 1;
    });
    return std::max(0, result);
}

QList<QRectF> textSelectionRects(const rm::RootText &text, int from, int to)
{
    QList<QRectF> out;
    if (from > to)
        std::swap(from, to);
    if (from == to || !text.present)
        return out;
    int start = 0;
    layoutText(text, [&](int, const rm::Paragraph &para, const StyleMetrics &m, QTextLayout &layout, double y, int) {
        const int len = int(para.text.size());
        for (int li = 0; li < layout.lineCount(); ++li) {
            const QTextLine line = layout.lineAt(li);
            const int ls = start + line.textStart(), le = ls + line.textLength();
            const int s = std::max(from, ls), e = std::min(to, le);
            if (s < e) {
                const double x1 = line.cursorToX(s - start), x2 = line.cursorToX(e - start);
                out.append(QRectF(text.pos.x() + m.indent + x1, y + line.y(), x2 - x1, m.lineHeight));
            }
        }
        // selected newline: a small block at the end of the paragraph
        if (from <= start + len && to > start + len) {
            const QTextLine line = layout.lineAt(std::max(0, int(layout.lineCount()) - 1));
            const double x = line.isValid() ? line.cursorToX(len) : 0;
            out.append(QRectF(text.pos.x() + m.indent + x, y + (line.isValid() ? line.y() : 0), 12, m.lineHeight));
        }
        start += len + 1;
    });
    return out;
}

int textLineEdge(const rm::RootText &text, int index, bool end)
{
    int start = 0, result = index;
    layoutText(text, [&](int, const rm::Paragraph &para, const StyleMetrics &, QTextLayout &layout, double, int) {
        const int len = int(para.text.size());
        if (index >= start && index <= start + len) {
            const QTextLine line = layout.lineForTextPosition(index - start);
            if (line.isValid())
                result = start + (end ? line.textStart() + line.textLength() : line.textStart());
            else
                result = start;
            // the end of a wrapped line is before its trailing space; the end of the last line is the paragraph end
            if (end && line.isValid() && line.lineNumber() < layout.lineCount() - 1)
                result = std::max(start + line.textStart(), result - 1);
        }
        start += len + 1;
    });
    return result;
}

int textMoveVertical(const rm::RootText &text, int index, int direction, double wantedX)
{
    const TextCursorInfo here = textCursorInfo(text, index);
    const double y = direction < 0 ? here.pos.y() - here.height / 2 : here.pos.y() + here.height * 1.5;
    return textHitTest(text, QPointF(wantedX, y));
}

static void paintCaret(QPainter *p, const rm::RootText &text, const SceneOptions &opts)
{
    p->save();
    if (opts.caretAnchor >= 0 && opts.caretAnchor != opts.caret) {
        p->setPen(Qt::NoPen);
        p->setBrush(QColor(120, 120, 120, 90));
        for (const QRectF &r : textSelectionRects(text, opts.caretAnchor, opts.caret))
            p->drawRect(r);
    }
    if (opts.caretVisible && (opts.caretAnchor < 0 || opts.caretAnchor == opts.caret)) {
        const TextCursorInfo ci = textCursorInfo(text, opts.caret);
        p->setPen(Qt::NoPen);
        p->setBrush(Qt::black);
        p->drawRect(QRectF(ci.pos.x() - 1.5, ci.pos.y() + ci.height * 0.1, 3, ci.height * 0.8));
    }
    p->restore();
}

void paintScene(QPainter *p, const rm::Scene &scene, const SceneOptions &opts)
{
    struct OptsScope { const SceneOptions *prev; OptsScope(const SceneOptions *o) : prev(tlOpts) { tlOpts = o; } ~OptsScope() { tlOpts = prev; } } optsScope(&opts);
    p->save();
    p->setRenderHint(QPainter::Antialiasing, true);
    const TextLayoutInfo text = layoutRootText(scene.text);
    if (opts.drawText) {
        paintRootText(p, scene.text);
        if (opts.caret >= 0)
            paintCaret(p, scene.text, opts);
    }
    for (int i = 0; i < scene.layers.size(); ++i) {
        const auto &l = scene.layers[i];
        if (!l->visible)
            continue;
        if (i < opts.layerVisible.size() && !opts.layerVisible[i])
            continue;
        paintGroup(p, *l, text, scene.text);
    }
    p->restore();
}

void paintBackground(QPainter *p, const PageSource &src, const QRectF &visibleScene, double pixelsPerUnit, bool templateVisible)
{
    const QRectF paper = src.paperRect();
    p->fillRect(paper, Qt::white);
    if (!src.pdfPath.isEmpty() && src.sourcePage >= 0) {
        // render only the visible part at screen resolution
        const QRectF vis = paper.intersected(visibleScene);
        if (vis.isEmpty())
            return;
        const double s = std::clamp(pixelsPerUnit, 0.02, 6.0);
        const QSize full(int(std::ceil(paper.width() * s)), int(std::ceil(paper.height() * s)));
        if (qint64(full.width()) * full.height() <= 40'000'000LL) {
            const QImage img = PdfCache::instance().render(src.pdfPath, src.sourcePage, full);
            p->drawImage(paper, img);
        } else {
            // very large zoom: render at the capped size
            const double cap = std::sqrt(40'000'000.0 / (paper.width() * paper.height()));
            const QImage img = PdfCache::instance().render(src.pdfPath, src.sourcePage,
                                                           QSize(int(paper.width() * cap), int(paper.height() * cap)));
            p->drawImage(paper, img);
        }
        return;
    }
    if (!src.epubPath.isEmpty() && src.sourcePage >= 0) {
        EpubCache::instance().paintPage(p, src.epubPath, src.sourcePage, paper);
        return;
    }
    if (templateVisible)
        paintTemplate(p, src.templateName, paper, visibleScene);
}

void paintPage(QPainter *p, const PageSource &src, const QRectF &target, double backgroundScale)
{
    if (!src.valid || target.isEmpty())
        return;
    p->save();
    p->setRenderHint(QPainter::Antialiasing, true);
    p->setRenderHint(QPainter::SmoothPixmapTransform, true);
    const QRectF paper = src.paperRect();
    const double s = std::min(target.width() / paper.width(), target.height() / paper.height());
    p->fillRect(target, Qt::white);
    p->translate(target.left() + (target.width() - paper.width() * s) / 2, target.top() + (target.height() - paper.height() * s) / 2);
    p->scale(s, s);
    p->translate(-paper.left(), -paper.top());
    p->setClipRect(paper);
    paintBackground(p, src, paper, backgroundScale);
    rm::Scene scene;
    if (rm::readScene(src.rmPath, scene))
        paintScene(p, scene);
    p->restore();
}

QImage renderPage(const PageSource &src, const QSize &size, bool monochrome)
{
    if (!src.valid || size.isEmpty())
        return {};
    QImage img(size, QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::white);
    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::SmoothPixmapTransform, true);
    const QRectF paper = src.paperRect();
    const double s = std::min(size.width() / paper.width(), size.height() / paper.height());
    p.translate((size.width() - paper.width() * s) / 2, (size.height() - paper.height() * s) / 2);
    p.scale(s, s);
    p.translate(-paper.left(), -paper.top());
    paintBackground(&p, src, paper, s);
    rm::Scene scene;
    if (rm::readScene(src.rmPath, scene))
        paintScene(&p, scene);
    p.end();
    if (monochrome)
        img = img.convertToFormat(QImage::Format_Grayscale8);
    return img;
}

QString ensureThumbnail(const QString &docId, int pageIndex, bool force)
{
    const PageSource src = resolvePage(docId, pageIndex);
    if (!src.valid || src.pageId.isEmpty())
        return {};
    LibraryStore *store = LibraryStore::instance();
    const QString dir = store->filePath(docId, QStringLiteral(".thumbnails"));
    const QString path = dir + QLatin1Char('/') + src.pageId + QStringLiteral(".png");
    const QFileInfo out(path);
    if (out.exists() && !force) {
        const QFileInfo rmFile(src.rmPath);
        if (!rmFile.exists() || rmFile.lastModified() <= out.lastModified())
            return path;
    }
    const QSizeF paper = src.paperSize;
    const QSize size(384, int(std::round(384 * paper.height() / paper.width())));
    const QImage img = renderPage(src, size);
    if (img.isNull())
        return out.exists() ? path : QString();
    QDir().mkpath(dir);
    if (!img.save(path, "PNG"))
        return {};
    return path;
}

} // namespace render
