// rar_test.c — bd2ml_rar_list / bd2ml_rar_extract. There is no RAR creator on the Mac, so the archive comes from the
// environment: run.sh passes $BD2_RAR_FIXTURE (any .rar mod pack); $BD2_RAR_ENCRYPTED may name a password-protected one.
// usage: rar_test <fixture.rar> <scratch dir> [encrypted.rar]
#include "bd2ml.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
static int fails;
#define CHECK(c, ...) do { if (c) printf("ok   " __VA_ARGS__), printf("\n"); else { printf("FAIL " __VA_ARGS__); printf("\n"); fails++; } } while (0)
typedef struct { int files, dirs, modfiles; unsigned long long bytes; char first[512]; } lst_t;
static void on_entry(const char *path, unsigned long long size, bool is_dir, void *ctx) {
    lst_t *l = ctx; if (is_dir) { l->dirs++; return; }
    if (!l->files) snprintf(l->first, sizeof l->first, "%s", path);
    l->files++; l->bytes += size; size_t n = strlen(path); if (n > 8 && strcmp(path + n - 8, ".modfile") == 0) l->modfiles++;
}
typedef struct { int n; unsigned long long bytes; } prog_t;
static void on_progress(const char *path, unsigned long long size, bool is_dir, void *ctx) { (void)path; (void)is_dir; prog_t *p = ctx; p->n++; p->bytes += size; }
int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: %s <fixture.rar> <scratch> [encrypted.rar]\n", argv[0]); return 2; }
    char err[256], q[1200];
    lst_t l = {0}; int rc = bd2ml_7z_list(argv[1], NULL, NULL, err, sizeof err);
    CHECK(rc == BD2ML_7Z_NOT_7Z, "the 7z reader refuses the RAR (rc=%d %s)", rc, err);
    rc = bd2ml_rar_list(argv[1], on_entry, &l, err, sizeof err);
    CHECK(rc == 0, "list rc=%d %s", rc, err);
    CHECK(l.files > 0 && l.modfiles > 0, "lists %d files (%d dirs, %llu bytes, %d .modfile), first: %s", l.files, l.dirs, l.bytes, l.modfiles, l.first);
    snprintf(q, sizeof q, "%s/rar", argv[2]); prog_t p = {0};
    rc = bd2ml_rar_extract(argv[1], q, 0, on_progress, &p, err, sizeof err);
    CHECK(rc == 0, "extract rc=%d %s", rc, err);
    CHECK(p.n == l.files && p.bytes == l.bytes, "extracted %d files / %llu bytes match the listing", p.n, p.bytes);
    char first[1600]; snprintf(first, sizeof first, "%s/%s", q, l.first); struct stat st;
    CHECK(stat(first, &st) == 0 && S_ISREG(st.st_mode), "first listed file exists on disk");
    snprintf(q, sizeof q, "%s/rar-limited", argv[2]);
    rc = bd2ml_rar_extract(argv[1], q, 1, NULL, NULL, err, sizeof err);
    CHECK(rc == BD2ML_7Z_TOO_LARGE, "max_total=1 -> TOO_LARGE (rc=%d)", rc);
    if (argc > 3) { rc = bd2ml_rar_list(argv[3], NULL, NULL, err, sizeof err); CHECK(rc == BD2ML_7Z_ENCRYPTED, "encrypted pack -> ENCRYPTED (rc=%d %s)", rc, err); }
    snprintf(q, sizeof q, "%s/rar-notes.txt", argv[2]); FILE *f = fopen(q, "w"); if (f) { fputs("not an archive\n", f); fclose(f); }
    rc = bd2ml_rar_list(q, NULL, NULL, err, sizeof err);
    CHECK(rc == BD2ML_7Z_NOT_7Z, "text file -> NOT_7Z (rc=%d %s)", rc, err);
    rc = bd2ml_rar_list("/nonexistent/x.rar", NULL, NULL, err, sizeof err);
    CHECK(rc == BD2ML_7Z_OPEN || rc == BD2ML_7Z_NOT_7Z, "missing file -> OPEN/NOT_7Z (rc=%d %s)", rc, err);
    printf(fails ? "rar_test: %d FAILURE(S)\n" : "rar_test: ALL OK\n", fails);
    return fails ? 1 : 0;
}
