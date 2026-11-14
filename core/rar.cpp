// rar.cpp — RAR listing and extraction for the manager's importer (bd2ml_rar_list / bd2ml_rar_extract, bd2ml.h), on
// RARLAB's UnRAR used as a library (core/unrar, -DRARDLL -DSILENT; licence in core/unrar/license.txt). Same contract
// and error codes as the 7z calls. The UnRAR licence asks for its terms in the source of the package that uses it:
//
//   UnRAR source code may be used in any software to handle RAR archives without limitations free of charge, but
//   cannot be used to develop RAR (WinRAR) compatible archiver and to re-create RAR compression algorithm, which is
//   proprietary. Distribution of modified UnRAR source code in separate form or as a part of other software is
//   permitted, provided that full text of this paragraph, starting from "UnRAR source code" words, is included in
//   license, or in documentation if license is not available, and in source code comments of resulting package.
//
// UnRAR never writes a file itself here: every entry is processed in RAR_TEST mode (UnRAR verifies the CRC) and the
// unpacked bytes arrive through the UCM_PROCESSDATA callback, which writes them to a path this file has built and
// checked (relative, no "..", no drive letter, no control characters). Links and file references are skipped,
// multi-volume sets and password-protected archives (file data or headers) are refused, and UnRAR's own allocation
// limit (MaxAllocate) keeps a huge dictionary from taking the game down.
#include "bd2ml.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdarg>
#include <cerrno>
#include <cwchar>
#include <sys/stat.h>
#include <unistd.h>
#include "unrar/rar.hpp"   // os.hpp typedefs (HANDLE, UINT, LPARAM) + dll.hpp (RARDLL is defined for this file)

#define PATH_CAP 1024
#define RAR_MAX_ALLOC_MIB 768u   // dictionary + buffers UnRAR may allocate (ERAR_LARGE_DICT above it)

struct rctx { FILE *out; bool need_password, volume, io, large_dict; unsigned long long written; };

