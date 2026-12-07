#include "recognizer.h"

#include "libraryqml.h"
#include "librarystore.h"
#include "rmlines.h"
#include "scenerender.h"
#include "session.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLoggingCategory>
#include <QNetworkRequest>
#include <QSaveFile>
#include <QTimer>

Q_LOGGING_CATEGORY(lcHwc, "rm.recognizer")

using backend::LibraryStore;
using backend::Session;

namespace {

// One value inside the configuration: "a.b.c" becomes {"a":{"b":{"c":v}}} (as the original does).
void setPath(QJsonObject &o, const QString &path, const QJsonValue &v)
{
    const int dot = path.indexOf(QLatin1Char('.'));
    if (dot < 1) {
        o.insert(path, v);
        return;
    }
    const QString head = path.left(dot);
    QJsonObject child = o.value(head).toObject();
    setPath(child, path.mid(dot + 1), v);
    o.insert(head, child);
}

void collect(const rm::Group &g, RecognitionJob::Strokes &out)
{
    if (!g.visible)
        return;
    for (const rm::Item &i : g.items) {
        if (i.kind == rm::Item::GroupItem && i.group) {
            collect(*i.group, out);
        } else if (i.kind == rm::Item::StrokeItem) {
            const int t = i.stroke.tool;
            if (t == rm::Eraser || t == rm::EraseArea || t == rm::Highlighter1 || t == rm::Highlighter2 || t == rm::Shader)
                continue;
            QList<QPointF> pts;
            pts.reserve(i.stroke.points.size());
            for (const rm::Point &p : i.stroke.points)
                pts.append(QPointF(p.x, p.y));
            if (pts.size() > 1)
                out.append(pts);
        }
    }
}

QUrl convertUrl()
{
    QString host = Session::instance()->storageHost();
    if (host.contains(QLatin1String("://")))
        return QUrl(host + QStringLiteral("/convert/v1/handwriting"));
    return QUrl(QStringLiteral("https://%1/convert/v1/handwriting").arg(host));
}

} // namespace

// ---------------------------------------------------------------------------------------------
// RecognitionJob

QJsonObject RecognitionJob::buildRequest(const Strokes &strokes, const QString &language)
{
    QJsonObject o;
    o.insert(QStringLiteral("xDPI"), 2280.0);
    o.insert(QStringLiteral("yDPI"), 2280.0);
    o.insert(QStringLiteral("width"), 14040.0);
    o.insert(QStringLiteral("height"), 18720.0);
    o.insert(QStringLiteral("contentType"), QStringLiteral("Raw Content"));
    setPath(o, QStringLiteral("configuration.lang"), language);
    setPath(o, QStringLiteral("configuration.export.jiix.strokes"), false);
    setPath(o, QStringLiteral("configuration.export.jiix.text.chars"), false);
    setPath(o, QStringLiteral("configuration.export.jiix.text.words"), true);
    setPath(o, QStringLiteral("configuration.raw-content.recognition.text"), true);
    setPath(o, QStringLiteral("configuration.raw-content.recognition.shape"), false);
    QJsonArray arr;
    for (const QList<QPointF> &s : strokes) {
        QJsonArray xs, ys;
        for (const QPointF &p : s) {
            xs.append(int(p.x() * 10.0));
            ys.append(int(p.y() * 10.0));
        }
        arr.append(QJsonObject{{QStringLiteral("x"), xs}, {QStringLiteral("y"), ys}});
    }
    o.insert(QStringLiteral("strokeGroups"), QJsonArray{QJsonObject{{QStringLiteral("strokes"), arr}}});
    return o;
}

QString RecognitionJob::textFromJiix(const QByteArray &json)
{
    const QJsonObject root = QJsonDocument::fromJson(json).object();
    QString text = root.value(QStringLiteral("label")).toString();
    if (text.trimmed().isEmpty()) {
        QStringList parts;
        for (const QJsonValue &e : root.value(QStringLiteral("elements")).toArray()) {
            const QJsonObject eo = e.toObject();
            QString l = eo.value(QStringLiteral("label")).toString();
            if (l.isEmpty()) {
                QStringList words;
                for (const QJsonValue &w : eo.value(QStringLiteral("words")).toArray())
                    words << w.toObject().value(QStringLiteral("label")).toString();
                l = words.join(QLatin1Char(' '));
            }
            if (!l.trimmed().isEmpty())
                parts << l;
        }
        text = parts.join(QLatin1Char('\n'));
    }
    return text.trimmed();
}

void RecognitionJob::setStatus(int v)
{
    if (m_status == v)
        return;
    m_status = v;
    Q_EMIT statusChanged();
}

void RecognitionJob::setError(int v)
{
    if (m_error == v)
        return;
    m_error = v;
    Q_EMIT errorChanged();
}

