// storage.c -- what the mods and the caches made from them take on disk, and the pruning of those caches by mod (API
// 25, 0.9.0). See storage.h and bd2ml.h ("storage").
//
// Which cache file belongs to which mod is read from the caches' own records, never guessed:
//   cache/tex/<name>.tex    a baked page. The memo (core/texcache.c) has a line per PNG it was made from, with the
//                           PNG's path. A page is named after the PNG's bytes, so two mods with the same page share one
//                           file: it then has two users.
//   cache/skel/<key>.skel   a converted skeleton. Its header names the skeleton file it was made from.
// A record counts only while its source file is still the one it was made for (same size and modification time). The
// source's path is inside one mod's folder, and that mod is the user. A cache file without such a record has no user:
// what a deleted mod left, a page a load wrote before any pass listed it, an entry of another format.
//
// Pruning deletes what the records attribute to given mod folders and nothing else (see "the pruning" below). So a
// file a load or a pass is writing at the same moment is never taken, and neither is the cache of a mod that was
// moved by hand and has not been listed under its new path yet.
#include "storage.h"
#include "texcache.h"
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

// ---- a mod by a path inside it ----
typedef struct { char *rel; int mod; } pfx_t;   // a mod folder's path inside the base folder ("mods/A/B") and its index
static int pfx_cmp(const void *a, const void *b) { return strcmp(((const pfx_t *)a)->rel, ((const pfx_t *)b)->rel); }
static void pfx_free(pfx_t *p, int n) { for (int i = 0; i < n; i++) free(p[i].rel); free(p); }
// The folders of `mods` (only those in use when `in_use_only`), sorted. *n_out = -1 when memory runs out.
static pfx_t *pfx_build(const char *base, const bd2_stor_mod_t *mods, int n, bool in_use_only, int *n_out) {
    pfx_t *p = n > 0 ? calloc((size_t)n, sizeof *p) : NULL; int k = 0;
    if (n > 0 && !p) { *n_out = -1; return NULL; }
    for (int i = 0; i < n; i++) {
        if (in_use_only && !mods[i].in_use) continue;
        char rel[1600]; bd2_tc_rel(base, mods[i].folder, rel, sizeof rel);
        size_t l = strlen(rel); while (l > 1 && rel[l - 1] == '/') rel[--l] = 0;
        if (!(p[k].rel = strdup(rel))) { pfx_free(p, k); *n_out = -1; return NULL; }
        p[k++].mod = i;
    }
    if (k) qsort(p, (size_t)k, sizeof *p, pfx_cmp);
    *n_out = k;
    return p;
}
// The mod whose folder holds the file at `rel` (a path inside the base folder), -1 when none: each folder above the
// file is looked up, the deepest first.
static int pfx_find(const pfx_t *p, int n, const char *rel) {
    if (n <= 0) return -1;
    char b[1600]; if (snprintf(b, sizeof b, "%s", rel) >= (int)sizeof b) return -1;
    for (char *s = strrchr(b, '/'); s; s = strrchr(b, '/')) {
        *s = 0; pfx_t key = { b, 0 };
        const pfx_t *h = bsearch(&key, p, (size_t)n, sizeof *p, pfx_cmp);
        if (h) return h->mod;
    }
    return -1;
}

// ---- a mod folder's files ----
static void walk(const char *dir, int depth, long long *bytes, int *files) {   // regular files below `dir`; links are not followed
    DIR *d = opendir(dir); if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char p[2048]; if (snprintf(p, sizeof p, "%s/%s", dir, e->d_name) >= (int)sizeof p) continue;
        struct stat st; if (lstat(p, &st)) continue;
        if (S_ISREG(st.st_mode)) { *bytes += (long long)st.st_size; (*files)++; }
        else if (S_ISDIR(st.st_mode) && depth < 32) walk(p, depth + 1, bytes, files);
    }
    closedir(d);
}

