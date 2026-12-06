// texcache.c -- the bookkeeping of the baked-page cache (0.7.1): the memo cache/tex/pages.txt and the sweep. See
// texcache.h for the rules.
#include "texcache.h"
#include <CommonCrypto/CommonDigest.h>
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct { long long size, mtime; char name[33]; char *rel; uint32_t h; } tc_entry_t;   // h: the path's hash, compared first
typedef struct { long long size, mtime; char *rel; } tc_legacy_t;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static tc_entry_t *g_e; static int g_n, g_cap;
static tc_legacy_t *g_old; static int g_nold;
static bool g_loaded; static char g_loaded_base[1024];
static int g_lines;   // lines in pages.txt (more than g_n: lines of PNGs that changed since, compacted by the sweep)

void bd2_tc_key(const unsigned char *png, size_t n, char name[33]) {
    unsigned char md[CC_SHA256_DIGEST_LENGTH]; CC_SHA256_CTX c; CC_SHA256_Init(&c); CC_SHA256_Update(&c, png, (CC_LONG)n);
    int32_t f = 1; CC_SHA256_Update(&c, &f, sizeof f); CC_SHA256_Final(md, &c);
    for (int i = 0; i < 16; i++) snprintf(name + i * 2, 3, "%02x", md[i]);
}
void bd2_tc_file(const char *base, const char *name, char *out, size_t cap) { snprintf(out, cap, "%s/cache/tex/%s.tex", base, name); }
void bd2_tc_rel(const char *base, const char *path, char *out, size_t cap) {
    size_t bl = strlen(base);
    snprintf(out, cap, "%s", (!strncmp(path, base, bl) && path[bl] == '/') ? path + bl + 1 : path);
}
static void tc_abs(const char *base, const char *rel, char *out, size_t cap) {
    if (rel[0] == '/') snprintf(out, cap, "%s", rel); else snprintf(out, cap, "%s/%s", base, rel);
}
static void tc_memo_path(const char *base, char *out, size_t cap) { snprintf(out, cap, "%s/cache/tex/pages.txt", base); }
static void tc_legacy_path(const char *base, char *out, size_t cap) { snprintf(out, cap, "%s/cache/tex/index.txt", base); }

