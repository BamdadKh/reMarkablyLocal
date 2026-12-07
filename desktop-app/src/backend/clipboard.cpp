#include "clipboard.h"

#include <QClipboard>
#include <QGuiApplication>

Clipboard::Clipboard(QObject *parent) : QObject(parent)
{
    if (auto *cb = QGuiApplication::clipboard())
        connect(cb, &QClipboard::dataChanged, this, &Clipboard::systemClipboardDataChanged);
}

void Clipboard::setItems(const QVariant &v)
{
    m_items = v;
    Q_EMIT itemsChanged();
    if (hasItems())
        setLastCopiedType(Items);
}

bool Clipboard::hasText() const
{
    auto *cb = QGuiApplication::clipboard();
    return cb && !cb->text().isEmpty();
}

QString Clipboard::textString() const
{
    auto *cb = QGuiApplication::clipboard();
    return cb ? cb->text() : QString();
}

void Clipboard::setTextFromString(const QString &string)
{
    if (auto *cb = QGuiApplication::clipboard())
        cb->setText(string);
    setLastCopiedType(Text);
    Q_EMIT textChanged();
}

void Clipboard::setLastCopiedType(int v)
{
    if (m_last == v)
        return;
    m_last = v;
    Q_EMIT lastCopiedTypeChanged();
}

void Clipboard::setImagePastingEnabled(bool v)
{
    if (m_images == v)
        return;
    m_images = v;
    Q_EMIT imagePastingEnabledChanged();
}

void Clipboard::systemClipboardDataChanged()
{
    // text copied outside the app wins over older items
    if (hasText())
        setLastCopiedType(Text);
    Q_EMIT textChanged();
}
