// sevenzip.c — 7z listing and extraction for the manager's importer (bd2ml_7z_list / bd2ml_7z_extract, bd2ml.h).
// Built on the LZMA SDK in core/lzma (the loop of the SDK's Util/7z/7zMain.c without its Windows parts). Independent
// of the rest of the loader so the regression test links it with core/lzma only.
//
// What is checked before anything is written: every entry name is converted from UTF-16, '\'-separated names are
// accepted as '/'-separated, and a name that is absolute, has a drive letter, a "..", an empty or "." component or a
// control character fails the whole call (BD2ML_7Z_UNSAFE_PATH). Password-protected archives are recognised by the
// AES coder in a folder (BD2ML_7Z_ENCRYPTED); an archive whose header itself is encrypted cannot be told apart from
// an unsupported method and is reported as BD2ML_7Z_UNSUPPORTED with a message naming both. The SDK decodes a whole
// solid block into memory, so a block above BD2ML_7Z_MAX_BLOCK is refused (BD2ML_7Z_TOO_LARGE) with a hint to repack.
#include "bd2ml.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <errno.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>
#include "lzma/7z.h"
#include "lzma/7zAlloc.h"
#include "lzma/7zCrc.h"
#include "lzma/7zFile.h"

#define SZ_IN_BUF ((size_t)1 << 18)
#define K_AES 0x06F10701u
#define BD2ML_7Z_MAX_BLOCK ((unsigned long long)512 << 20)   // largest solid block decoded in memory
#define PATH_CAP 1024

static const ISzAlloc g_Alloc = { SzAlloc, SzFree };
typedef struct {
    CFileInStream in; CLookToRead2 look; CSzArEx db; ISzAlloc alloc, allocTemp; bool file_open, db_open;
} szctx_t;

static void seterr(char *err, size_t cap, const char *fmt, ...) {
    if (!err || !cap) return;
    va_list ap; va_start(ap, fmt); vsnprintf(err, cap, fmt, ap); va_end(ap);
}
static pthread_once_t g_crc_once = PTHREAD_ONCE_INIT;
static void crc_init(void) { CrcGenerateTable(); }

static int map_res(SRes r, const char *what, char *err, size_t cap) {
    switch (r) {
        case SZ_OK: return BD2ML_7Z_OK;
        case SZ_ERROR_UNSUPPORTED: seterr(err, cap, "%s: password-protected (encrypted file names) or an unsupported compression method", what); return BD2ML_7Z_UNSUPPORTED;
        case SZ_ERROR_MEM: seterr(err, cap, "%s: out of memory", what); return BD2ML_7Z_MEMORY;
        case SZ_ERROR_CRC: seterr(err, cap, "%s: CRC mismatch (damaged archive)", what); return BD2ML_7Z_CRC;
        case SZ_ERROR_DATA: seterr(err, cap, "%s: damaged compressed data", what); return BD2ML_7Z_CRC;
        case SZ_ERROR_NO_ARCHIVE: case SZ_ERROR_ARCHIVE: seterr(err, cap, "%s: not a 7z archive (or truncated)", what); return BD2ML_7Z_NOT_7Z;
        case SZ_ERROR_INPUT_EOF: case SZ_ERROR_READ: seterr(err, cap, "%s: read error (truncated archive?)", what); return BD2ML_7Z_IO;
        default: seterr(err, cap, "%s: LZMA SDK error %d", what, (int)r); return BD2ML_7Z_OPEN;
    }
}

static void sz_close(szctx_t *c) {
    if (c->db_open) { SzArEx_Free(&c->db, &c->alloc); c->db_open = false; }
    if (c->look.buf) { ISzAlloc_Free(&c->alloc, c->look.buf); c->look.buf = NULL; }
    if (c->file_open) { File_Close(&c->in.file); c->file_open = false; }
}
static int sz_open(szctx_t *c, const char *path, char *err, size_t cap) {
    memset(c, 0, sizeof *c);
    c->alloc = g_Alloc; c->allocTemp = g_Alloc;
    pthread_once(&g_crc_once, crc_init);
    File_Construct(&c->in.file);
    if (InFile_Open(&c->in.file, path) != 0) { seterr(err, cap, "cannot open the archive: %s", strerror(errno)); return BD2ML_7Z_OPEN; }
    c->file_open = true;
    FileInStream_CreateVTable(&c->in);
    LookToRead2_CreateVTable(&c->look, False);
    c->look.buf = (Byte *)ISzAlloc_Alloc(&c->alloc, SZ_IN_BUF);
    if (!c->look.buf) { sz_close(c); seterr(err, cap, "out of memory"); return BD2ML_7Z_MEMORY; }
    c->look.bufSize = SZ_IN_BUF; c->look.realStream = &c->in.vt; LookToRead2_INIT(&c->look)
    SzArEx_Init(&c->db); c->db_open = true;
    SRes r = SzArEx_Open(&c->db, &c->look.vt, &c->alloc, &c->allocTemp);
    if (r != SZ_OK) { int e = map_res(r, "open", err, cap); sz_close(c); return e; }
    return BD2ML_7Z_OK;
}

