#include "pdfmerge.h"

#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QLoggingCategory>
#include <QSaveFile>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

#include <type_traits>

Q_LOGGING_CATEGORY(lcPdfMerge, "rm.pdfmerge")

namespace backend {

namespace {

// PDFium's public C API (only what is used here)
struct FileWrite {
    int version;
    int (*writeBlock)(FileWrite *self, const void *data, unsigned long size);
    QByteArray *out; // ours; PDFium reads only the two fields above
};

struct Pdfium {
    void (*initLibrary)();
    void *(*loadMemDocument)(const void *data, size_t size, const char *password);
    void *(*createNewDocument)();
    void (*closeDocument)(void *doc);
    int (*getPageCount)(void *doc);
    int (*importPagesByIndex)(void *dest, void *src, const int *pages, unsigned long count, int index);
    int (*saveAsCopy)(void *doc, FileWrite *write, unsigned long flags);
};

int writeBlock(FileWrite *self, const void *data, unsigned long size)
{
    self->out->append(static_cast<const char *>(data), qsizetype(size));
    return 1;
}

const Pdfium *pdfium()
{
    static Pdfium api;
    static bool tried = false, loaded = false;
    if (tried)
        return loaded ? &api : nullptr;
    tried = true;
#ifdef Q_OS_WIN
    const QStringList paths{qEnvironmentVariable("RM_PDFIUM_DLL"),
                            QCoreApplication::applicationDirPath() + QStringLiteral("/pdfium.dll"),
                            qEnvironmentVariable("ProgramFiles", QStringLiteral("C:/Program Files"))
                                + QStringLiteral("/reMarkable/pdfium.dll")};
    HMODULE module = nullptr;
    for (const QString &path : paths) {
        if (path.isEmpty() || !QFileInfo::exists(path))
            continue;
        const std::wstring native = QString(path).replace(QLatin1Char('/'), QLatin1Char('\\')).toStdWString();
        module = LoadLibraryExW(native.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (module)
            break;
    }
    if (!module) {
        qCWarning(lcPdfMerge) << "pdfium.dll not found (install the official reMarkable app or set RM_PDFIUM_DLL)";
        return nullptr;
    }
    bool ok = true;
    const auto load = [module, &ok](auto &fn, const char *name) {
        fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(
            reinterpret_cast<void *>(GetProcAddress(module, name)));
        ok = ok && fn;
    };
    load(api.initLibrary, "FPDF_InitLibrary");
    load(api.loadMemDocument, "FPDF_LoadMemDocument64");
    load(api.createNewDocument, "FPDF_CreateNewDocument");
    load(api.closeDocument, "FPDF_CloseDocument");
    load(api.getPageCount, "FPDF_GetPageCount");
    load(api.importPagesByIndex, "FPDF_ImportPagesByIndex");
    load(api.saveAsCopy, "FPDF_SaveAsCopy");
    if (!ok) {
        qCWarning(lcPdfMerge) << "pdfium.dll lacks a needed function";
        return nullptr;
    }
    api.initLibrary();
    loaded = true;
    return &api;
#else
    return nullptr;
#endif
}

QByteArray readAll(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

} // namespace

bool appendPdfPages(const QString &targetPath, const QString &sourcePath, const QList<int> &sourcePages, int *firstNew)
{
    const Pdfium *api = pdfium();
    if (!api || sourcePages.isEmpty())
        return false;
    // loaded from memory, so no handle stays open on a file we are about to replace
    const QByteArray sourceBytes = readAll(sourcePath);
    const bool exists = QFileInfo::exists(targetPath);
    const QByteArray targetBytes = exists ? readAll(targetPath) : QByteArray();
    if (sourceBytes.isEmpty() || (exists && targetBytes.isEmpty()))
        return false;
    // a password-protected file fails to load here, which keeps its content protected
    void *src = api->loadMemDocument(sourceBytes.constData(), size_t(sourceBytes.size()), nullptr);
    void *dst = exists ? api->loadMemDocument(targetBytes.constData(), size_t(targetBytes.size()), nullptr)
                       : api->createNewDocument();
    QByteArray out;
    int before = 0;
    bool ok = src && dst;
    if (ok) {
        const int sourceCount = api->getPageCount(src);
        for (int p : sourcePages)
            ok = ok && p >= 0 && p < sourceCount;
    }
    if (ok) {
        before = api->getPageCount(dst);
        ok = api->importPagesByIndex(dst, src, sourcePages.constData(), (unsigned long)sourcePages.size(), before)
             && api->getPageCount(dst) == before + sourcePages.size();
    }
    if (ok) {
        FileWrite w{1, &writeBlock, &out};
        ok = api->saveAsCopy(dst, &w, 2 /* FPDF_NO_INCREMENTAL */) && !out.isEmpty();
    }
    if (dst)
        api->closeDocument(dst);
    if (src)
        api->closeDocument(src);
    if (!ok) {
        qCWarning(lcPdfMerge) << "could not copy pages from" << sourcePath << "to" << targetPath;
        return false;
    }
    QSaveFile f(targetPath);
    if (!f.open(QIODevice::WriteOnly) || f.write(out) != out.size() || !f.commit()) {
        qCWarning(lcPdfMerge) << "cannot write" << targetPath << f.errorString();
        return false;
    }
    if (firstNew)
        *firstNew = before;
    return true;
}

} // namespace backend
