// Real Clipboard global: holds copied scene items (see SceneController::cloneSelectedItems) and text.
#pragma once
#include <QImage>
#include <QObject>
#include <QVariant>

class Clipboard : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool hasItems READ hasItems NOTIFY itemsChanged)
    Q_PROPERTY(QVariant items READ items WRITE setItems NOTIFY itemsChanged)
    Q_PROPERTY(bool hasText READ hasText NOTIFY textChanged)
    Q_PROPERTY(QVariant text READ text WRITE setText NOTIFY textChanged)
    Q_PROPERTY(int lastCopiedType READ lastCopiedType WRITE setLastCopiedType NOTIFY lastCopiedTypeChanged)
    Q_PROPERTY(bool imagePastingEnabled READ imagePastingEnabled WRITE setImagePastingEnabled NOTIFY imagePastingEnabledChanged)

public:
    enum Action { None = 0, Copy = 1, Cut = 2, Move = 3 };
    Q_ENUM(Action)
    enum LastCopy { Text = 0, Items = 1 };
    Q_ENUM(LastCopy)

    Q_INVOKABLE explicit Clipboard(QObject *parent = nullptr);
    bool hasItems() const { return m_items.isValid() && !m_items.toMap().isEmpty(); }
    QVariant items() const { return m_items; }
    void setItems(const QVariant &v);
    bool hasText() const;
    QVariant text() const; // a QImage when a picture, and no text, was copied
    void setText(const QVariant &v) { setTextFromString(v.toString()); }
    int lastCopiedType() const { return m_last; }
    void setLastCopiedType(int v);
    bool imagePastingEnabled() const { return m_images; }
    QImage image() const; // null unless a picture is what can be pasted
    void setImagePastingEnabled(bool v);
public Q_SLOTS:
    void systemClipboardDataChanged();
public:
    Q_INVOKABLE QString textString() const;
    Q_INVOKABLE void setTextFromString(const QString &string);

Q_SIGNALS:
    void itemsChanged();
    void textChanged();
    void lastCopiedTypeChanged();
    void imagePastingEnabledChanged();

private:
    QVariant m_items;
    int m_last = Text;
    bool m_images = true;
};