static uint32_t tc_hash(const char *s) { uint32_t h = 2166136261u; while (*s) { h ^= (unsigned char)*s++; h *= 16777619u; } return h; }
static int tc_find_path(const char *rel) {   // under g_mu: one line per PNG path
    uint32_t h = tc_hash(rel);
    for (int i = 0; i < g_n; i++) if (g_e[i].h == h && !strcmp(g_e[i].rel, rel)) return i;
    return -1;
}
static int tc_find(long long size, long long mtime, const char *rel) {   // under g_mu: that path with that size and mtime
    int i = tc_find_path(rel);
    return i >= 0 && g_e[i].size == size && g_e[i].mtime == mtime ? i : -1;
}
static bool tc_set(long long size, long long mtime, const char *rel, const char *name) {   // under g_mu; true when it changed
    int i = tc_find_path(rel);
    if (i >= 0) {
        if (g_e[i].size == size && g_e[i].mtime == mtime && !strcmp(g_e[i].name, name)) return false;
        g_e[i].size = size; g_e[i].mtime = mtime; snprintf(g_e[i].name, sizeof g_e[i].name, "%s", name); return true;
    }
    if (g_n == g_cap) { int c = g_cap ? g_cap * 2 : 256; tc_entry_t *e = realloc(g_e, (size_t)c * sizeof *e); if (!e) return false; g_e = e; g_cap = c; }
    char *r = strdup(rel); if (!r) return false;
    g_e[g_n].size = size; g_e[g_n].mtime = mtime; g_e[g_n].rel = r; g_e[g_n].h = tc_hash(rel); snprintf(g_e[g_n].name, sizeof g_e[g_n].name, "%s", name); g_n++;
    return true;
}
static void tc_clear(void) {   // under g_mu
    for (int i = 0; i < g_n; i++) free(g_e[i].rel);
    for (int i = 0; i < g_nold; i++) free(g_old[i].rel);
    free(g_e); free(g_old); g_e = NULL; g_old = NULL; g_n = g_cap = g_nold = g_lines = 0; g_loaded = false; g_loaded_base[0] = 0;
}
static void tc_trim(char *line) { size_t l = strlen(line); while (l && (line[l - 1] == '\n' || line[l - 1] == '\r')) line[--l] = 0; }
// 0.6.x lines: "<size> <mtime> 1 a<block> <absolute path>". The path is re-rooted on the current base: the part after
// the last "/Documents/" (the app's data folder may have moved since).
static void tc_legacy_load(const char *base) {   // under g_mu
    char p[1300]; tc_legacy_path(base, p, sizeof p); FILE *f = fopen(p, "r"); if (!f) return;
    char line[1800]; int cap = 0;
    while (fgets(line, sizeof line, f)) {
        tc_trim(line); long long size, mtime; int factor, used = 0; char fmt[16];
        if (sscanf(line, "%lld %lld %d %15s %n", &size, &mtime, &factor, fmt, &used) != 4 || !used || !line[used]) continue;
        const char *path = line + used, *d = NULL;
        char rel[1500]; bd2_tc_rel(base, path, rel, sizeof rel);
        if (rel[0] == '/') { for (const char *s = strstr(path, "/Documents/"); s; s = strstr(s + 1, "/Documents/")) d = s; if (d) snprintf(rel, sizeof rel, "%s", d + 11); }
        if (g_nold == cap) { cap = cap ? cap * 2 : 256; tc_legacy_t *o = realloc(g_old, (size_t)cap * sizeof *o); if (!o) break; g_old = o; }
        char *r = strdup(rel); if (!r) break;
        g_old[g_nold].size = size; g_old[g_nold].mtime = mtime; g_old[g_nold].rel = r; g_nold++;
    }
    fclose(f);
}
static bool tc_load(const char *base) {   // under g_mu; false when pages.txt exists but cannot be read
    if (g_loaded && !strcmp(g_loaded_base, base)) return true;
    tc_clear();
    char p[1300]; tc_memo_path(base, p, sizeof p);
    FILE *f = fopen(p, "r");
    if (!f && errno != ENOENT) return false;
    if (f) {
        char line[1800];
        while (fgets(line, sizeof line, f)) {
            tc_trim(line); long long size, mtime; char name[40]; int used = 0;
            if (sscanf(line, "%lld %lld %39s %n", &size, &mtime, name, &used) != 3 || !used || !line[used] || strlen(name) != 32) continue;
            tc_set(size, mtime, line + used, name); g_lines++;   // a later line for the same path wins
        }
        fclose(f);
    }
    tc_legacy_load(base);
    g_loaded = true; snprintf(g_loaded_base, sizeof g_loaded_base, "%s", base);
    return true;
}
static void tc_append(const char *base, long long size, long long mtime, const char *name, const char *rel) {   // under g_mu
    char p[1300]; tc_memo_path(base, p, sizeof p); FILE *f = fopen(p, "a"); if (!f) return;
    fprintf(f, "%lld %lld %s %s\n", size, mtime, name, rel); fclose(f); g_lines++;
}
static bool tc_rewrite(const char *base) {   // under g_mu: pages.txt from the memo, replaced in one step
    char p[1300], tmp[1320]; tc_memo_path(base, p, sizeof p); snprintf(tmp, sizeof tmp, "%s.tmp", p);
    FILE *f = fopen(tmp, "w"); if (!f) return false;
    bool ok = true;
    for (int i = 0; i < g_n && ok; i++) ok = fprintf(f, "%lld %lld %s %s\n", g_e[i].size, g_e[i].mtime, g_e[i].name, g_e[i].rel) > 0;
    ok = fclose(f) == 0 && ok;
    if (!ok || rename(tmp, p) != 0) { unlink(tmp); return false; }
    g_lines = g_n;
    return true;
}

