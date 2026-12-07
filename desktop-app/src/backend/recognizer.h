// Real Recognizer and RecognitionJob (handwriting conversion).
// Request format recovered from RecognitionTask::start in the original: POST /convert/v1/handwriting with a
// MyScript "Raw Content" body (points are scene coordinates * 10 at 2280 dpi); the reply is JIIX.
#pragma once
#include "stubs.h"
#include <QJsonObject>
#include <QList>
#include <QNetworkReply>
#include <QObject>
#include <QPointer>
#include <QPointF>
#include <QVariant>

// Handwriting conversion languages offered in Settings (table taken from the original app).
class HandwritingLanguageModel : public QObject
{
    Q_OBJECT
public:
    explicit HandwritingLanguageModel(QObject *parent = nullptr) : QObject(parent) {}

public Q_SLOTS:
    bool validCode(const QString &code) const;
    QString defaultCode() const { return QStringLiteral("en_US"); }
    QStringList languageNames();
    QString languageCode(const QString &language);
    QString language(const QString &code);
    QString languageWithRegion(const QString &code) { return language(code); }
    int getLanguageNameIndex(const QString &language);
};

class RecognitionJob : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QList<int> pages READ pages CONSTANT)
    Q_PROPERTY(QString plainText READ plainText CONSTANT)
    Q_PROPERTY(int status READ status WRITE setStatus NOTIFY statusChanged)
    Q_PROPERTY(int error READ error WRITE setError NOTIFY errorChanged)
    Q_PROPERTY(double progress READ progress NOTIFY progressUpdated)
    Q_PROPERTY(int finishedPages READ finishedPages NOTIFY subtaskFinished)
    Q_PROPERTY(int newPage READ newPage CONSTANT)

public:
    enum class Status { Processing = 0, Done = 1, Error = 2 };
    Q_ENUM(Status)
    enum class ConvertError { Unknown = 0, NoError = 1, NoTasks = 2, NoText = 3, NetworkError = 4, ServerError = 5, AuthenticationError = 6 };
    Q_ENUM(ConvertError)

    typedef QList<QList<QPointF>> Strokes; // one list of points per stroke

    Q_INVOKABLE explicit RecognitionJob(QObject *parent = nullptr) : QObject(parent) {}
    // pages: one entry per page of the job (its strokes); pageIndexes: document page indexes (page jobs only)
    void start(const QString &docId, const QList<int> &pageIndexes, const QList<Strokes> &pages, const QString &language);
    void abort();

    QList<int> pages() const { return m_pageIndexes; }
    QString plainText() const { return m_text; }
    int status() const { return m_status; }
    void setStatus(int v);
    int error() const { return m_error; }
    void setError(int v);
    double progress() const { return m_progress; }
    int finishedPages() const { return m_finished; }
    int newPage() const { return m_newPage; }

    Q_INVOKABLE void applyFormattedText(::DocumentWorker *worker);
    Q_INVOKABLE QVariant formattedTextToClipboardText() { return m_text; }

    // Body of one request; also used by tests.
    static QJsonObject buildRequest(const Strokes &strokes, const QString &language);
    // Text of a JIIX reply (empty if none).
    static QString textFromJiix(const QByteArray &json);

Q_SIGNALS:
    void taskDetailsUpdate(const QVariant &taskDetail);
    void taskDetailsFinished();
    void statusChanged();
    void errorChanged();
    void subtaskFinished();
    void finished();
    void progressUpdated();

private:
    void sendNext();
    void fail(ConvertError e, const QString &why);
    void finishAll();

    QString m_docId, m_language, m_text;
    QList<int> m_pageIndexes;
    QList<Strokes> m_work;
    QStringList m_results;
    int m_next = 0, m_finished = 0, m_newPage = -1, m_status = 0, m_error = 1, m_retries = 0;
    double m_progress = 0;
    bool m_aborted = false;
    QPointer<QNetworkReply> m_reply;
};

class Recognizer : public QObject
{
    Q_OBJECT
    Q_PROPERTY(::RecognitionJob* recognitionJob READ recognitionJob NOTIFY recognitionJobChanged)
    Q_PROPERTY(::RecognitionJob* selectionToolJob READ selectionToolJob NOTIFY selectionToolJobChanged)

public:
    Q_INVOKABLE explicit Recognizer(QObject *parent = nullptr) : QObject(parent) {}
    ::RecognitionJob *recognitionJob() const { return m_page; }
    ::RecognitionJob *selectionToolJob() const { return m_selection; }

    Q_INVOKABLE void startRecognitionJob(const QVariant &id, const QList<int> &pages, const QString &language);
    Q_INVOKABLE void abortRecognitionJob();
    Q_INVOKABLE void startSelectionToolJob(const QVariant &items, const QString &language);
    Q_INVOKABLE void abortSelectionToolJob();

Q_SIGNALS:
    void libraryChanged();
    void textChanged();
    void languageChanged();
    void recognitionJobChanged();
    void selectionToolJobChanged();

private:
    QPointer<::RecognitionJob> m_page, m_selection;
};
