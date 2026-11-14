// Host-side test of core/skelconv.c (the Spine 4.1 JSON -> binary converter in the dylib).
//
//   skelconv_test <in.json> <out.skel>          converts one file (exit = the converter's code: 0, 1 broken, 2 unsupported)
//   skelconv_test --check <dir> <ref_dir>       converts every .json under <dir> and compares the bytes with
//                                               <ref_dir>/<same relative path>.skel, the Python tool's output
//                                               (tools/spine_json2skel.py); exit 1 on any difference or failure
#include "skelconv.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include <time.h>

static unsigned char *read_all(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb"); if (!f) return NULL;
    fseek(f, 0, SEEK_END); long len = ftell(f); fseek(f, 0, SEEK_SET);
    unsigned char *b = malloc((size_t)len + 1); if (b && fread(b, 1, (size_t)len, f) != (size_t)len) { free(b); b = NULL; }
    fclose(f); if (b) { b[len] = 0; *n = (size_t)len; } return b;
}
static double now_ms(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6; }

static int checked, same, differ, failed, missing; static double total_in, total_out, total_ms; static size_t max_peak;
static void check_file(const char *json, const char *rel, const char *refdir) {
    size_t n; unsigned char *b = read_all(json, &n); if (!b) { printf("FAIL read %s\n", rel); failed++; return; }
    unsigned char *out = NULL; size_t outlen = 0, peak = 0; char err[240];
    double t0 = now_ms(); int rc = bd2_skel_convert(b, n, true, &out, &outlen, err, sizeof err, &peak); double ms = now_ms() - t0;
    checked++; total_ms += ms; if (peak > max_peak) max_peak = peak;
    char refpath[4096]; snprintf(refpath, sizeof refpath, "%s/%.*s.skel", refdir, (int)(strlen(rel) - 5), rel);
    size_t rn = 0; unsigned char *ref = read_all(refpath, &rn);
    if (rc) { printf("%s %s: rc %d: %s (%.0f ms)%s\n", ref ? "FAIL" : "note", rel, rc, err, ms, ref ? " but the Python tool converted it" : ""); if (ref) failed++; else missing++; }
    else if (!ref) { printf("note %s: converted (%zu -> %zu bytes), no reference to compare\n", rel, n, outlen); missing++; }
    else if (rn != outlen || memcmp(ref, out, outlen)) {
        size_t i = 0; while (i < rn && i < outlen && ref[i] == out[i]) i++;
        printf("DIFF %s: ours %zu bytes, reference %zu, first difference at byte %zu\n", rel, outlen, rn, i); differ++;
    } else { same++; total_in += (double)n; total_out += (double)outlen; if (n > 4 << 20) printf("same %s: %.1f -> %.1f MiB in %.0f ms, %.0f MiB held\n", rel, n / 1048576.0, outlen / 1048576.0, ms, peak / 1048576.0); }
    free(ref); free(out); free(b);
}
static void walk(const char *dir, const char *base, const char *refdir) {
    DIR *d = opendir(dir); if (!d) return; struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char path[4096], rel[4096]; snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        snprintf(rel, sizeof rel, "%s%s%s", base, *base ? "/" : "", e->d_name);
        struct stat st; if (stat(path, &st)) continue;
        if (S_ISDIR(st.st_mode)) walk(path, rel, refdir);
        else { size_t l = strlen(e->d_name); if (l > 5 && !strcasecmp(e->d_name + l - 5, ".json")) check_file(path, rel, refdir); }
    }
    closedir(d);
}

int main(int argc, char **argv) {
    if (argc == 4 && !strcmp(argv[1], "--check")) {
        walk(argv[2], "", argv[3]);
        printf("skelconv: %d skeleton(s) checked: %d identical to the Python tool, %d different, %d failed, %d without a reference; %.1f MiB -> %.1f MiB in %.0f ms, at most %.0f MiB held\n",
               checked, same, differ, failed, missing, total_in / 1048576.0, total_out / 1048576.0, total_ms, max_peak / 1048576.0);
        return (differ || failed) ? 1 : 0;
    }
    if (argc != 3) { fprintf(stderr, "usage: skelconv_test <in.json> <out.skel> | --check <dir> <ref_dir>\n"); return 64; }
    size_t n; unsigned char *b = read_all(argv[1], &n); if (!b) { fprintf(stderr, "%s: cannot read\n", argv[1]); return 1; }
    unsigned char *out = NULL; size_t outlen = 0, peak = 0; char err[240];
    double t0 = now_ms(); int rc = bd2_skel_convert(b, n, true, &out, &outlen, err, sizeof err, &peak); double ms = now_ms() - t0;
    if (rc) { fprintf(stderr, "%s: %s: %s\n", argv[1], rc == 2 ? "unsupported" : "error", err); free(b); return rc; }
    FILE *f = fopen(argv[2], "wb"); if (!f || fwrite(out, 1, outlen, f) != outlen) { fprintf(stderr, "%s: cannot write\n", argv[2]); return 1; }
    fclose(f);
    printf("%s: %zu -> %zu bytes (%.1f%%) in %.0f ms, %.1f MiB held\n", argv[2], n, outlen, 100.0 * (double)outlen / (double)(n ? n : 1), ms, peak / 1048576.0);
    free(out); free(b);
    return 0;
}