// Any folder (solid block) coded with AES = password-protected.
static bool sz_has_aes(const CSzArEx *db) {
    const CSzAr *ar = &db->db;
    for (UInt32 fi = 0; fi < ar->NumFolders; fi++) {
        CSzFolder f; CSzData sd;
        sd.Data = ar->CodersData + ar->FoCodersOffsets[fi];
        sd.Size = ar->FoCodersOffsets[fi + 1] - ar->FoCodersOffsets[fi];
        if (SzGetNextFolderItem(&f, &sd) != SZ_OK) continue;
        for (UInt32 k = 0; k < f.NumCoders; k++) if (f.Coders[k].MethodID == K_AES) return true;
    }
    return false;
}

// UTF-16 entry name -> UTF-8, '\\' -> '/'. Returns false when the name is unsafe. `out` is PATH_CAP bytes.
static bool sz_name(const CSzArEx *db, size_t i, UInt16 *tmp, size_t tmpcap, char *out, char *err, size_t cap) {
    size_t len = SzArEx_GetFileNameUtf16(db, i, NULL);
    if (len > tmpcap) { seterr(err, cap, "entry %zu: name too long", i); return false; }
    SzArEx_GetFileNameUtf16(db, i, tmp);
    size_t o = 0;
    for (size_t k = 0; k + 1 < len; k++) {   // len includes the terminating 0
        unsigned cp = tmp[k];
        if (cp >= 0xD800 && cp <= 0xDBFF && k + 2 < len && tmp[k + 1] >= 0xDC00 && tmp[k + 1] <= 0xDFFF) { cp = 0x10000 + ((cp - 0xD800) << 10) + (tmp[k + 1] - 0xDC00); k++; }
        if (cp == '\\') cp = '/';
        if (cp < 0x20 || cp == 0x7F) { seterr(err, cap, "entry %zu: control character in name", i); return false; }
        char b[4]; int n;
        if (cp < 0x80) { b[0] = (char)cp; n = 1; }
        else if (cp < 0x800) { b[0] = (char)(0xC0 | (cp >> 6)); b[1] = (char)(0x80 | (cp & 0x3F)); n = 2; }
        else if (cp < 0x10000) { b[0] = (char)(0xE0 | (cp >> 12)); b[1] = (char)(0x80 | ((cp >> 6) & 0x3F)); b[2] = (char)(0x80 | (cp & 0x3F)); n = 3; }
        else { b[0] = (char)(0xF0 | (cp >> 18)); b[1] = (char)(0x80 | ((cp >> 12) & 0x3F)); b[2] = (char)(0x80 | ((cp >> 6) & 0x3F)); b[3] = (char)(0x80 | (cp & 0x3F)); n = 4; }
        if (o + (size_t)n + 1 >= PATH_CAP) { seterr(err, cap, "entry %zu: name too long", i); return false; }
        memcpy(out + o, b, (size_t)n); o += (size_t)n;
    }
    out[o] = 0;
    // safety: relative, no drive letter, no "..", "." or empty components
    if (o == 0 || out[0] == '/' || (o >= 2 && out[1] == ':')) { seterr(err, cap, "entry %zu: absolute path '%s'", i, out); return false; }
    for (char *p = out; *p; ) {
        char *q = strchr(p, '/'); size_t cl = q ? (size_t)(q - p) : strlen(p);
        if (cl == 0 || (cl == 1 && p[0] == '.') || (cl == 2 && p[0] == '.' && p[1] == '.')) { seterr(err, cap, "entry %zu: unsafe path '%s'", i, out); return false; }
        if (!q) break; p = q + 1;
    }
    return true;
}

static int mkdir_p(const char *path) {
    char buf[PATH_CAP + 1]; size_t n = strlen(path); if (n >= sizeof buf) return -1;
    memcpy(buf, path, n + 1);
    for (size_t k = 1; k <= n; k++) {
        if (buf[k] == '/' || buf[k] == 0) {
            char c = buf[k]; buf[k] = 0;
            if (mkdir(buf, 0755) != 0 && errno != EEXIST) return -1;
            buf[k] = c;
        }
    }
    return 0;
}

int bd2ml_7z_list(const char *archive, bd2ml_7z_entry_fn fn, void *ctx, char *err, size_t errcap) {
    if (err && errcap) err[0] = 0;
    szctx_t c; int rc = sz_open(&c, archive, err, errcap); if (rc) return rc;
    if (sz_has_aes(&c.db)) { seterr(err, errcap, "password-protected archive"); sz_close(&c); return BD2ML_7Z_ENCRYPTED; }
    size_t tmpcap = 4096; UInt16 *tmp = malloc(tmpcap * sizeof *tmp); char name[PATH_CAP];
    if (!tmp) { sz_close(&c); seterr(err, errcap, "out of memory"); return BD2ML_7Z_MEMORY; }
    for (UInt32 i = 0; i < c.db.NumFiles && rc == 0; i++) {
        if (!sz_name(&c.db, i, tmp, tmpcap, name, err, errcap)) { rc = BD2ML_7Z_UNSAFE_PATH; break; }
        if (fn) fn(name, (unsigned long long)SzArEx_GetFileSize(&c.db, i), SzArEx_IsDir(&c.db, i) != 0, ctx);
    }
    free(tmp); sz_close(&c);
    return rc;
}

