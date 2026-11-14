// sevenzip_test.c — bd2ml_7z_list / bd2ml_7z_extract against fixtures that regtest/run.sh builds with 7zz:
//   plain.7z (LZMA2), ppmd.7z (PPMd), enc.7z (password, plain header), enchdr.7z (password + encrypted header),
//   notes.txt (not an archive). usage: sevenzip_test <fixture dir> <scratch dir>
#include "bd2ml.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
static int fails;
#define CHECK(c, ...) do { if (c) printf("ok   " __VA_ARGS__), printf("\n"); else { printf("FAIL " __VA_ARGS__); printf("\n"); fails++; } } while (0)
typedef struct { int files, dirs; unsigned long long bytes; char seen[16][128]; } lst_t;
static void on_entry(const char *path, unsigned long long size, bool is_dir, void *ctx) {
    lst_t *l = ctx; if (is_dir) l->dirs++; else { if (l->files < 16) snprintf(l->seen[l->files], 128, "%s", path); l->files++; l->bytes += size; }
}
static bool has(const lst_t *l, const char *p) { for (int i = 0; i < l->files && i < 16; i++) if (strcmp(l->seen[i], p) == 0) return true; return false; }
static long fsize(const char *p) { struct stat st; return stat(p, &st) == 0 ? (long)st.st_size : -1; }
static bool same(const char *a, const char *b) {
    FILE *fa = fopen(a, "rb"), *fb = fopen(b, "rb"); if (!fa || !fb) { if (fa) fclose(fa); if (fb) fclose(fb); return false; }
    int ca, cb; bool eq = true; do { ca = fgetc(fa); cb = fgetc(fb); if (ca != cb) { eq = false; break; } } while (ca != EOF); fclose(fa); fclose(fb); return eq;
}
int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: %s <fixtures> <scratch>\n", argv[0]); return 2; }
    const char *fx = argv[1], *out = argv[2]; char p[1024], q[1024], err[256];
    // list
    lst_t l = {0}; snprintf(p, sizeof p, "%s/plain.7z", fx);
    int rc = bd2ml_7z_list(p, on_entry, &l, err, sizeof err);
    CHECK(rc == 0, "list plain.7z rc=%d %s", rc, err);
    CHECK(l.files == 3 && has(&l, "PackA/char000301/char000301.modfile") && has(&l, "PackA/char000301/char000301.png") && has(&l, "PackA/readme.txt"), "list: 3 files with the expected paths (%d files, %d dirs)", l.files, l.dirs);
    // extract + compare
    snprintf(q, sizeof q, "%s/plain", out);
    rc = bd2ml_7z_extract(p, q, 0, NULL, NULL, err, sizeof err);
    CHECK(rc == 0, "extract plain.7z rc=%d %s", rc, err);
    char a[1200], b[1200];
    snprintf(a, sizeof a, "%s/src/PackA/char000301/char000301.png", fx); snprintf(b, sizeof b, "%s/PackA/char000301/char000301.png", q);
    CHECK(fsize(b) > 0 && same(a, b), "extracted png identical to the source (%ld bytes)", fsize(b));
    snprintf(a, sizeof a, "%s/src/PackA/char000301/char000301.modfile", fx); snprintf(b, sizeof b, "%s/PackA/char000301/char000301.modfile", q);
    CHECK(same(a, b), "extracted modfile identical");
    // size limit
    snprintf(q, sizeof q, "%s/limited", out);
    rc = bd2ml_7z_extract(p, q, 1, NULL, NULL, err, sizeof err);
    CHECK(rc == BD2ML_7Z_TOO_LARGE, "max_total=1 -> TOO_LARGE (rc=%d)", rc);
    // ppmd
    snprintf(p, sizeof p, "%s/ppmd.7z", fx); snprintf(q, sizeof q, "%s/ppmd", out);
    rc = bd2ml_7z_extract(p, q, 0, NULL, NULL, err, sizeof err);
    snprintf(a, sizeof a, "%s/src/PackA/readme.txt", fx); snprintf(b, sizeof b, "%s/PackA/readme.txt", q);
    CHECK(rc == 0 && same(a, b), "ppmd.7z extracts (rc=%d %s)", rc, err);
    // encrypted
    snprintf(p, sizeof p, "%s/enc.7z", fx); l = (lst_t){0};
    rc = bd2ml_7z_list(p, on_entry, &l, err, sizeof err);
    CHECK(rc == BD2ML_7Z_ENCRYPTED, "enc.7z -> ENCRYPTED (rc=%d %s)", rc, err);
    snprintf(p, sizeof p, "%s/enchdr.7z", fx);
    rc = bd2ml_7z_list(p, on_entry, &l, err, sizeof err);
    CHECK(rc == BD2ML_7Z_ENCRYPTED || rc == BD2ML_7Z_UNSUPPORTED, "enchdr.7z -> ENCRYPTED or UNSUPPORTED (rc=%d %s)", rc, err);
    // not an archive / missing
    snprintf(p, sizeof p, "%s/notes.txt", fx);
    rc = bd2ml_7z_list(p, on_entry, &l, err, sizeof err);
    CHECK(rc == BD2ML_7Z_NOT_7Z || rc == BD2ML_7Z_IO, "notes.txt -> NOT_7Z/IO (rc=%d %s)", rc, err);
    snprintf(p, sizeof p, "%s/missing.7z", fx);
    rc = bd2ml_7z_list(p, on_entry, &l, err, sizeof err);
    CHECK(rc == BD2ML_7Z_OPEN, "missing file -> OPEN (rc=%d %s)", rc, err);
    printf(fails ? "sevenzip_test: %d FAILURE(S)\n" : "sevenzip_test: ALL OK\n", fails);
    return fails ? 1 : 0;
}