// ---- the cache files ----
typedef struct { char name[40]; int kind; long long bytes; } cfile_t;   // kind 0: cache/tex/<name>.tex, 1: cache/skel/<name>.skel
static int cfile_cmp(const void *a, const void *b) {
    const cfile_t *x = a, *y = b; return x->kind != y->kind ? x->kind - y->kind : strcmp(x->name, y->name);
}
typedef struct { cfile_t *v; int n, cap; bool oom; } cfiles_t;
static void cfiles_list(cfiles_t *c, const char *dir, const char *ext, int kind) {   // the regular files `<name><ext>` of a cache folder
    DIR *d = opendir(dir); if (!d) return;
    struct dirent *e; size_t el = strlen(ext);
    while ((e = readdir(d))) {
        size_t l = strlen(e->d_name);
        if (e->d_name[0] == '.' || l <= el || l - el >= sizeof c->v[0].name || strcmp(e->d_name + l - el, ext)) continue;
        char p[1700]; snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        struct stat st; if (lstat(p, &st) || !S_ISREG(st.st_mode)) continue;
        if (c->n == c->cap) { int nc = c->cap ? c->cap * 2 : 512; cfile_t *v = realloc(c->v, (size_t)nc * sizeof *v); if (!v) { c->oom = true; break; } c->v = v; c->cap = nc; }
        cfile_t *f = &c->v[c->n++]; memset(f, 0, sizeof *f);
        memcpy(f->name, e->d_name, l - el); f->kind = kind; f->bytes = (long long)st.st_size;
    }
    closedir(d);
}
static int cfiles_find(const cfiles_t *c, int kind, const char *name) {
    cfile_t key; memset(&key, 0, sizeof key); key.kind = kind; snprintf(key.name, sizeof key.name, "%s", name);
    const cfile_t *h = c->n ? bsearch(&key, c->v, (size_t)c->n, sizeof *c->v, cfile_cmp) : NULL;
    return h ? (int)(h - c->v) : -1;
}

// ---- the skeleton cache's entries ----
// The skeleton file an entry was made from, as its path inside the base folder, and whether that file is still the
// one (same size and mtime). False for a file that is no entry of this format.
static bool skel_source(const char *base, const char *entry, char *rel, size_t cap, bool *current) {
    FILE *f = fopen(entry, "rb"); if (!f) return false;
    bd2_skelhdr_t hd; bool ok = fread(&hd, sizeof hd, 1, f) == 1 && !memcmp(hd.magic, BD2_SKEL_MAGIC, 8) && hd.path_len > 0 && hd.path_len < cap
                             && fread(rel, 1, hd.path_len, f) == hd.path_len;
    fclose(f);
    if (!ok) return false;
    rel[hd.path_len] = 0;
    char abs[1700]; if (rel[0] == '/') snprintf(abs, sizeof abs, "%s", rel); else snprintf(abs, sizeof abs, "%s/%s", base, rel);
    struct stat st;
    *current = stat(abs, &st) == 0 && (int64_t)st.st_size == hd.json_size && (int64_t)st.st_mtime == hd.json_mtime;
    if (rel[0] == '/') { char r[1700]; bd2_tc_rel(base, rel, r, sizeof r); snprintf(rel, cap, "%s", r); }   // an absolute path of an older build, inside the base folder or not
    return true;
}

