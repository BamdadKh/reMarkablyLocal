// Real PageSelection: the selected pages of one document. The QML keeps two of them, the page
// overview's selection and the cut/copy/move clipboard.
#pragma once

#include <QList>
#include <QObject>
#include <QStringList>

#include "libraryqml.h"

class PageSelection : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QList<int> pages READ pages WRITE setPageNumbers NOTIFY selectionChanged)
    Q_PROPERTY(QList<int> notePages READ notePages NOTIFY selectionChanged)
    Q_PROPERTY(QStringList pageIds READ pageIds WRITE setPageIds NOTIFY selectionChanged)
    Q_PROPERTY(xofm::libs::library::qml::LibraryFacade *library READ library WRITE setLibrary NOTIFY libraryChanged)
    Q_PROPERTY(QString documentId READ documentId WRITE setDocumentId NOTIFY documentIdChanged)
    Q_PROPERTY(bool containsOriginalPages READ containsOriginalPages NOTIFY selectionChanged)
    Q_PROPERTY(bool notePageCount READ notePageCount NOTIFY selectionChanged) // bool, as in the original
    Q_PROPERTY(int count READ count NOTIFY countChanged)
    Q_PROPERTY(bool isEmpty READ isEmpty NOTIFY selectionChanged)
    Q_PROPERTY(bool singleSelection READ singleSelection WRITE setSingleSelection)
    Q_PROPERTY(bool removeDuplicates READ removeDuplicates WRITE setRemoveDuplicates)
    Q_PROPERTY(bool selectionHasText READ selectionHasText NOTIFY selectionHasTextChanged)

public:
    explicit PageSelection(QObject *parent = nullptr);

    QList<int> pages() const { return m_pages; }
    QList<int> notePages() const;
    QStringList pageIds() const { return m_ids; }
    xofm::libs::library::qml::LibraryFacade *library() const { return m_library; }
    void setLibrary(xofm::libs::library::qml::LibraryFacade *library);
    QString documentId() const { return m_documentId; }
    void setDocumentId(const QString &id);
    bool containsOriginalPages() const { return notePages().size() < m_pages.size(); }
    bool notePageCount() const { return !notePages().isEmpty(); }
    int count() const { return int(m_pages.size()); }
    bool isEmpty() const { return m_pages.isEmpty(); }
    bool singleSelection() const { return m_single; }
    void setSingleSelection(bool on) { m_single = on; }
    bool removeDuplicates() const { return true; } // a selection never holds a page twice
    void setRemoveDuplicates(bool) {}
    bool selectionHasText() const { return false; } // no QML reads it

    Q_INVOKABLE bool isSelected(int pageNumber) const { return m_pages.contains(pageNumber); }
    Q_INVOKABLE void cancelMovePagesAction() { Q_EMIT movePagesActionCancelled(); }

public Q_SLOTS:
    void setPageNumbers(const QList<int> &pages);
    void setPageIds(const QStringList &pageIds);
    void add(int pageNumber);
    void remove(int pageNumber);
    void toggle(int pageNumber);
    void clear() { setPageNumbers({}); }
    void addRange(int from, int to);
    QString groupedSelectionString() const;

Q_SIGNALS:
    void selectionChanged();
    void documentIdChanged();
    void countChanged();
    void selectionHasTextChanged();
    void movePagesActionCancelled();
    void libraryChanged();

private:
    QmlDocumentWrapper *document() const;
    void followPages();

    QList<int> m_pages;   // ascending
    QStringList m_ids;    // the same pages by id, so they can be followed when pages move
    QString m_documentId;
    xofm::libs::library::qml::LibraryFacade *m_library = nullptr;
    bool m_single = false;
};
