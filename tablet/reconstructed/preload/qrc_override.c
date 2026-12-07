// qrc_override.c - LD_PRELOAD shim for xochitl (reMarkable tablet UI).
//
// xochitl embeds its whole QML UI as Qt resources. Each embedded resource blob is
// registered at static-init time through qRegisterResourceData(). Qt resolves a
// qrc:/ path by walking the registered roots IN REGISTRATION ORDER and taking the
// first match, so if we register our own .rcc before the first built-in blob, every
// file it contains overrides the original, and everything else falls through to the
// stock resources.
//
// Build:  device/reconstructed/build.sh   (zig cc, aarch64-linux-gnu)
// Use:    LD_PRELOAD=/home/root/.local/share/localremarkable/qrc_override.so
//         RM_QRC_OVERRIDE=/home/root/.local/share/localremarkable/override.rcc   (default shown)
// Install/uninstall: device/deploy/deploy-ui.sh / revert-ui.sh
//
// No Qt headers needed: we only forward to Qt's C++ symbol through dlsym(RTLD_NEXT).
#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define QREG_SYM "_Z21qRegisterResourceDataiPKhS0_S0_"   // bool qRegisterResourceData(int, const uchar*, const uchar*, const uchar*)
#define DEFAULT_RCC "/home/root/.local/share/localremarkable/override.rcc"

typedef bool (*qreg_fn)(int, const unsigned char *, const unsigned char *, const unsigned char *);

static qreg_fn real_qreg;
static int done;

static uint32_t be32(const unsigned char *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

static void register_override(void)
{
    const char *path = getenv("RM_QRC_OVERRIDE");
    if (!path || !*path) path = DEFAULT_RCC;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) { fprintf(stderr, "[qrc_override] no override at %s, running stock UI\n", path); return; }
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < 20) { close(fd); return; }
    // mapping stays alive for the life of the process (Qt keeps pointers into it)
    const unsigned char *m = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (m == MAP_FAILED || memcmp(m, "qres", 4) != 0) { fprintf(stderr, "[qrc_override] %s is not an .rcc\n", path); return; }
    uint32_t ver = be32(m + 4), tree = be32(m + 8), data = be32(m + 12), names = be32(m + 16);
    if (ver < 1 || ver > 3 || tree >= st.st_size || data >= st.st_size || names >= st.st_size) {
        fprintf(stderr, "[qrc_override] bad .rcc header\n"); return;
    }
    bool ok = real_qreg((int)ver, m + tree, m + names, m + data);
    fprintf(stderr, "[qrc_override] registered %s (v%u, %lld bytes): %s\n", path, ver, (long long)st.st_size, ok ? "ok" : "FAILED");
}

bool _Z21qRegisterResourceDataiPKhS0_S0_(int version, const unsigned char *tree, const unsigned char *name, const unsigned char *data)
{
    if (!real_qreg) real_qreg = (qreg_fn)dlsym(RTLD_NEXT, QREG_SYM);
    if (!real_qreg) { fprintf(stderr, "[qrc_override] cannot find Qt's qRegisterResourceData\n"); return false; }
    if (!done) { done = 1; register_override(); }   // ours goes first => wins lookups
    return real_qreg(version, tree, name, data);
}