// ---- the scan ----
typedef struct { int mod, file; } use_t;
static int use_cmp(const void *a, const void *b) { const use_t *x = a, *y = b; return x->mod != y->mod ? x->mod - y->mod : x->file - y->file; }
typedef struct { const pfx_t *p; int np; const cfiles_t *c; use_t *v; int n, cap; bool oom; } uses_t;
static void uses_add(uses_t *u, int mod, int file) {
    if (mod < 0 || file < 0 || u->oom) return;
    if (u->n == u->cap) { int nc = u->cap ? u->cap * 2 : 1024; use_t *v = realloc(u->v, (size_t)nc * sizeof *v); if (!v) { u->oom = true; return; } u->v = v; u->cap = nc; }
    u->v[u->n].mod = mod; u->v[u->n].file = file; u->n++;
}
static void scan_page(const char *rel, const char *name, void *ctx) {   // a memo line whose PNG is current
    uses_t *u = ctx; uses_add(u, pfx_find(u->p, u->np, rel), cfiles_find(u->c, 0, name));
}
void bd2ml_storage_free(bd2ml_storage_t *s) { if (!s) return; free(s->mods); free(s->cache); free(s->uses); free(s); }
bd2ml_storage_t *bd2_storage_scan(const char *base, const bd2_stor_mod_t *mods, int n) {
    if (n < 0) n = 0;
    bd2ml_storage_t *s = calloc(1, sizeof *s); if (!s) return NULL;
    cfiles_t c = {0}; uses_t u = {0}; int np = 0; pfx_t *p = NULL; char dir[1400];
    s->mods = n ? calloc((size_t)n, sizeof *s->mods) : NULL;
    if (n && !s->mods) goto fail;
    for (int i = 0; i < n; i++) {
        snprintf(s->mods[i].rel, sizeof s->mods[i].rel, "%s", mods[i].rel);
        walk(mods[i].folder, 0, &s->mods[i].bytes, &s->mods[i].files);
    }
    snprintf(dir, sizeof dir, "%s/cache/tex", base); cfiles_list(&c, dir, ".tex", 0);
    snprintf(dir, sizeof dir, "%s/cache/skel", base); cfiles_list(&c, dir, ".skel", 1);
    if (c.oom) goto fail;
    if (c.n) qsort(c.v, (size_t)c.n, sizeof *c.v, cfile_cmp);
    p = pfx_build(base, mods, n, false, &np); if (np < 0) goto fail;
    u.p = p; u.np = np; u.c = &c;
    bd2_tc_each(base, scan_page, &u);
    for (int i = 0; i < c.n; i++) {
        if (c.v[i].kind != 1) continue;
        char entry[1700], rel[1400]; bool current;
        snprintf(entry, sizeof entry, "%s/cache/skel/%s.skel", base, c.v[i].name);
        if (skel_source(base, entry, rel, sizeof rel, &current) && current) uses_add(&u, pfx_find(p, np, rel), i);
    }
    if (u.oom) goto fail;
    // one use per mod and file (a mod may hold the same page twice), grouped by mod
    if (u.n) qsort(u.v, (size_t)u.n, sizeof *u.v, use_cmp);
    int k = 0;
    for (int i = 0; i < u.n; i++) if (!k || use_cmp(&u.v[i], &u.v[k - 1])) u.v[k++] = u.v[i];
    s->cache = c.n ? calloc((size_t)c.n, sizeof *s->cache) : NULL;
    s->uses = k ? calloc((size_t)k, sizeof *s->uses) : NULL;
    if ((c.n && !s->cache) || (k && !s->uses)) goto fail;
    for (int i = 0; i < c.n; i++) { s->cache[i].bytes = c.v[i].bytes; s->cache[i].kind = c.v[i].kind; }
    for (int i = 0; i < k; i++) {
        bd2ml_mod_storage_t *m = &s->mods[u.v[i].mod];
        if (!m->cache_n) m->cache_first = i;
        m->cache_n++; m->cache_bytes += c.v[u.v[i].file].bytes;
        s->uses[i] = u.v[i].file; s->cache[u.v[i].file].users++;
    }
    s->n_mods = n; s->n_cache = c.n; s->n_uses = k;
    pfx_free(p, np); free(c.v); free(u.v);
    return s;
fail:
    if (p) pfx_free(p, np);
    free(c.v); free(u.v); bd2ml_storage_free(s);
    return NULL;
}

