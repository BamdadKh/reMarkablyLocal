// Copying PDF pages from one file into another, for pages that move between documents.
#pragma once

#include <QList>
#include <QString>

namespace backend {

// Appends the given pages (0-based) of sourcePath to targetPath, which is created when missing.
// *firstNew receives the index the first appended page got. Uses PDFium from the official
// reMarkable app (RM_PDFIUM_DLL overrides). On failure the target is left untouched.
bool appendPdfPages(const QString &targetPath, const QString &sourcePath, const QList<int> &sourcePages, int *firstNew);

} // namespace backend