bool bd2_tc_known(const char *base, const char *png, const struct stat *st, char name[33]) {
    char rel[1500]; bd2_tc_rel(base, png, rel, sizeof rel);
    pthread_mutex_lock(&g_mu);
    int i = tc_load(base) ? tc_find((long long)st->st_size, (long long)st->st_mtime, rel) : -1;
    if (i >= 0) memcpy(name, g_e[i].name, 33);
    pthread_mutex_unlock(&g_mu);
    return i >= 0;
}
void bd2_tc_note(const char *base, const char *png, const struct stat *st, const char *name) {
    char rel[1500]; bd2_tc_rel(base, png, rel, sizeof rel);
    pthread_mutex_lock(&g_mu);
    if (tc_load(base) && tc_set((long long)st->st_size, (long long)st->st_mtime, rel, name)) tc_append(base, (long long)st->st_size, (long long)st->st_mtime, name, rel);
    pthread_mutex_unlock(&g_mu);
}
void bd2_tc_reset(void) { pthread_mutex_lock(&g_mu); tc_clear(); pthread_mutex_unlock(&g_mu); }

static int tc_cmp_name(const void *a, const void *b) { return strcmp(*(const char *const *)a, *(const char *const *)b); }
static bool tc_current(const char *base, const tc_entry_t *e) {   // under g_mu: the PNG is still the file the line was made for
    char abs[1600]; struct stat st; tc_abs(base, e->rel, abs, sizeof abs);
    return !stat(abs, &st) && (long long)st.st_size == e->size && (long long)st.st_mtime == e->mtime;
}
bool bd2_tc_each(const char *base, bd2_tc_each_fn fn, void *ctx) {
    pthread_mutex_lock(&g_mu);
    bool ok = tc_load(base);
    if (ok) for (int i = 0; i < g_n; i++) if (tc_current(base, &g_e[i])) fn(g_e[i].rel, g_e[i].name, ctx);
    pthread_mutex_unlock(&g_mu);
    return ok;
}
static int tc_cmp_name33(const void *a, const void *b) { return strcmp((const char *)a, (const char *)b); }
bool bd2_tc_prune(const char *base, bd2_tc_drop_fn drop, void *ctx, bd2_tc_sweep_t *out) {
    bd2_tc_sweep_t r = {0};
    char mods[1300], abs[1600];
    snprintf(mods, sizeof mods, "%s/mods", base);
    DIR *md = opendir(mods); if (!md) { if (out) *out = r; return false; }   // the mods folder unreadable: decide nothing
    closedir(md);
    pthread_mutex_lock(&g_mu);
    if (!tc_load(base)) { pthread_mutex_unlock(&g_mu); if (out) *out = r; return false; }
    char (*gone)[33] = NULL; int n_gone = 0, cap = 0;
    for (int i = 0; i < g_n; ) {
        if (!drop(g_e[i].rel, tc_current(base, &g_e[i]), ctx)) { i++; continue; }
        if (n_gone == cap) { int c = cap ? cap * 2 : 256; void *g = realloc(gone, (size_t)c * sizeof *gone); if (!g) break; gone = g; cap = c; }   // no memory: what is left stays
        memcpy(gone[n_gone++], g_e[i].name, 33);
        free(g_e[i].rel); g_e[i] = g_e[--g_n]; r.forgotten++;
    }
    if (r.forgotten || g_lines > g_n) tc_rewrite(base);
    const char **live = g_n ? malloc((size_t)g_n * sizeof *live) : NULL;
    if (g_n && !live) { free(gone); pthread_mutex_unlock(&g_mu); if (out) *out = r; return false; }   // the files stay, the sweep takes them later
    for (int i = 0; i < g_n; i++) live[i] = g_e[i].name;
    qsort(live, (size_t)g_n, sizeof *live, tc_cmp_name);
    if (n_gone) qsort(gone, (size_t)n_gone, sizeof *gone, tc_cmp_name33);
    for (int i = 0; i < n_gone; i++) {
        if (i && !strcmp(gone[i], gone[i - 1])) continue;                       // named by two forgotten lines
        const char *key = gone[i];
        if (g_n && bsearch(&key, live, (size_t)g_n, sizeof *live, tc_cmp_name)) { r.kept++; continue; }   // a remaining line names the same page
        bd2_tc_file(base, gone[i], abs, sizeof abs);
        struct stat st;
        if (lstat(abs, &st) || !S_ISREG(st.st_mode)) continue;                  // never written, or gone already
        if (unlink(abs) == 0) { r.removed++; r.removed_bytes += (size_t)st.st_size; }
    }
    free(live); free(gone);
    pthread_mutex_unlock(&g_mu);
    if (out) *out = r;
    return true;
}
static bool tc_read_key(const char *path, char name[33]) {
    FILE *f = fopen(path, "rb"); if (!f) return false;
    bool ok = false;
    if (fseeko(f, 0, SEEK_END) == 0) {
        off_t n = ftello(f);
        if (n > 0 && n < ((off_t)512 << 20) && fseeko(f, 0, SEEK_SET) == 0) {
            unsigned char *b = malloc((size_t)n);
            if (b && fread(b, 1, (size_t)n, f) == (size_t)n) { bd2_tc_key(b, (size_t)n, name); ok = true; }
            free(b);
        }
    }
    fclose(f); return ok;
}