// ---- the pruning ----
// Both prunings delete what the records attribute to the given folders, and nothing else. A cache file whose record
// names a file that is gone belongs to a mod that was deleted or only moved: which of the two cannot be told from
// here, so such a file is left to the bake's sweep, which runs after the pass has found every moved page again.
typedef struct { const pfx_t *p; int np; bool current_only; } drop_t;
static bool drop_page(const char *rel, bool current, void *ctx) {
    const drop_t *d = ctx; return (current || !d->current_only) && pfx_find(d->p, d->np, rel) >= 0;
}
// The baked pages and the skeleton entries made from files below the folders `p`. A page goes only when its line is
// one of a file that is still there (`current_only`, for mods that are still in the folder) or whatever its file (for
// folders that were deleted). A skeleton entry below such a folder always goes: its key holds the file's size and
// time, so an entry of a changed file can never be read again.
static bool prune_below(const char *base, const pfx_t *p, int np, bool current_only, bd2ml_cache_pruned_t *out) {
    bd2ml_cache_pruned_t r = {0};
    drop_t drop = { p, np, current_only };
    bd2_tc_sweep_t ts;
    if (!bd2_tc_prune(base, drop_page, &drop, &ts)) return false;   // also: the mods folder cannot be read
    r.pages = ts.removed; r.bytes = (long long)ts.removed_bytes;
    char dir[1400]; snprintf(dir, sizeof dir, "%s/cache/skel", base);
    DIR *d = np > 0 ? opendir(dir) : NULL;
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            size_t l = strlen(e->d_name);
            if (e->d_name[0] == '.' || l <= 5 || strcmp(e->d_name + l - 5, ".skel")) continue;   // a file being written (.tmp.N) is left alone
            char entry[1700], rel[1400]; bool current; struct stat st;
            snprintf(entry, sizeof entry, "%s/%s", dir, e->d_name);
            if (lstat(entry, &st) || !S_ISREG(st.st_mode)) continue;
            if (!skel_source(base, entry, rel, sizeof rel, &current)) continue;                   // another format: the sweep's business
            if (pfx_find(p, np, rel) < 0) continue;
            if (unlink(entry) == 0) { r.skels++; r.bytes += (long long)st.st_size; }
        }
        closedir(d);
    }
    if (out) *out = r;
    return true;
}
bool bd2_storage_prune_unused(const char *base, const bd2_stor_mod_t *mods, int n, bd2ml_cache_pruned_t *out) {
    if (out) memset(out, 0, sizeof *out);
    if (n < 0) n = 0;
    bd2_stor_mod_t *off = n ? calloc((size_t)n, sizeof *off) : NULL; int k = 0;
    if (n && !off) return false;
    for (int i = 0; i < n; i++) if (!mods[i].in_use) off[k++] = mods[i];
    int np = 0; pfx_t *p = pfx_build(base, off, k, false, &np);
    free(off);
    if (np < 0) return false;
    bool ok = prune_below(base, p, np, true, out);
    if (p) pfx_free(p, np);
    return ok;
}
static bool has_dotdot(const char *p) {   // a path component ".."
    for (const char *s = p; *s; ) {
        const char *e = strchr(s, '/'); size_t l = e ? (size_t)(e - s) : strlen(s);
        if (l == 2 && s[0] == '.' && s[1] == '.') return true;
        if (!e) break;
        s = e + 1;
    }
    return false;
}
bool bd2_storage_drop_deleted(const char *base, const char *const *rels, int n, bd2ml_cache_pruned_t *out) {
    if (out) memset(out, 0, sizeof *out);
    if (n < 0) n = 0;
    pfx_t *p = n ? calloc((size_t)n, sizeof *p) : NULL; int np = 0;
    if (n && !p) return false;
    for (int i = 0; i < n; i++) {
        if (!rels[i] || !rels[i][0] || rels[i][0] == '/' || has_dotdot(rels[i])) continue;   // a path below mods/, nothing else
        char folder[1700], rel[1700]; struct stat st;
        if (snprintf(rel, sizeof rel, "mods/%s", rels[i]) >= (int)sizeof rel) continue;
        size_t l = strlen(rel); while (l > 5 && rel[l - 1] == '/') rel[--l] = 0;
        snprintf(folder, sizeof folder, "%s/%s", base, rel);
        if (lstat(folder, &st) == 0) continue;                                                // still there: not deleted
        if (!(p[np].rel = strdup(rel))) { pfx_free(p, np); return false; }
        p[np].mod = np; np++;
    }
    if (np) qsort(p, (size_t)np, sizeof *p, pfx_cmp);
    bool ok = prune_below(base, p, np, false, out);
    pfx_free(p, np);
    return ok;
}
