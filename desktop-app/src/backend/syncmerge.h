// Deterministic three-way merge of one synced file that changed both here and on the server.
#pragma once
#include <QByteArray>
#include <QString>

namespace backend {

// False for files that cannot be combined (a document's PDF or EPUB). Everything else always merges:
// the result depends only on the three inputs.
bool canMergeSyncedFile(const QString &name);
// base is empty when the last synced version is unknown. local/remote are both present.
QByteArray mergeSyncedFile(const QString &name, const QByteArray &base, const QByteArray &local, const QByteArray &remote);

} // namespace backend