static void seterr(char *err, size_t cap, const char *fmt, ...) {
    if (!err || !cap) return;
    va_list ap; va_start(ap, fmt); vsnprintf(err, cap, fmt, ap); va_end(ap);
}
static int CALLBACK rar_cb(UINT msg, LPARAM user, LPARAM p1, LPARAM p2) {
    rctx *c = (rctx *)user;
    switch (msg) {
        case UCM_CHANGEVOLUME: case UCM_CHANGEVOLUMEW: c->volume = true; return -1;
        case UCM_NEEDPASSWORD: case UCM_NEEDPASSWORDW: c->need_password = true; return -1;
        case UCM_LARGEDICT: c->large_dict = true; return -1;
        case UCM_PROCESSDATA:
            if (c->out && p2 > 0) {
                if (fwrite((const void *)p1, 1, (size_t)p2, c->out) != (size_t)p2) { c->io = true; return -1; }
                c->written += (unsigned long long)p2;
            }
            return 1;
        default: return 0;
    }
}
static int map_err(int e, const char *what, const rctx *c, char *err, size_t cap) {
    if (c && c->need_password) { seterr(err, cap, "%s: password-protected archive", what); return BD2ML_7Z_ENCRYPTED; }
    if (c && c->volume) { seterr(err, cap, "%s: multi-volume archive (only single files are supported)", what); return BD2ML_7Z_UNSUPPORTED; }
    if (c && c->io) { seterr(err, cap, "%s: cannot write: %s", what, strerror(errno)); return BD2ML_7Z_IO; }
    if (c && c->large_dict) { seterr(err, cap, "%s: dictionary larger than %u MiB; repack with a smaller dictionary (-md=256m) or as .zip", what, RAR_MAX_ALLOC_MIB); return BD2ML_7Z_TOO_LARGE; }
    switch (e) {
        case ERAR_SUCCESS: return BD2ML_7Z_OK;
        case ERAR_MISSING_PASSWORD: case ERAR_BAD_PASSWORD: seterr(err, cap, "%s: password-protected archive", what); return BD2ML_7Z_ENCRYPTED;
        case ERAR_BAD_DATA: seterr(err, cap, "%s: damaged data (checksum error)", what); return BD2ML_7Z_CRC;
        case ERAR_BAD_ARCHIVE: case ERAR_UNKNOWN_FORMAT: seterr(err, cap, "%s: not a RAR archive (or truncated)", what); return BD2ML_7Z_NOT_7Z;
        case ERAR_EOPEN: seterr(err, cap, "%s: cannot open the archive", what); return BD2ML_7Z_OPEN;
        case ERAR_NO_MEMORY: seterr(err, cap, "%s: out of memory", what); return BD2ML_7Z_MEMORY;
        case ERAR_EREAD: seterr(err, cap, "%s: read error (truncated archive?)", what); return BD2ML_7Z_IO;
        case ERAR_LARGE_DICT: case ERAR_USER_LIMIT: seterr(err, cap, "%s: dictionary larger than %u MiB; repack with a smaller dictionary (-md=256m) or as .zip", what, RAR_MAX_ALLOC_MIB); return BD2ML_7Z_TOO_LARGE;
        case ERAR_EREFERENCE: seterr(err, cap, "%s: file references are not supported", what); return BD2ML_7Z_UNSUPPORTED;
        default: seterr(err, cap, "%s: UnRAR error %d", what, e); return BD2ML_7Z_OPEN;
    }
}
// wchar_t (UTF-32 on Apple platforms) entry name -> UTF-8, '\\' -> '/', then the safety rules. Returns false if unsafe.
static bool rar_name(const wchar_t *w, char *out, char *err, size_t cap) {
    size_t o = 0;
    for (size_t k = 0; w[k]; k++) {
        unsigned cp = (unsigned)w[k];
        if (cp == '\\') cp = '/';
        if (cp < 0x20 || cp == 0x7F) { seterr(err, cap, "control character in an entry name"); return false; }
        char b[4]; int n;
        if (cp < 0x80) { b[0] = (char)cp; n = 1; }
        else if (cp < 0x800) { b[0] = (char)(0xC0 | (cp >> 6)); b[1] = (char)(0x80 | (cp & 0x3F)); n = 2; }
        else if (cp < 0x10000) { b[0] = (char)(0xE0 | (cp >> 12)); b[1] = (char)(0x80 | ((cp >> 6) & 0x3F)); b[2] = (char)(0x80 | (cp & 0x3F)); n = 3; }
        else { b[0] = (char)(0xF0 | (cp >> 18)); b[1] = (char)(0x80 | ((cp >> 12) & 0x3F)); b[2] = (char)(0x80 | ((cp >> 6) & 0x3F)); b[3] = (char)(0x80 | (cp & 0x3F)); n = 4; }
        if (o + (size_t)n + 1 >= PATH_CAP) { seterr(err, cap, "entry name too long"); return false; }
        memcpy(out + o, b, (size_t)n); o += (size_t)n;
    }
    out[o] = 0;
    while (o && out[o - 1] == '/') out[--o] = 0;   // directory entries may carry a trailing separator
    if (o == 0 || out[0] == '/' || (o >= 2 && out[1] == ':')) { seterr(err, cap, "absolute path '%s'", out); return false; }
    for (char *p = out; *p; ) {
        char *q = strchr(p, '/'); size_t cl = q ? (size_t)(q - p) : strlen(p);
        if (cl == 0 || (cl == 1 && p[0] == '.') || (cl == 2 && p[0] == '.' && p[1] == '.')) { seterr(err, cap, "unsafe path '%s'", out); return false; }
        if (!q) break; p = q + 1;
    }
    return true;
}
static int mkdir_p(const char *path) {
    char buf[PATH_CAP * 2 + 1]; size_t n = strlen(path); if (n >= sizeof buf) return -1;
    memcpy(buf, path, n + 1);
    for (size_t k = 1; k <= n; k++) if (buf[k] == '/' || buf[k] == 0) { char ch = buf[k]; buf[k] = 0; if (mkdir(buf, 0755) != 0 && errno != EEXIST) return -1; buf[k] = ch; }
    return 0;
}
static void utf8_to_wide(const char *s, wchar_t *w, size_t cap) {   // for ArcNameW; invalid bytes become U+FFFD
    size_t o = 0; const unsigned char *p = (const unsigned char *)s;
    while (*p && o + 1 < cap) {
        unsigned cp, n;
        if (*p < 0x80) { cp = *p; n = 1; } else if ((*p & 0xE0) == 0xC0) { cp = *p & 0x1F; n = 2; } else if ((*p & 0xF0) == 0xE0) { cp = *p & 0x0F; n = 3; } else if ((*p & 0xF8) == 0xF0) { cp = *p & 0x07; n = 4; } else { cp = 0xFFFD; n = 1; }
        for (unsigned k = 1; k < n; k++) { if ((p[k] & 0xC0) != 0x80) { cp = 0xFFFD; n = k; break; } cp = (cp << 6) | (p[k] & 0x3F); }
        w[o++] = (wchar_t)cp; p += n;
    }
    w[o] = 0;
}
static HANDLE rar_open(const char *path, unsigned mode, rctx *c, int *rc, char *err, size_t cap) {
    static wchar_t wpath[PATH_CAP * 2]; static char cpath[PATH_CAP * 2];   // UnRAR keeps the pointers for the handle's life
    snprintf(cpath, sizeof cpath, "%s", path); utf8_to_wide(path, wpath, PATH_CAP * 2);
    RAROpenArchiveDataEx od; memset(&od, 0, sizeof od);
    od.ArcName = cpath; od.ArcNameW = wpath; od.OpenMode = mode; od.Callback = rar_cb; od.UserData = (LPARAM)c; od.MaxAllocate = RAR_MAX_ALLOC_MIB;
    HANDLE h = RAROpenArchiveEx(&od);
    if (!h || od.OpenResult != ERAR_SUCCESS) { *rc = map_err(od.OpenResult ? (int)od.OpenResult : ERAR_EOPEN, "open", c, err, cap); if (h) RARCloseArchive(h); return NULL; }
    if (od.Flags & ROADF_VOLUME) { seterr(err, cap, "open: multi-volume archive (only single files are supported)"); *rc = BD2ML_7Z_UNSUPPORTED; RARCloseArchive(h); return NULL; }
    return h;
}