bool bd2_tc_sweep(const char *base, time_t older_than, bd2_tc_sweep_t *out) {
    bd2_tc_sweep_t r = {0};
    char dir[1300], mods[1300], abs[1600];
    snprintf(dir, sizeof dir, "%s/cache/tex", base); snprintf(mods, sizeof mods, "%s/mods", base);
    DIR *md = opendir(mods); if (!md) { if (out) *out = r; return false; }   // the mods folder unreadable: decide nothing
    closedir(md);
    pthread_mutex_lock(&g_mu);
    if (!tc_load(base)) { pthread_mutex_unlock(&g_mu); if (out) *out = r; return false; }
    bool had_legacy = g_nold > 0, dirty = false;
    // the 0.6.x index: its PNGs that still exist are hashed once
    for (int i = 0; i < g_nold; i++) {
        struct stat st; tc_abs(base, g_old[i].rel, abs, sizeof abs);
        if (stat(abs, &st) || (long long)st.st_size != g_old[i].size || (long long)st.st_mtime != g_old[i].mtime) continue;
        if (tc_find(g_old[i].size, g_old[i].mtime, g_old[i].rel) >= 0) continue;
        char name[33]; if (tc_read_key(abs, name) && tc_set(g_old[i].size, g_old[i].mtime, g_old[i].rel, name)) { r.migrated++; dirty = true; }
    }
    // forget the PNGs that are gone or changed
    for (int i = 0; i < g_n; ) {
        struct stat st; tc_abs(base, g_e[i].rel, abs, sizeof abs);
        if (!stat(abs, &st) && (long long)st.st_size == g_e[i].size && (long long)st.st_mtime == g_e[i].mtime) { i++; continue; }
        free(g_e[i].rel); g_e[i] = g_e[--g_n]; r.forgotten++; dirty = true;
    }
    if ((dirty || had_legacy || g_lines > g_n) && tc_rewrite(base) && had_legacy) {
        char lp[1300]; tc_legacy_path(base, lp, sizeof lp); unlink(lp);
        for (int i = 0; i < g_nold; i++) free(g_old[i].rel);
        free(g_old); g_old = NULL; g_nold = 0;
    }
    // delete the files no remaining PNG names
    const char **live = g_n ? malloc((size_t)g_n * sizeof *live) : NULL;
    if (g_n && !live) { pthread_mutex_unlock(&g_mu); if (out) *out = r; return false; }
    for (int i = 0; i < g_n; i++) live[i] = g_e[i].name;
    qsort(live, (size_t)g_n, sizeof *live, tc_cmp_name);
    DIR *d = opendir(dir); bool listed = d != NULL;
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            size_t l = strlen(e->d_name);
            if (l != 36 || strcmp(e->d_name + 32, ".tex")) continue;
            char name[33]; memcpy(name, e->d_name, 32); name[32] = 0; const char *key = name;
            if (g_n && bsearch(&key, live, (size_t)g_n, sizeof *live, tc_cmp_name)) { r.kept++; continue; }
            snprintf(abs, sizeof abs, "%s/%s", dir, e->d_name);
            struct stat st;
            if (lstat(abs, &st) || !S_ISREG(st.st_mode) || st.st_mtime >= older_than) { r.kept++; continue; }
            if (unlink(abs) == 0) { r.removed++; r.removed_bytes += (size_t)st.st_size; } else r.kept++;
        }
        closedir(d);
    }
    free(live);
    pthread_mutex_unlock(&g_mu);
    if (out) *out = r;
    return listed;
}