void RecognitionJob::start(const QString &docId, const QList<int> &pageIndexes, const QList<Strokes> &pages, const QString &language)
{
    m_docId = docId;
    m_pageIndexes = pageIndexes;
    m_work = pages;
    m_language = language.isEmpty() ? QStringLiteral("en_US") : language;
    m_newPage = pageIndexes.isEmpty() ? -1 : *std::max_element(pageIndexes.begin(), pageIndexes.end()) + 1;
    m_status = int(Status::Processing);
    m_error = int(ConvertError::NoError);
    QList<Strokes> nonEmpty;
    for (const Strokes &s : m_work)
        if (!s.isEmpty())
            nonEmpty.append(s);
    m_work = nonEmpty;
    if (m_work.isEmpty()) {
        QTimer::singleShot(0, this, [this] { fail(ConvertError::NoTasks, QStringLiteral("no strokes")); });
        return;
    }
    if (Session::instance()->userToken().isEmpty()) {
        QTimer::singleShot(0, this, [this] { fail(ConvertError::AuthenticationError, QStringLiteral("not paired")); });
        return;
    }
    QTimer::singleShot(0, this, &RecognitionJob::sendNext);
}

void RecognitionJob::abort()
{
    m_aborted = true;
    if (m_reply)
        m_reply->abort();
}

void RecognitionJob::fail(ConvertError e, const QString &why)
{
    if (m_aborted)
        return;
    qCWarning(lcHwc) << "conversion failed:" << int(e) << why;
    setError(int(e));
    setStatus(int(Status::Error));
    Q_EMIT finished();
}

void RecognitionJob::sendNext()
{
    if (m_aborted)
        return;
    if (m_next >= m_work.size()) {
        finishAll();
        return;
    }
    QNetworkRequest req(convertUrl());
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    req.setRawHeader("Accept", "application/vnd.myscript.jiix");
    req.setRawHeader("Authorization", "Bearer " + Session::instance()->userToken().toUtf8());
    req.setRawHeader("User-Agent", "desktop/3.29.0.1804 (windows)");
    req.setTransferTimeout(70000);
    const QByteArray body = QJsonDocument(buildRequest(m_work.at(m_next), m_language)).toJson(QJsonDocument::Compact);
    QNetworkReply *reply = Session::instance()->network()->post(req, body);
    m_reply = reply;
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        if (m_aborted)
            return;
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray data = reply->readAll();
        if (status == 429 && m_retries < 6) {
            ++m_retries;
            const int wait = qBound(2, reply->rawHeader("x-ratelimit-reset").toInt(), 90);
            qCInfo(lcHwc) << "rate limited, retrying in" << wait << "s";
            QTimer::singleShot(wait * 1000, this, &RecognitionJob::sendNext);
            return;
        }
        if (status == 401 || status == 403) {
            fail(ConvertError::AuthenticationError, QString::number(status));
            return;
        }
        if (status == 0) {
            fail(ConvertError::NetworkError, reply->errorString());
            return;
        }
        if (status < 200 || status >= 300) {
            fail(ConvertError::ServerError, QStringLiteral("%1 %2").arg(status).arg(QString::fromUtf8(data.left(200))));
            return;
        }
        m_retries = 0;
        m_results.append(textFromJiix(data));
        ++m_next;
        ++m_finished;
        m_progress = double(m_next) / m_work.size();
        Q_EMIT progressUpdated();
        Q_EMIT subtaskFinished();
        sendNext();
    });
}

void RecognitionJob::finishAll()
{
    QStringList texts;
    for (const QString &t : std::as_const(m_results))
        if (!t.isEmpty())
            texts << t;
    if (texts.isEmpty()) {
        fail(ConvertError::NoText, QStringLiteral("no text recognised"));
        return;
    }
    m_text = texts.join(QLatin1Char('\n'));
    m_progress = 1;
    Q_EMIT progressUpdated();
    Q_EMIT taskDetailsFinished();
    setStatus(int(Status::Done));
    Q_EMIT finished();
}

// The page at newPage was just added empty; its text goes in as a root text block.
void RecognitionJob::applyFormattedText(::DocumentWorker *worker)
{
    Q_UNUSED(worker)
    const auto *e = LibraryStore::instance()->entry(m_docId);
    if (!e || m_newPage < 0 || m_newPage >= e->pageIds.size() || m_text.isEmpty())
        return;
    const QString path = LibraryStore::instance()->filePath(m_docId, QString()) + QLatin1Char('/') + e->pageIds.at(m_newPage) + QStringLiteral(".rm");
    QByteArray bytes;
    {
        QFile in(path);
        if (in.open(QIODevice::ReadOnly))
            bytes = in.readAll();
    }
    rm::TextModel m;
    rm::readTextModel(bytes, m);
    if (m.present && m.liveCount() > 0) {
        qCWarning(lcHwc) << "page" << m_newPage << "already has text";
        return;
    }
    m.present = true;
    rm::TextStyleEntry se;
    se.code = 1;
    m.styles.insert(rm::CrdtId{0, 0}, se);
    const rm::CrdtId first{1, rm::nextCounter(bytes, 1)};
    m.insertText(0, m_text, first);
    const QByteArray out = rm::writeTextModel(bytes, m);
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(out) != out.size() || !f.commit()) {
        qCWarning(lcHwc) << "cannot write" << path;
        return;
    }
    LibraryStore::instance()->touchDocument(m_docId);
    render::ensureThumbnail(m_docId, m_newPage, true);
}