extern "C" int bd2ml_rar_list(const char *archive, bd2ml_7z_entry_fn fn, void *ctx, char *err, size_t errcap) {
    if (err && errcap) err[0] = 0;
    rctx c; memset(&c, 0, sizeof c); int rc = 0;
    HANDLE h = rar_open(archive, RAR_OM_LIST, &c, &rc, err, errcap); if (!h) return rc;
    RARHeaderDataEx *hd = (RARHeaderDataEx *)calloc(1, sizeof *hd); char name[PATH_CAP];
    if (!hd) { RARCloseArchive(h); seterr(err, errcap, "out of memory"); return BD2ML_7Z_MEMORY; }
    for (;;) {
        memset(hd, 0, sizeof *hd);
        int r = RARReadHeaderEx(h, hd);
        if (r == ERAR_END_ARCHIVE) break;
        if (r != ERAR_SUCCESS) { rc = map_err(r, "header", &c, err, errcap); break; }
        if (hd->Flags & (RHDF_SPLITBEFORE | RHDF_SPLITAFTER)) { seterr(err, errcap, "multi-volume archive (only single files are supported)"); rc = BD2ML_7Z_UNSUPPORTED; break; }
        if (hd->Flags & RHDF_ENCRYPTED) { seterr(err, errcap, "password-protected archive"); rc = BD2ML_7Z_ENCRYPTED; break; }
        if (hd->RedirType == 0) {   // links and file references are skipped
            if (!rar_name(hd->FileNameW, name, err, errcap)) { rc = BD2ML_7Z_UNSAFE_PATH; break; }
            unsigned long long size = ((unsigned long long)hd->UnpSizeHigh << 32) | hd->UnpSize;
            if (fn) fn(name, size, (hd->Flags & RHDF_DIRECTORY) != 0, ctx);
        }
        r = RARProcessFileW(h, RAR_SKIP, NULL, NULL);
        if (r != ERAR_SUCCESS) { rc = map_err(r, "skip", &c, err, errcap); break; }
    }
    free(hd); RARCloseArchive(h);
    return rc;
}