int bd2ml_7z_extract(const char *archive, const char *dest_dir, unsigned long long max_total, bd2ml_7z_entry_fn progress, void *ctx, char *err, size_t errcap) {
    if (err && errcap) err[0] = 0;
    if (!dest_dir || !*dest_dir || strlen(dest_dir) + 2 >= PATH_CAP) { seterr(err, errcap, "bad destination"); return BD2ML_7Z_IO; }
    szctx_t c; int rc = sz_open(&c, archive, err, errcap); if (rc) return rc;
    if (sz_has_aes(&c.db)) { seterr(err, errcap, "password-protected archive"); sz_close(&c); return BD2ML_7Z_ENCRYPTED; }
    size_t tmpcap = 4096; UInt16 *tmp = malloc(tmpcap * sizeof *tmp); char name[PATH_CAP], full[PATH_CAP * 2];
    if (!tmp) { sz_close(&c); seterr(err, errcap, "out of memory"); return BD2ML_7Z_MEMORY; }
    // pass 1: names, sizes, block sizes — nothing is written when any of them fails
    unsigned long long total = 0;
    for (UInt32 i = 0; i < c.db.NumFiles; i++) {
        if (!sz_name(&c.db, i, tmp, tmpcap, name, err, errcap)) { rc = BD2ML_7Z_UNSAFE_PATH; break; }
        if (!SzArEx_IsDir(&c.db, i)) total += (unsigned long long)SzArEx_GetFileSize(&c.db, i);
    }
    if (!rc && max_total && total > max_total) { seterr(err, errcap, "unpacked size %llu MiB exceeds the limit of %llu MiB", total >> 20, max_total >> 20); rc = BD2ML_7Z_TOO_LARGE; }
    for (UInt32 fi = 0; !rc && fi < c.db.db.NumFolders; fi++) {
        unsigned long long bs = (unsigned long long)SzAr_GetFolderUnpackSize(&c.db.db, fi);
        if (bs > BD2ML_7Z_MAX_BLOCK) { seterr(err, errcap, "a solid block of %llu MiB is too large to unpack in memory; repack with smaller solid blocks (7-Zip: -ms=64m) or as .zip", bs >> 20); rc = BD2ML_7Z_TOO_LARGE; }
    }
    if (!rc && mkdir_p(dest_dir) != 0) { seterr(err, errcap, "cannot create %s: %s", dest_dir, strerror(errno)); rc = BD2ML_7Z_IO; }
    // pass 2: extract
    UInt32 blockIndex = 0xFFFFFFFF; Byte *outBuffer = NULL; size_t outBufferSize = 0;
    for (UInt32 i = 0; !rc && i < c.db.NumFiles; i++) {
        sz_name(&c.db, i, tmp, tmpcap, name, NULL, 0);
        snprintf(full, sizeof full, "%s/%s", dest_dir, name);
        bool dir = SzArEx_IsDir(&c.db, i) != 0;
        if (dir) { if (mkdir_p(full) != 0) { seterr(err, errcap, "cannot create %s: %s", name, strerror(errno)); rc = BD2ML_7Z_IO; } continue; }
        size_t offset = 0, outSizeProcessed = 0;
        SRes r = SzArEx_Extract(&c.db, &c.look.vt, i, &blockIndex, &outBuffer, &outBufferSize, &offset, &outSizeProcessed, &c.alloc, &c.allocTemp);
        if (r != SZ_OK) { rc = map_res(r, name, err, errcap); break; }
        if (SzBitWithVals_Check(&c.db.CRCs, i) && CrcCalc(outBuffer + offset, outSizeProcessed) != c.db.CRCs.Vals[i]) { seterr(err, errcap, "%s: CRC mismatch (damaged archive)", name); rc = BD2ML_7Z_CRC; break; }
        char *slash = strrchr(full, '/');
        if (slash && slash > full) { *slash = 0; if (mkdir_p(full) != 0) { seterr(err, errcap, "cannot create folder for %s: %s", name, strerror(errno)); rc = BD2ML_7Z_IO; break; } *slash = '/'; }
        FILE *f = fopen(full, "wb");
        if (!f) { seterr(err, errcap, "cannot write %s: %s", name, strerror(errno)); rc = BD2ML_7Z_IO; break; }
        bool ok = outSizeProcessed == 0 || fwrite(outBuffer + offset, 1, outSizeProcessed, f) == outSizeProcessed;
        if (fclose(f) != 0) ok = false;
        if (!ok) { seterr(err, errcap, "cannot write %s: %s", name, strerror(errno)); rc = BD2ML_7Z_IO; break; }
        if (progress) progress(name, (unsigned long long)outSizeProcessed, false, ctx);
    }
    if (outBuffer) ISzAlloc_Free(&c.alloc, outBuffer);
    free(tmp); sz_close(&c);
    return rc;
}