// ---------------------------------------------------------------------------------------------
// Recognizer

void Recognizer::startRecognitionJob(const QVariant &id, const QList<int> &pages, const QString &language)
{
    const QString docId = ::entryIdString(id);
    const auto *e = LibraryStore::instance()->entry(docId);
    if (m_page)
        m_page->abort();
    auto *job = new ::RecognitionJob(this);
    QList<::RecognitionJob::Strokes> work;
    if (e) {
        for (int p : pages) {
            if (p < 0 || p >= e->pageIds.size())
                continue;
            rm::Scene scene;
            rm::readScene(LibraryStore::instance()->filePath(docId, QString()) + QLatin1Char('/') + e->pageIds.at(p) + QStringLiteral(".rm"), scene);
            ::RecognitionJob::Strokes strokes;
            for (const auto &layer : scene.layers)
                collect(*layer, strokes);
            work.append(strokes);
        }
    }
    auto *old = m_page.data();
    m_page = job;
    Q_EMIT recognitionJobChanged();
    if (old)
        old->deleteLater();
    job->start(docId, pages, work, language);
}

void Recognizer::abortRecognitionJob()
{
    if (m_page)
        m_page->abort();
}

void Recognizer::startSelectionToolJob(const QVariant &items, const QString &language)
{
    if (m_selection)
        m_selection->abort();
    auto *job = new ::RecognitionJob(this);
    ::RecognitionJob::Strokes strokes;
    for (const QVariant &sv : items.toMap().value(QStringLiteral("points")).toList()) {
        QList<QPointF> pts;
        for (const QVariant &pv : sv.toList())
            pts.append(pv.toPointF());
        if (pts.size() > 1)
            strokes.append(pts);
    }
    auto *old = m_selection.data();
    m_selection = job;
    Q_EMIT selectionToolJobChanged();
    if (old)
        old->deleteLater();
    job->start(QString(), {}, {strokes}, language);
}

void Recognizer::abortSelectionToolJob()
{
    if (m_selection)
        m_selection->abort();
}

// ---------------------------------------------------------------------------------------------
// HandwritingLanguageModel

namespace {
struct Language { const char *code; const char *name; };
const Language kLanguages[] = { // sorted by name
    {"eu_ES", "Basque"},
    {"bg_BG", "Bulgarian"},
    {"ca_ES", "Catalan"},
    {"hr_HR", "Croatian"},
    {"cs_CZ", "Czech"},
    {"da_DK", "Danish"},
    {"nl_BE", "Dutch (BE)"},
    {"nl_NL", "Dutch (NL)"},
    {"en_CA", "English (CA)"},
    {"en_GB", "English (UK)"},
    {"en_US", "English (US)"},
    {"et_EE", "Estonian"},
    {"fi_FI", "Finnish"},
    {"fr_CA", "French (CA)"},
    {"fr_FR", "French (FR)"},
    {"gl_ES", "Galician"},
    {"de_AT", "German (AT)"},
    {"de_DE", "German (DE)"},
    {"el_GR", "Greek"},
    {"hu_HU", "Hungarian"},
    {"is_IS", "Icelandic"},
    {"ga_IE", "Irish"},
    {"it_IT", "Italian"},
    {"lv_LV", "Latvian"},
    {"lt_LT", "Lithuanian"},
    {"no_NO", "Norwegian"},
    {"pl_PL", "Polish"},
    {"pt_PT", "Portuguese"},
    {"ro_RO", "Romanian"},
    {"sk_SK", "Slovak"},
    {"sl_SI", "Slovenian"},
    {"es_ES", "Spanish"},
    {"sv_SE", "Swedish"},
};
} // namespace

bool HandwritingLanguageModel::validCode(const QString &code) const
{
    for (const Language &l : kLanguages)
        if (code == QLatin1String(l.code))
            return true;
    return false;
}

QStringList HandwritingLanguageModel::languageNames()
{
    QStringList out;
    for (const Language &l : kLanguages)
        out.append(QString::fromLatin1(l.name));
    return out;
}

QString HandwritingLanguageModel::languageCode(const QString &language)
{
    for (const Language &l : kLanguages)
        if (language == QLatin1String(l.name))
            return QString::fromLatin1(l.code);
    return defaultCode();
}

QString HandwritingLanguageModel::language(const QString &code)
{
    for (const Language &l : kLanguages)
        if (code == QLatin1String(l.code))
            return QString::fromLatin1(l.name);
    return code == defaultCode() ? QString() : language(defaultCode());
}

int HandwritingLanguageModel::getLanguageNameIndex(const QString &language)
{
    return int(languageNames().indexOf(language));
}