struct sum_t { unsigned long long total; };
static void sum_entry(const char *, unsigned long long size, bool is_dir, void *ctx) { if (!is_dir) ((sum_t *)ctx)->total += size; }

extern "C" int bd2ml_rar_extract(const char *archive, const char *dest_dir, unsigned long long max_total, bd2ml_7z_entry_fn progress, void *ctx, char *err, size_t errcap) {
    if (err && errcap) err[0] = 0;
    if (!dest_dir || !*dest_dir || strlen(dest_dir) + 2 >= PATH_CAP) { seterr(err, errcap, "bad destination"); return BD2ML_7Z_IO; }
    // pass 1: every name checked, sizes summed — nothing is written when this fails
    sum_t sum = {0}; int rc = bd2ml_rar_list(archive, sum_entry, &sum, err, errcap); if (rc) return rc;
    if (max_total && sum.total > max_total) { seterr(err, errcap, "unpacked size %llu MiB exceeds the limit of %llu MiB", sum.total >> 20, max_total >> 20); return BD2ML_7Z_TOO_LARGE; }
    if (mkdir_p(dest_dir) != 0) { seterr(err, errcap, "cannot create %s: %s", dest_dir, strerror(errno)); return BD2ML_7Z_IO; }
    // pass 2: extract through the data callback
    rctx c; memset(&c, 0, sizeof c);
    HANDLE h = rar_open(archive, RAR_OM_EXTRACT, &c, &rc, err, errcap); if (!h) return rc;
    RARHeaderDataEx *hd = (RARHeaderDataEx *)calloc(1, sizeof *hd); char name[PATH_CAP], full[PATH_CAP * 2];
    if (!hd) { RARCloseArchive(h); seterr(err, errcap, "out of memory"); return BD2ML_7Z_MEMORY; }
    for (;;) {
        memset(hd, 0, sizeof *hd);
        int r = RARReadHeaderEx(h, hd);
        if (r == ERAR_END_ARCHIVE) break;
        if (r != ERAR_SUCCESS) { rc = map_err(r, "header", &c, err, errcap); break; }
        bool dir = (hd->Flags & RHDF_DIRECTORY) != 0, skip = hd->RedirType != 0;
        if (!skip && !rar_name(hd->FileNameW, name, err, errcap)) { rc = BD2ML_7Z_UNSAFE_PATH; break; }
        if (skip || dir) {
            if (dir) { snprintf(full, sizeof full, "%s/%s", dest_dir, name); if (mkdir_p(full) != 0) { seterr(err, errcap, "cannot create %s: %s", name, strerror(errno)); rc = BD2ML_7Z_IO; break; } }
            r = RARProcessFileW(h, RAR_SKIP, NULL, NULL);
            if (r != ERAR_SUCCESS) { rc = map_err(r, name, &c, err, errcap); break; }
            continue;
        }
        snprintf(full, sizeof full, "%s/%s", dest_dir, name);
        char *slash = strrchr(full, '/');
        if (slash && slash > full) { *slash = 0; if (mkdir_p(full) != 0) { seterr(err, errcap, "cannot create folder for %s: %s", name, strerror(errno)); rc = BD2ML_7Z_IO; break; } *slash = '/'; }
        c.out = fopen(full, "wb"); c.written = 0;
        if (!c.out) { seterr(err, errcap, "cannot write %s: %s", name, strerror(errno)); rc = BD2ML_7Z_IO; break; }
        r = RARProcessFileW(h, RAR_TEST, NULL, NULL);   // UnRAR checks the CRC; the bytes come through rar_cb
        bool closed_ok = fclose(c.out) == 0; c.out = NULL;
        if (r != ERAR_SUCCESS) { rc = map_err(r, name, &c, err, errcap); break; }
        if (!closed_ok) { seterr(err, errcap, "cannot write %s: %s", name, strerror(errno)); rc = BD2ML_7Z_IO; break; }
        if (progress) progress(name, c.written, false, ctx);
    }
    free(hd); RARCloseArchive(h);
    return rc;
}
