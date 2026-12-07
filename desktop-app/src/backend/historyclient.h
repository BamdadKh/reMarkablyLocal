#pragma once
// Version history of a document, from our own server (see server/src/timemachine.ts). reMarkable's
// cloud has no such thing for us, so it is only offered when a server of our own is set.
#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QTemporaryDir>
#include <QUrl>
#include <QVariantList>

#include <functional>

class QJsonArray;
class QNetworkReply;

namespace render {
struct PageSource;
}

namespace backend {

class HistoryClient : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool available READ available NOTIFY availableChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(QString error READ error NOTIFY changed)
    // newest first: { generation, created, device, changes, deleted }
    Q_PROPERTY(QVariantList versions READ versions NOTIFY changed)
    // the selected version, drawn page by page
    Q_PROPERTY(QString selected READ selected NOTIFY previewChanged)
    Q_PROPERTY(int page READ page NOTIFY previewChanged)
    Q_PROPERTY(int pageCount READ pageCount NOTIFY previewChanged)
    Q_PROPERTY(QUrl preview READ preview NOTIFY previewChanged)
    Q_PROPERTY(bool previewBusy READ previewBusy NOTIFY previewChanged)

public:
    static HistoryClient *instance();

    bool available() const;
    bool busy() const { return m_busy; }
    QString error() const { return m_error; }
    QVariantList versions() const { return m_versions; }

    QString selected() const { return m_selected; }
    int page() const { return m_page; }
    int pageCount() const { return m_pageIds.size(); }
    QUrl preview() const { return m_preview; }
    bool previewBusy() const { return m_previewBusy; }

    // Loads the list, then shows the newest version at that page.
    Q_INVOKABLE void load(const QString &documentId, int page = 0);
    Q_INVOKABLE void select(const QString &generation);
    Q_INVOKABLE void showPage(int page);
    // Syncs first, so that edits not yet uploaded are in the history too, then asks the server to
    // bring the version back and syncs again to receive it.
    Q_INVOKABLE void restore(const QString &generation, bool copy);

Q_SIGNALS:
    void availableChanged();
    void changed();
    void previewChanged();
    void restored();

private:
    explicit HistoryClient(QObject *parent = nullptr);
    void sendRestore(const QString &generation, bool copy);
    void fail(const QString &message);
    // Downloads a file of the library by its hash into the temporary folder (once), then calls back.
    void fetch(const QString &hash, std::function<void(const QString &path)> done);
    void openVersion(const QJsonArray &files);
    void drawPage();
    void showOpenPage();
    bool paint(const render::PageSource &source);
    void previewFailed(const QString &message);

    QTemporaryDir m_cache; // removed when the app closes
    QHash<QString, QString> m_files; // name after the id ("/<page>.rm", ".pdf") -> hash, selected version
    QString m_selected;
    QString m_fileType;
    QJsonObject m_content;
    QStringList m_pageIds;
    int m_page = 0;
    QUrl m_preview;
    bool m_previewBusy = false;
    int m_previewRequest = 0;
    int m_picture = 0;

    QString m_document;
    QVariantList m_versions;
    QString m_error;
    bool m_busy = false;
    int m_request = 0; // answers to older requests are ignored
};

} // namespace backend
