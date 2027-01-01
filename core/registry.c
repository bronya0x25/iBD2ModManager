// registry.c — mod registry: the one mods/ folder + manager.db.
//
//  * mods/     The folder rules: a folder below mods/ holding exactly one *.modfile (intro.modfile ignored) is a mod
//              and a leaf, however deep it lies (0.9.0; five levels at most before). The folders above it only group
//              mods (by creator, by source ...). A .modfile directly in the root is ignored with a warning. Every mod is
//              ON unless its path relative to mods/ is listed in manager.db (table disabled_mods, state.c), so
//              dropping a folder in by hand is all it takes and the manager only records exceptions.
//              What the walk leaves out, said once per session and folder: a folder whose path does not fit the
//              registry's fields (BD2_REL_MAX bytes below mods/), a link that leads back into the folders above it,
//              and anything below SCAN_MAX_DEPTH levels (a guard for the stack, no real tree gets there).
//  * Moves     A mod folder that is moved or renamed (by hand, in Files or Finder) keeps its switch (0.9.0): the scan
//              remembers every mod it listed (manager.db, table known_mods: rel, target, change signature), and a
//              folder that is gone while a new one has its target and signature is that folder (carry_moved).
//  * Precedence for a target name: the first ENABLED entry in scan order (sorted by path) wins. Losers stay listed
//    with conflict=true and are not loaded; a disabled entry gets conflict=true when an active mod already owns
//    its name (enabling it would not take effect until the owner is switched off).
//  * Rescans keep the Unity objects of every entry whose files did not change, also while it is disabled or shadowed,
//    so toggling a mod off and on reuses the same textures. A changed or vanished entry retires its set (graveyard,
//    freed by bd2ml_release_unused). SkeletonDataAssets whose owner is no longer the active entry for their name are
//    put back to vanilla (bd2_restore_orphans).
#include "internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/stat.h>
#include <dispatch/dispatch.h>

// ---------------------------------------------------------------- small helpers ----
static bool has_suffix_ci(const char *s, const char *suf) {
    size_t a = strlen(s), b = strlen(suf); return a >= b && strcasecmp(s + a - b, suf) == 0;
}
typedef struct { char **v; int n, cap; } strvec;
typedef struct { char *b; size_t n, cap; } sbuf;   // growable string (bd2ml_seen_assets)
static void sb_putc(sbuf *s, char c) {
    if (s->n + 2 > s->cap) { size_t nc = s->cap ? s->cap * 2 : 256; char *nb = realloc(s->b, nc); if (!nb) return; s->b = nb; s->cap = nc; }
    s->b[s->n++] = c; s->b[s->n] = 0;
}
static void sb_puts(sbuf *s, const char *x) { while (*x) sb_putc(s, *x++); }
static void sv_push(strvec *s, const char *x) {
    if (s->n == s->cap) { int nc = s->cap ? s->cap * 2 : 16; char **nv = realloc(s->v, (size_t)nc * sizeof *nv); if (!nv) return; s->v = nv; s->cap = nc; }
    char *d = strdup(x); if (d) s->v[s->n++] = d;
}
static int sv_find(const strvec *s, const char *x) { for (int i = 0; i < s->n; i++) if (!strcmp(s->v[i], x)) return i; return -1; }
static void sv_remove_at(strvec *s, int i) { free(s->v[i]); memmove(&s->v[i], &s->v[i + 1], (size_t)(s->n - i - 1) * sizeof *s->v); s->n--; }
static void sv_free(strvec *s) { for (int i = 0; i < s->n; i++) free(s->v[i]); free(s->v); s->v = NULL; s->n = s->cap = 0; }
static int cmp_names(const void *a, const void *b) {
    const char *x = *(const char *const *)a, *y = *(const char *const *)b;
    int c = strcasecmp(x, y); return c ? c : strcmp(x, y);
}
// Directory entries (no dot-files), sorted case-insensitively so precedence does not depend on readdir order.
static int list_dir_sorted(const char *dir, strvec *out) {
    DIR *d = opendir(dir); if (!d) return -1;
    struct dirent *e;
    while ((e = readdir(d))) { if (e->d_name[0] == '.') continue; sv_push(out, e->d_name); }
    closedir(d);
    if (out->n > 1) qsort(out->v, (size_t)out->n, sizeof *out->v, cmp_names);
    return out->n;
}

// ---------------------------------------------------------------- tiny JSON (manager.db) ----


static pthread_mutex_t g_manager_mu = PTHREAD_MUTEX_INITIALIZER;   // read-modify-write of manager.db
static bool g_manager_bad;   // last read failed (DB unusable); logged once

// The switched-off set lives in manager.db (state.c). Returns false when the DB is unusable (set empty = every mod on).
static bool manager_read(strvec *disabled) {
    char **rels = NULL; int n = bd2_db_disabled(&rels);
    if (n < 0) { if (!g_manager_bad) LOGE(MODS, "manager.db: unusable (%s); every mod counts as on", bd2_db_error()); g_manager_bad = true; return false; }
    g_manager_bad = false;
    for (int i = 0; i < n; i++) if (sv_find(disabled, rels[i]) < 0) sv_push(disabled, rels[i]);
    bd2_db_free_list(rels, n);
    return true;
}
static bool manager_write(const strvec *disabled) {
    bool ok = bd2_db_replace_disabled((const char *const *)disabled->v, disabled->n);
    if (!ok) LOGE(MODS, "manager.db: switched-off mods not saved (%s)", bd2_db_error());
    return ok;
}

// ---------------------------------------------------------------- scanning ----
typedef struct {
    char name[128], folder[1024], rel[BD2_REL_MAX + 1], modfile[1300];
    bool spine, special;
    uint64_t sig;
    bool has_mix; float mix;
    int skel_version;   // 0.8.1: the Spine version its skeleton file names (bd2_mod_skel_version)
} cand_t;
typedef struct { cand_t *v; int n, cap; } candvec;
static cand_t *cand_push(candvec *c) {
    if (c->n == c->cap) { int nc = c->cap ? c->cap * 2 : 32; cand_t *nv = realloc(c->v, (size_t)nc * sizeof *nv); if (!nv) return NULL; c->v = nv; c->cap = nc; }
    cand_t *x = &c->v[c->n++]; memset(x, 0, sizeof *x); return x;
}

static uint64_t fnv1a(const char *s) { uint64_t h = 1469598103934665603ull; while (*s) { h ^= (unsigned char)*s++; h *= 1099511628211ull; } return h; }
static uint64_t mix64(uint64_t x) { x ^= x >> 33; x *= 0xff51afd7ed558ccdull; x ^= x >> 33; x *= 0xc4ceb9fe1a85ec53ull; x ^= x >> 33; return x; }

#define SCAN_MAX_DEPTH 64   // levels below mods/ the walk goes: a guard for its stack, not a folder rule
typedef struct { dev_t dev; ino_t ino; } dirid;
// A folder the walk leaves out is said once per session (the scan runs at every rescan). `rel`: its path below mods/.
static void scan_skipped(const char *rel, const char *why) {
    static uint64_t seen[128]; static int n;
    uint64_t h = mix64(fnv1a(rel)) ^ fnv1a(why);
    for (int i = 0; i < n; i++) if (seen[i] == h) return;
    if (n < 128) seen[n++] = h;
    LOGW(MODS, "scan: '%s' ignored (%s)", rel, why);
}
// `trail`: the folders from mods/ down to `dir` (device and inode), so a link that leads back into them ends the walk
// there. Links are followed otherwise (a mods folder may hold a link to a pack elsewhere).
static void scan_dir(const char *root, const char *dir, int depth, dirid *trail, candvec *out) {
    size_t rl = strlen(root);
    const char *rel = dir + rl + (dir[rl] == '/' ? 1 : 0);
    struct stat self; if (stat(dir, &self) != 0) return;
    for (int i = 0; i < depth; i++) if (trail[i].dev == self.st_dev && trail[i].ino == self.st_ino) { scan_skipped(rel, "a link back into the folders above it"); return; }
    trail[depth].dev = self.st_dev; trail[depth].ino = self.st_ino;
    strvec ents = {0};
    if (list_dir_sorted(dir, &ents) < 0) return;
    int modfiles = 0; const char *modfile = NULL; char rootnames[300] = ""; size_t rn = 0;
    for (int i = 0; i < ents.n; i++)
        if (has_suffix_ci(ents.v[i], ".modfile") && strcasecmp(ents.v[i], "intro.modfile") != 0) {
            modfiles++; modfile = ents.v[i];
            if (depth == 0 && rn + 4 < sizeof rootnames) rn += (size_t)snprintf(rootnames + rn, sizeof rootnames - rn, "%s'%s'", rn ? ", " : "", ents.v[i]);
        }
    if (depth > 0 && modfiles == 1) {
        cand_t *c = cand_push(out);
        if (c) {
            snprintf(c->name, sizeof c->name, "%.*s", (int)(strlen(modfile) - 8), modfile);
            for (char *p = c->name; *p; p++) *p = (char)tolower((unsigned char)*p);
            snprintf(c->folder, sizeof c->folder, "%s", dir);
            snprintf(c->rel, sizeof c->rel, "%s", rel);
            snprintf(c->modfile, sizeof c->modfile, "%s/%s", dir, modfile);
            for (int i = 0; i < ents.n; i++)
                if (has_suffix_ci(ents.v[i], ".skel") || has_suffix_ci(ents.v[i], ".json") || has_suffix_ci(ents.v[i], ".atlas")) c->spine = true;
        }
        sv_free(&ents);
        return;   // the folder rules: a mod folder is a leaf
    }
    if (depth == 0) {   // reported when the set of such files changes, not at every rescan
        static char last[300];
        if (strcmp(last, rootnames) != 0) { snprintf(last, sizeof last, "%s", rootnames); if (modfiles) LOGW(MODS, "scan: %s in the mods root ignored (a mod must be in a folder of its own)", rootnames); }
    }
    size_t dl = strlen(dir);
    for (int i = 0; i < ents.n; i++) {
        char sub[1300]; size_t el = strlen(ents.v[i]);
        if (dl + 1 + el >= sizeof sub) continue;   // no file system hands out such a path
        snprintf(sub, sizeof sub, "%s/%s", dir, ents.v[i]);
        struct stat st; if (stat(sub, &st) != 0 || !S_ISDIR(st.st_mode)) continue;
        const char *subrel = sub + rl + 1;   // sub is root + "/" + its path below mods/
        // a folder is taken only when its path fits the registry's fields whole: a cut path would name another folder
        if (dl + 1 + el >= sizeof ((cand_t *)0)->folder || dl + el - rl > BD2_REL_MAX) { scan_skipped(subrel, "its path is longer than " BD2_REL_MAX_TEXT " bytes below mods/"); continue; }
        if (depth >= SCAN_MAX_DEPTH) { scan_skipped(subrel, "more than 64 folders deep"); continue; }
        scan_dir(root, sub, depth + 1, trail, out);
    }
    sv_free(&ents);
}

// Content signature of a mod folder: name/size/mtime of its direct files (order independent).
// Change signature of a mod folder: names, sizes and mtimes of every regular file below it (dot entries skipped,
// depth <= 4, so textures/ and nested rule folders count). Equal values mean "nothing changed since"; the loader uses
// it to re-register a changed mod on rescan and the manager (bd2ml_mod_t.sig) to know when its content hash is stale.
static void folder_sig_walk(const char *dir, int depth, uint64_t *h) {
    DIR *d = opendir(dir); if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;   // .DS_Store, ._*, swap files: never read by the loader (same rule as list_dir_sorted)
        char p[1400]; snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        struct stat st; if (lstat(p, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) { if (depth < 4) { *h += mix64(fnv1a(e->d_name) ^ 0xd1b54a32d192ed03ull); folder_sig_walk(p, depth + 1, h); } continue; }
        if (!S_ISREG(st.st_mode)) continue;
        uint64_t t = (uint64_t)st.st_mtimespec.tv_sec * 1000000000ull + (uint64_t)st.st_mtimespec.tv_nsec;
        *h += mix64(fnv1a(e->d_name) ^ mix64((uint64_t)st.st_size + 0x51ull) ^ mix64(t) ^ (uint64_t)depth);
    }
    closedir(d);
}
static uint64_t folder_sig(const char *dir) { uint64_t h = 0x9e3779b97f4a7c15ull; folder_sig_walk(dir, 0, &h); return h; }
// What the scan needs from the modfile: "defaultmix" and whether the mod is a "special" one (keyed by a scene prefab
// name instead of a Spine asset: type "special" or a name containing "_atlas_"). The loader re-reads the
// file when the mod loads; bd2_modfile_load reports a broken file once per version of it (subject: this mod).
static void parse_modfile_meta(cand_t *c) {
    c->special = strcasestr(c->name, "_atlas_") != NULL;
    char subj[700]; snprintf(subj, sizeof subj, "%s '%s'", c->name, c->rel);
    LOG_CTX(MODS, subj);
    bd2_tweaks_t *t = bd2_modfile_load(c->modfile, c->name);
    LOG_CTX_END();
    if (!t) return;
    for (int i = 0; i < t->n; i++) {
        if (!strcmp(t->d[i].type, "special")) c->special = true;
        if (t->d[i].has_defaultmix && !c->has_mix) { c->has_mix = true; c->mix = t->d[i].defaultmix; }
    }
    bd2_tweaks_free(t);
}

// ---------------------------------------------------------------- moved folders ----
// The mods the last scan listed, sorted by rel as bytes: read from manager.db at the first scan of a session and kept
// here afterwards (both only under g_rescan_mu).
static bd2_known_t *g_known; static int g_known_n; static bool g_known_read;
static int cmp_known(const void *a, const void *b) { return strcmp(((const bd2_known_t *)a)->rel, ((const bd2_known_t *)b)->rel); }
static bool same_mod(const bd2_known_t *a, const bd2_known_t *b) { return a->sig == b->sig && !strcmp(a->name, b->name); }

// A folder that is gone while a new one holds the same mod (the target name and the change signature: the names, sizes
// and modification times of its files, which a move or a rename leaves alone) is that folder, moved. Its switch moves
// with it, so sorting mods into folders by hand turns nothing back on. Identical folders that moved together are paired
// in path order (their content is the same, so which is which changes nothing); when as many did not arrive as left,
// nothing is carried for them. `c`: this scan's folders with their signatures. `dis`: the switched-off set, updated in
// place and saved when a switch moved. Without the table (a read-only database) a moved folder is a new one.
static void carry_moved(const candvec *c, strvec *dis) {
    if (!g_known_read) { g_known_read = true; int n = bd2_db_known(&g_known); g_known_n = n > 0 ? n : 0; }
    bd2_known_t *cur = calloc((size_t)c->n + 1, sizeof *cur);
    int *gone = malloc(((size_t)g_known_n + 1) * sizeof *gone), *fresh = malloc(((size_t)c->n + 1) * sizeof *fresh);
    bool *used = calloc((size_t)g_known_n + 1, 1);
    if (!cur || !gone || !fresh || !used) { free(cur); free(gone); free(fresh); free(used); return; }
    for (int i = 0; i < c->n; i++) { cur[i].rel = c->v[i].rel; cur[i].name = c->v[i].name; cur[i].sig = c->v[i].sig; }
    if (c->n > 1) qsort(cur, (size_t)c->n, sizeof *cur, cmp_known);
    // gone: listed last time, no such folder now. fresh: a folder that was not listed last time.
    int ng = 0, nf = 0; bool differ = false;
    for (int i = 0, j = 0; i < g_known_n || j < c->n; ) {
        int d = i >= g_known_n ? 1 : j >= c->n ? -1 : strcmp(g_known[i].rel, cur[j].rel);
        if (d < 0) gone[ng++] = i++;
        else if (d > 0) fresh[nf++] = j++;
        else { if (!same_mod(&g_known[i], &cur[j])) differ = true; i++; j++; }
    }
    int moved = 0; strvec from = {0}, to = {0}, who = {0};   // the switches that move: from[i] -> to[i], of target who[i]
    for (int a = 0; a < ng && nf; a++) {
        if (used[a]) continue;
        const bd2_known_t *k = &g_known[gone[a]];
        int left = 0, arrived = 0, f = 0;
        for (int b = a; b < ng; b++) if (!used[b] && same_mod(k, &g_known[gone[b]])) left++;
        for (int x = 0; x < nf; x++) if (same_mod(k, &cur[fresh[x]])) arrived++;
        for (int b = a; b < ng; b++) {
            if (used[b] || !same_mod(k, &g_known[gone[b]])) continue;
            used[b] = true;
            if (left != arrived) continue;
            while (!same_mod(k, &cur[fresh[f]])) f++;
            const char *was = g_known[gone[b]].rel, *now = cur[fresh[f++]].rel;
            moved++;
            if (sv_find(dis, was) >= 0) { sv_push(&from, was); sv_push(&to, now); sv_push(&who, k->name); }
        }
    }
    if (from.n && from.n == to.n && from.n == who.n) {
        pthread_mutex_lock(&g_manager_mu);
        strvec saved = {0}; manager_read(&saved);
        for (int i = 0; i < from.n; i++) {
            int idx; while ((idx = sv_find(&saved, from.v[i])) >= 0) sv_remove_at(&saved, idx);
            if (sv_find(&saved, to.v[i]) < 0) sv_push(&saved, to.v[i]);
        }
        bool ok = manager_write(&saved);
        sv_free(&saved);
        pthread_mutex_unlock(&g_manager_mu);
        for (int i = 0; i < from.n; i++) {
            int idx; while ((idx = sv_find(dis, from.v[i])) >= 0) sv_remove_at(dis, idx);
            if (sv_find(dis, to.v[i]) < 0) sv_push(dis, to.v[i]);
            if (i < 20) LOG(MODS, "%s '%s': moved from '%s'; stays off", who.v[i], to.v[i], from.v[i]);
        }
        if (!ok) LOGE(MODS, "scan: %d moved folder(s) stay off for this session only (manager.db was not written: %s)", from.n, bd2_db_error());
    }
    if (moved) LOG(MODS, "scan: %d folder(s) moved; each keeps its switch (%d off)", moved, from.n);
    sv_free(&from); sv_free(&to); sv_free(&who);
    if (differ || ng || nf) {   // what this scan listed is the next scan's "last time"
        bd2_known_t *next = calloc((size_t)c->n + 1, sizeof *next); int nn = 0;
        for (int i = 0; next && i < c->n; i++) {
            next[nn].rel = strdup(cur[i].rel); next[nn].name = strdup(cur[i].name); next[nn].sig = cur[i].sig;
            if (!next[nn].rel || !next[nn].name) { free(next[nn].rel); free(next[nn].name); break; }
            nn++;
        }
        if (next && nn == c->n) { bd2_db_known_free(g_known, g_known_n); g_known = next; g_known_n = nn; bd2_db_replace_known(g_known, g_known_n); }
        else if (next) bd2_db_known_free(next, nn);   // out of memory: the old list stays
    }
    free(cur); free(gone); free(fresh); free(used);
}

// ---------------------------------------------------------------- the registry ----
typedef struct reg_mod {
    bd2ml_mod_t pub;
    uint64_t id, sig;
    bool active, loading;
    bool has_mix; float mix;
    bd2_objs_t objs;
    char why[160];   // why the last load failed (Status)
} reg_mod;
static reg_mod **g_reg; static int g_reg_n;
static int g_active_n;
static uint64_t g_next_id = 1;
static uint64_t g_reg_gen;   // bumped by a rescan that changed the active set or a folder's contents (the bake runs a pass on it; 0.6.13: not on every rescan)
static uint64_t g_reg_fp;    // fingerprint of the active entries (folder + signature) after the last rescan
static bool g_scanned;
static pthread_mutex_t g_rescan_mu = PTHREAD_MUTEX_INITIALIZER;

static reg_mod *active_by_name(const char *name) {
    for (int i = 0; i < g_reg_n; i++) if (g_reg[i]->active && !strcasecmp(g_reg[i]->pub.name, name)) return g_reg[i];
    return NULL;
}
static reg_mod *by_id(uint64_t id) { for (int i = 0; i < g_reg_n; i++) if (g_reg[i]->id == id) return g_reg[i]; return NULL; }

typedef struct { bd2_objs_t *v; int n, cap; } objsvec;
static void ov_take(objsvec *o, reg_mod *m) {   // moves m's Unity objects (and parsed rules) into the retire list
    if (BD2_OBJS_ANY(&m->objs)) {
        if (o->n == o->cap) { int nc = o->cap ? o->cap * 2 : 8; bd2_objs_t *nv = realloc(o->v, (size_t)nc * sizeof *nv); if (nv) { o->v = nv; o->cap = nc; } }
        if (o->n < o->cap) o->v[o->n++] = m->objs;
        else bd2_objs_retire(&m->objs);   // out of memory for the list: retire right here (recursive lock)
    }
    memset(&m->objs, 0, sizeof m->objs);
    m->pub.loaded = false;
}

static void orphans_on_main(void *unused) { (void)unused; bd2_restore_orphans(); }

static bool g_rescan_after_switch;   // the rescan of bd2ml_set_enabled_many / bd2ml_choose: they logged the change already
static uint64_t reg_now_ms(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u; }
static uint32_t fp32(uint64_t fp) { return (uint32_t)(fp ^ (fp >> 32)); }
int bd2ml_rescan(void) {
    pthread_mutex_lock(&g_rescan_mu);
    uint64_t t_scan = reg_now_ms();
    int n_added = 0, n_removed = 0, n_changed = 0, n_on = 0, n_off = 0;
    const char *mods = bd2ml_mods_dir();
    mkdir(bd2ml_base_dir(), 0755); mkdir(mods, 0755);
    bd2_level_reload();
#ifdef BD2_EXT
    bd2_ext_reload();   // the extension's settings live in manager.db too
#endif

    strvec dis = {0};
    pthread_mutex_lock(&g_manager_mu);
    manager_read(&dis);
    pthread_mutex_unlock(&g_manager_mu);

    candvec c = {0};
    dirid *trail = calloc(SCAN_MAX_DEPTH + 2, sizeof *trail);
    if (trail) scan_dir(mods, mods, 0, trail, &c);
    free(trail);
    for (int i = 0; i < c.n; i++) {
        c.v[i].sig = folder_sig(c.v[i].folder); parse_modfile_meta(&c.v[i]);
        c.v[i].skel_version = c.v[i].spine ? bd2_mod_skel_version(c.v[i].folder) : 0;   // reads the head of one file per mod
    }
    carry_moved(&c, &dis);

    objsvec rel = {0};
    bd2_lock();
    bool first = !g_scanned;
    reg_mod **nr = c.n ? calloc((size_t)c.n, sizeof *nr) : NULL;
    bool *taken = g_reg_n ? calloc((size_t)g_reg_n, sizeof *taken) : NULL;
    // per new-list index: previous state, for logging transitions only (the first scan logs everything)
    unsigned char *prev = c.n ? calloc((size_t)c.n, 1) : NULL;
    enum { P_NEW = 1, P_ACTIVE = 2, P_LOSER = 4, P_DISABLED = 8 };
    int nn = 0;
    for (int i = 0; i < c.n && nr && prev; i++) {
        cand_t *k = &c.v[i];
        reg_mod *m = NULL;
        for (int j = 0; j < g_reg_n; j++)
            if (!taken[j] && !strcmp(g_reg[j]->pub.folder, k->folder) && !strcmp(g_reg[j]->pub.name, k->name)) { m = g_reg[j]; taken[j] = true; break; }
        if (m) {
            prev[nn] = (m->active ? P_ACTIVE : 0) | (m->pub.conflict && m->pub.enabled ? P_LOSER : 0) | (m->pub.enabled ? 0 : P_DISABLED);
            if (m->sig != k->sig) {
                n_changed++;
                LOG(MODS, "%s '%s': changed on disk%s", m->pub.name, k->rel, m->pub.loaded || m->pub.failed ? "; reloads at its next use" : "");
                ov_take(&rel, m);
                m->pub.failed = false; m->why[0] = 0;
                m->sig = k->sig; m->pub.sig = k->sig;
            }
        } else {
            m = calloc(1, sizeof *m);
            if (!m) continue;
            m->id = g_next_id++;
            m->sig = k->sig; m->pub.sig = k->sig;
            snprintf(m->pub.name, sizeof m->pub.name, "%s", k->name);
            snprintf(m->pub.folder, sizeof m->pub.folder, "%s", k->folder);
            prev[nn] = P_NEW;
            if (!first) n_added++;
        }
        snprintf(m->pub.rel, sizeof m->pub.rel, "%s", k->rel);
        m->has_mix = k->has_mix; m->mix = k->mix;
        m->pub.spine = k->spine; m->pub.special = k->special;
        m->pub.skel_version = k->skel_version;
        m->pub.enabled = sv_find(&dis, k->rel) < 0;
        m->active = false; m->pub.conflict = false;
        nr[nn++] = m;
    }
    // vanished entries
    for (int j = 0; j < g_reg_n; j++) if (!taken || !taken[j]) {
        reg_mod *m = g_reg[j];
        LOG(MODS, "%s '%s': removed", m->pub.name, m->pub.rel); n_removed++;
        ov_take(&rel, m);
        free(m);
    }
    free(taken);
    free(g_reg); g_reg = nr; g_reg_n = nn;

    // precedence: scan order (sorted by path); the first enabled entry for a name wins. Since 0.5.1 only ONE mod per
    // target may be enabled: every further enabled entry of a name is switched off here and that state is persisted
    // to manager.db below (one-time migration of folders where several variants were on; the manager's variant
    // chooser keeps it that way afterwards).
    int active = 0, disabled = 0;
    strvec migrate = {0};
    for (int i = 0; i < g_reg_n && prev; i++) {
        reg_mod *m = g_reg[i];
        if (!m->pub.enabled) continue;
        reg_mod *w = active_by_name(m->pub.name);
        if (w) {
            m->pub.enabled = false;   // becomes a plain disabled variant (conflict stays true: a variant of an active name)
            m->pub.conflict = true;
            sv_push(&migrate, m->pub.rel);
            LOGW(MODS, "%s '%s': also on; switched off (one mod per target; '%s' stays in use)", m->pub.name, m->pub.rel, w->pub.rel);
        } else {
            m->active = true; active++;
            if (!first && !(prev[i] & P_ACTIVE)) { if (!g_rescan_after_switch || (prev[i] & P_NEW)) LOG(MODS, "%s '%s': in use%s", m->pub.name, m->pub.rel, (prev[i] & P_NEW) ? " (new)" : ""); n_on++; }
        }
    }
    for (int i = 0; i < g_reg_n && prev; i++) {
        reg_mod *m = g_reg[i];
        if (!m->pub.enabled) {
            disabled++;
            m->pub.conflict = active_by_name(m->pub.name) != NULL;   // enabling it would not take effect
            bool migrated = sv_find(&migrate, m->pub.rel) >= 0;   // already said: "also on; switched off"
            if (!first && !migrated && (prev[i] & P_NEW)) LOG(MODS, "%s '%s': new, off", m->pub.name, m->pub.rel);
            else if (!first && !migrated && (prev[i] & P_ACTIVE)) { if (!g_rescan_after_switch) LOG(MODS, "%s '%s': no longer in use (off)", m->pub.name, m->pub.rel); n_off++; }
        }
        // Disabled / shadowed entries keep their (unchanged) objects: re-enabling reuses them instead of rebuilding.
        // Their replacements are still restored below, because they are no longer the active owner of the name.
        if (!m->active) m->loading = false;
    }
    free(prev);
    g_active_n = active;
    {   // the generation moves only when the active set or a folder changed: a rescan that found nothing new starts no bake pass
        uint64_t fp = 0xcbf29ce484222325ull;
        for (int i = 0; i < g_reg_n; i++) if (g_reg[i]->active) { for (const char *c = g_reg[i]->pub.folder; *c; c++) { fp ^= (unsigned char)*c; fp *= 0x100000001b3ull; } fp ^= g_reg[i]->sig; fp *= 0x100000001b3ull; }
        if (first || fp != g_reg_fp) { g_reg_fp = fp; g_reg_gen++; }
    }
    g_scanned = true;
    int listed = g_reg_n;
    bd2_unlock();

    for (int i = 0; i < rel.n; i++) bd2_objs_retire(&rel.v[i]);
    free(rel.v);
    if (migrate.n) {   // persist the switched-off duplicates
        pthread_mutex_lock(&g_manager_mu);
        strvec cur = {0}; manager_read(&cur);
        int added = 0;
        for (int i = 0; i < migrate.n; i++) if (sv_find(&cur, migrate.v[i]) < 0) { sv_push(&cur, migrate.v[i]); added++; }
        bool ok = added ? manager_write(&cur) : true;
        sv_free(&cur);
        pthread_mutex_unlock(&g_manager_mu);
        if (ok) LOG(MODS, "one mod per target: %d other folder(s) switched off; saved to manager.db", migrate.n);
        else LOGE(MODS, "one mod per target: %d other folder(s) switched off, but manager.db was not written (%s); they come back at the next scan", migrate.n, bd2_db_error());
    }
    int n_dup = migrate.n;
    sv_free(&migrate);
    {   // the first scan: one summary (the folder of each mod is on its load / spine lines); later: changes only
        uint64_t ms = reg_now_ms() - t_scan;
        bd2_lock(); uint32_t fp = fp32(g_reg_fp); int multi = 0;
        for (int i = 0; first && i < g_reg_n; i++) {   // targets with several folders (each counted once, at its first entry)
            bool earlier = false, later = false;
            for (int j = 0; j < g_reg_n && !earlier; j++) if (j != i && !strcasecmp(g_reg[j]->pub.name, g_reg[i]->pub.name)) { if (j < i) earlier = true; else later = true; }
            if (!earlier && later) multi++;
        }
        bd2_unlock();
        if (first) LOG(MODS, "scan: %d in use, %d folder(s), %d off, %d target(s) with several folders; registry %08x (%llu ms)", active, listed, disabled, multi, fp, (unsigned long long)ms);
        else if (n_added || n_removed || n_changed || n_on || n_off || n_dup) {
            char what[160] = ""; size_t wl = 0;
            const int cnt[] = { n_added, n_removed, n_changed, n_on, n_off, n_dup };
            static const char *const lbl[] = { "added", "removed", "changed", "now in use", "now off", "duplicate(s) switched off" };
            for (int k = 0; k < 6; k++) if (cnt[k] && wl + 4 < sizeof what) wl += (size_t)snprintf(what + wl, sizeof what - wl, "%s%d %s", wl ? ", " : "", cnt[k], lbl[k]);
            LOG(MODS, "rescan: %s; %d in use, %d folder(s), %d off; registry %08x (%llu ms)", what, active, listed, disabled, fp, (unsigned long long)ms);
        }
        else if (ms > 500) LOG(MODS, "rescan: no change, but it took %llu ms (%d folder(s))", (unsigned long long)ms, listed);
    }
    free(c.v);
    sv_free(&dis);
    pthread_mutex_unlock(&g_rescan_mu);

    // SkeletonDataAssets replaced by mods that are no longer active go back to vanilla (Unity: main thread only)
    if (bd2_record_count() > 0) {
        if (bd2_on_main_thread()) bd2_restore_orphans();
        else dispatch_async_f(dispatch_get_main_queue(), NULL, orphans_on_main);
    }
    return active;
}

int bd2ml_list_mods(bd2ml_mod_t *out, int cap) {
    bd2_lock(); bool scanned = g_scanned; bd2_unlock();
    if (!scanned) bd2ml_rescan();
    bd2_lock();
    int n = g_reg_n, game = bd2_game_spine();
    if (out && cap > 0) for (int i = 0; i < n && i < cap; i++) {
        out[i] = g_reg[i]->pub;
        out[i].compat = game && out[i].skel_version && out[i].skel_version < game;   // known once the game's classes resolved
    }
    bd2_unlock();
    return n;
}

static void rel_name(const char *rel, char *out, size_t cap) {   // the target name of a registered rel ("?" if none)
    bd2_lock(); snprintf(out, cap, "?");
    for (int i = 0; i < g_reg_n; i++) if (!strcmp(g_reg[i]->pub.rel, rel)) { snprintf(out, cap, "%s", g_reg[i]->pub.name); break; }
    bd2_unlock();
}
static bool rel_known(const char *rel) {
    bd2_lock();
    bool found = false;
    for (int i = 0; i < g_reg_n && !found; i++) if (!strcmp(g_reg[i]->pub.rel, rel)) found = true;
    bd2_unlock();
    return found;
}

// One manager.db write and one rescan for any number of mods (bd2ml.h). Main thread.
int bd2ml_set_enabled_many(const char *const *rels, int n, bool enabled) {
    if (!rels || n <= 0) return 0;
    bool unknown = false;
    for (int i = 0; i < n && !unknown; i++) if (rels[i] && *rels[i] && !rel_known(rels[i])) unknown = true;
    if (unknown) bd2ml_rescan();   // at most one extra scan (e.g. a folder that was just imported)
    strvec want = {0};
    for (int i = 0; i < n; i++) {
        if (!rels[i] || !*rels[i]) continue;
        if (!rel_known(rels[i])) { LOGW(MODS, "switch: unknown folder '%s'", rels[i]); continue; }
        if (sv_find(&want, rels[i]) < 0) sv_push(&want, rels[i]);
    }
    if (!want.n) return 0;
    pthread_mutex_lock(&g_manager_mu);
    strvec dis = {0};
    manager_read(&dis);
    int changed = 0; char list[400] = ""; size_t ll = 0;
    for (int i = 0; i < want.n; i++) {
        int hit = 0;
        if (enabled) { int idx; while ((idx = sv_find(&dis, want.v[i])) >= 0) { sv_remove_at(&dis, idx); hit = 1; } }
        else if (sv_find(&dis, want.v[i]) < 0) { sv_push(&dis, want.v[i]); hit = 1; }
        if (hit && changed < 10 && ll + 8 < sizeof list) ll += (size_t)snprintf(list + ll, sizeof list - ll, "%s'%s'", changed ? ", " : "", want.v[i]);
        changed += hit;
    }
    if (changed > 10 && ll + 16 < sizeof list) snprintf(list + ll, sizeof list - ll, " (+%d)", changed - 10);
    if (changed) {   // drop stale entries whose folder no longer exists
        for (int i = dis.n - 1; i >= 0; i--) {
            char p[1700]; snprintf(p, sizeof p, "%s/%s", bd2ml_mods_dir(), dis.v[i]);
            struct stat st; if (stat(p, &st) != 0 || !S_ISDIR(st.st_mode)) { LOG(MODS, "manager.db: stale entry '%s' dropped (the folder is gone)", dis.v[i]); sv_remove_at(&dis, i); }
        }
    }
    bool ok = changed ? manager_write(&dis) : true;
    sv_free(&dis);
    pthread_mutex_unlock(&g_manager_mu);
    if (!ok) {
        LOGE(MODS, "switch: manager.db not written (%s); %s%s%s unchanged", bd2_db_error(), want.n == 1 ? "'" : "", want.n == 1 ? want.v[0] : "nothing", want.n == 1 ? "'" : "");
        sv_free(&want);
        return -1;
    }
    if (changed && want.n == 1) { char nm[128]; rel_name(want.v[0], nm, sizeof nm); LOG(MODS, "%s '%s': switched %s", nm, want.v[0], enabled ? "on" : "off"); }
    else if (changed) LOG(MODS, "switched %s %d mod(s): %s", enabled ? "on" : "off", changed, list);
    sv_free(&want);
    g_rescan_after_switch = true; bd2ml_rescan(); g_rescan_after_switch = false;   // one rescan; also restores the assets of mods that stopped being the active owner
    return changed;
}

// Folders that were just put into mods/ come in switched off (bd2ml.h). A new folder is otherwise on, and the first
// enabled folder in path order wins its target, so a scan that meets one sorted before the mod in use would hand it the
// target. The folders are therefore written to the switched-off list BEFORE the scan sees them, under the name the
// file system has for each: the scan's key is the stored name, byte for byte, while the caller's may be spelled with
// another Unicode normalization (an archive's names are usually precomposed, Foundation writes them decomposed).
// realpath() answers with the stored names on Apple's file systems. One manager.db write and one rescan. Main thread.
int bd2ml_add_off(const char *const *rels, int n) {
    if (!rels || n <= 0) return 0;
    char root[1700]; if (!realpath(bd2ml_mods_dir(), root)) { LOGW(MODS, "add off: the mods folder cannot be read (%s)", strerror(errno)); return -1; }
    size_t rl = strlen(root);
    strvec want = {0};
    for (int i = 0; i < n; i++) {
        if (!rels[i] || !*rels[i] || rels[i][0] == '/') continue;
        char p[1700], real[1700]; struct stat st;
        if (snprintf(p, sizeof p, "%s/%s", bd2ml_mods_dir(), rels[i]) >= (int)sizeof p) continue;
        if (!realpath(p, real) || stat(real, &st) != 0 || !S_ISDIR(st.st_mode)) { LOGW(MODS, "add off: '%s' is no folder in mods/", rels[i]); continue; }
        if (strncmp(real, root, rl) || real[rl] != '/' || !real[rl + 1]) { LOGW(MODS, "add off: '%s' lies outside mods/ (a link)", rels[i]); continue; }
        if (sv_find(&want, real + rl + 1) < 0) sv_push(&want, real + rl + 1);
    }
    if (!want.n) return 0;
    pthread_mutex_lock(&g_manager_mu);
    strvec dis = {0};
    manager_read(&dis);
    int added = 0; char list[400] = ""; size_t ll = 0;
    for (int i = 0; i < want.n; i++) {
        if (sv_find(&dis, want.v[i]) >= 0) continue;
        sv_push(&dis, want.v[i]);
        if (added < 10 && ll + 8 < sizeof list) ll += (size_t)snprintf(list + ll, sizeof list - ll, "%s'%s'", added ? ", " : "", want.v[i]);
        added++;
    }
    if (added > 10 && ll + 16 < sizeof list) snprintf(list + ll, sizeof list - ll, " (+%d)", added - 10);
    bool ok = added ? manager_write(&dis) : true;
    sv_free(&dis);
    pthread_mutex_unlock(&g_manager_mu);
    sv_free(&want);
    if (!ok) { LOGE(MODS, "add off: manager.db not written (%s); the new folders come in as the scan finds them", bd2_db_error()); return -1; }
    if (added) LOG(MODS, "%d new folder(s) come in switched off: %s", added, list);
    g_rescan_after_switch = true; bd2ml_rescan(); g_rescan_after_switch = false;
    return added;
}

// Enables `rel` and disables every other enabled mod with the same target name, in one manager.db write and one
// rescan (bd2ml.h). Main thread. Returns the number of entries whose state changed, -1 if the file could not be
// written, -2 if `rel` is unknown.
int bd2ml_choose(const char *rel) {
    if (!rel || !*rel) return -2;
    if (!rel_known(rel)) bd2ml_rescan();
    if (!rel_known(rel)) { LOGW(MODS, "choose: unknown folder '%s'", rel); return -2; }
    strvec others = {0}; char name[128] = "";
    bd2_lock();
    for (int i = 0; i < g_reg_n; i++) if (!strcmp(g_reg[i]->pub.rel, rel)) { snprintf(name, sizeof name, "%s", g_reg[i]->pub.name); break; }
    for (int i = 0; i < g_reg_n; i++)
        if (g_reg[i]->pub.enabled && strcmp(g_reg[i]->pub.rel, rel) != 0 && !strcasecmp(g_reg[i]->pub.name, name)) sv_push(&others, g_reg[i]->pub.rel);
    bd2_unlock();
    pthread_mutex_lock(&g_manager_mu);
    strvec dis = {0};
    manager_read(&dis);
    int changed = 0, idx;
    while ((idx = sv_find(&dis, rel)) >= 0) { sv_remove_at(&dis, idx); changed = 1; }
    for (int i = 0; i < others.n; i++) if (sv_find(&dis, others.v[i]) < 0) { sv_push(&dis, others.v[i]); changed++; }
    if (changed) {
        for (int i = dis.n - 1; i >= 0; i--) {
            char p[1700]; snprintf(p, sizeof p, "%s/%s", bd2ml_mods_dir(), dis.v[i]);
            struct stat st; if (stat(p, &st) != 0 || !S_ISDIR(st.st_mode)) { LOG(MODS, "manager.db: stale entry '%s' dropped (the folder is gone)", dis.v[i]); sv_remove_at(&dis, i); }
        }
    }
    bool ok = changed ? manager_write(&dis) : true;
    sv_free(&dis);
    pthread_mutex_unlock(&g_manager_mu);
    if (!ok) { LOGE(MODS, "%s: choose '%s': manager.db not written (%s); nothing changed", name, rel, bd2_db_error()); sv_free(&others); return -1; }
    if (changed) LOG(MODS, "%s: '%s' chosen (%d other variant%s switched off)", name, rel, others.n, others.n == 1 ? "" : "s");
    sv_free(&others);
    if (changed) { g_rescan_after_switch = true; bd2ml_rescan(); g_rescan_after_switch = false; }
    return changed;
}

bool bd2ml_set_enabled(const char *rel, bool enabled) {
    if (!rel || !*rel) return false;
    if (!rel_known(rel)) bd2ml_rescan();   // e.g. a folder that was just imported
    if (!rel_known(rel)) { LOGW(MODS, "switch: unknown folder '%s'", rel); return false; }
    return bd2ml_set_enabled_many(&rel, 1, enabled) >= 0;
}

// ---------------------------------------------------------------- queries used by the hooks ----
static void active_copy(const reg_mod *m, bd2_active_t *out) {   // under the lock
    memset(out, 0, sizeof *out);
    out->id = m->id;
    snprintf(out->name, sizeof out->name, "%s", m->pub.name);
    snprintf(out->folder, sizeof out->folder, "%s", m->pub.folder);
    snprintf(out->rel, sizeof out->rel, "%s", m->pub.rel);
    out->loaded = m->pub.loaded; out->failed = m->pub.failed; out->loading = m->loading;
    out->has_default_mix = m->has_mix; out->default_mix = m->mix;
    out->spine = m->pub.spine; out->special = m->pub.special;
    out->objs = m->objs;
}
bool bd2_reg_find_active(const char *name, bd2_active_t *out) {
    bd2_lock();
    reg_mod *m = active_by_name(name);
    if (m && out) active_copy(m, out);
    bd2_unlock();
    return m != NULL;
}
bool bd2_reg_find_rel(const char *rel, bd2_active_t *out, bool *active) {
    bd2_lock();
    reg_mod *m = NULL;
    for (int i = 0; rel && i < g_reg_n && !m; i++) if (!strcmp(g_reg[i]->pub.rel, rel)) m = g_reg[i];
    if (m && out) active_copy(m, out);
    if (active) *active = m && m->active;
    bd2_unlock();
    return m != NULL;
}
bool bd2_reg_begin_load(uint64_t id) {
    bd2_lock();
    reg_mod *m = by_id(id);
    bool ok = m && m->active && !m->loading && !m->pub.loaded && !m->pub.failed;
    if (ok) m->loading = true;
    bd2_unlock();
    return ok;
}
bool bd2_reg_finish_load(uint64_t id, bool ok, const bd2_objs_t *objs, const char *why) {
    bd2_lock();
    reg_mod *m = by_id(id);
    bool stored = false;
    if (m) {
        m->loading = false;
        if (!ok) { m->pub.failed = true; snprintf(m->why, sizeof m->why, "%s", why && *why ? why : "see the log"); bd2_utf8_trim(m->why); }
        else if (m->active) { m->objs = *objs; m->pub.loaded = true; m->pub.failed = false; stored = true; }
    }
    bd2_unlock();
    return stored;
}
bool bd2_reg_name_active(const char *name) { bd2_lock(); bool r = active_by_name(name) != NULL; bd2_unlock(); return r; }
int bd2_reg_retire_inactive(void) {
    objsvec rel = {0};
    bd2_lock();
    for (int i = 0; i < g_reg_n; i++) if (!g_reg[i]->active && !g_reg[i]->loading && BD2_OBJS_ANY(&g_reg[i]->objs)) ov_take(&rel, g_reg[i]);
    bd2_unlock();
    for (int i = 0; i < rel.n; i++) bd2_objs_retire(&rel.v[i]);
    free(rel.v);
    return rel.n;
}
void bd2_reg_touch(uint64_t id, uint64_t now_ms) { bd2_lock(); reg_mod *m = by_id(id); if (m && m->pub.loaded) m->objs.last_used = now_ms; bd2_unlock(); }
bool bd2_reg_unload(uint64_t id, bd2_objs_t *out) {
    bd2_lock();
    reg_mod *m = by_id(id);
    bool ok = m && m->pub.loaded && !m->loading && BD2_OBJS_ANY(&m->objs);
    if (ok) { *out = m->objs; memset(&m->objs, 0, sizeof m->objs); m->pub.loaded = false; }
    bd2_unlock();
    return ok;
}
void bd2_reg_resident(size_t *bytes, int *sets) {
    size_t b = 0; int n = 0;
    bd2_lock();
    for (int i = 0; i < g_reg_n; i++) if (g_reg[i]->pub.loaded && BD2_OBJS_ANY(&g_reg[i]->objs)) { b += g_reg[i]->objs.bytes; n++; }
    bd2_unlock();
    if (bytes) *bytes = b; if (sets) *sets = n;
}
int bd2_reg_loaded_list(bd2_lru_t *out, int cap) {
    int n = 0;
    bd2_lock();
    for (int i = 0; i < g_reg_n && n < cap; i++) {
        reg_mod *m = g_reg[i]; if (!m->pub.loaded || !BD2_OBJS_ANY(&m->objs)) continue;
        out[n].id = m->id; snprintf(out[n].name, sizeof out[n].name, "%s", m->pub.name); out[n].bytes = m->objs.bytes; out[n].last_used = m->objs.last_used; n++;
    }
    bd2_unlock();
    return n;
}
int bd2_reg_active_count(void) { bd2_lock(); int n = g_active_n; bd2_unlock(); return n; }
uint64_t bd2_reg_generation(void) { bd2_lock(); uint64_t g = g_reg_gen; bd2_unlock(); return g; }
int bd2_reg_active_list(bd2_reg_brief_t *out, int cap) {   // name + folder of every active entry
    bd2_lock(); int n = 0;
    for (int i = 0; i < g_reg_n && n < cap; i++) if (g_reg[i]->active) { snprintf(out[n].name, sizeof out[n].name, "%s", g_reg[i]->pub.name); snprintf(out[n].folder, sizeof out[n].folder, "%s", g_reg[i]->pub.folder); n++; }
    bd2_unlock(); return n;
}
int bd2_reg_listed_count(void) { bd2_lock(); int n = g_reg_n; bd2_unlock(); return n; }
void bd2_reg_summary(bd2_reg_summary_t *o) {
    memset(o, 0, sizeof *o);
    bd2_lock();
    o->listed = g_reg_n; o->active = g_active_n; o->fp = fp32(g_reg_fp);
    int game = bd2_game_spine();
    for (int i = 0; i < g_reg_n; i++) {
        if (game && g_reg[i]->pub.skel_version && g_reg[i]->pub.skel_version < game) { o->compat++; if (g_reg[i]->active) o->compat_active++; }
        if (!g_reg[i]->pub.enabled) o->off++;
        if (g_reg[i]->active && g_reg[i]->pub.failed) o->failed++;
        if (g_reg[i]->active && g_reg[i]->pub.special) o->special++;
    }
    bd2_unlock();
}
int bd2_reg_failed_text(char *out, size_t cap, int max) {   // "  target 'rel': reason\n" per active entry whose load failed
    size_t n = 0; int k = 0, shown = 0; if (cap) out[0] = 0;
    const size_t tail = 32;   // room kept for the "(+N more)" line
    bd2_lock();
    for (int i = 0; i < g_reg_n; i++) {
        reg_mod *m = g_reg[i]; if (!m->active || !m->pub.failed) continue;
        k++;
        if (shown >= max || n + tail >= cap) continue;
        char ln[1400]; int l = snprintf(ln, sizeof ln, "  %s '%s': %s\n", m->pub.name, m->pub.rel, m->why[0] ? m->why : "see the log");
        if (l < 0) continue;
        if ((size_t)l >= sizeof ln) { ln[sizeof ln - 2] = 0; bd2_utf8_trim(ln); l = (int)strlen(ln); ln[l++] = '\n'; ln[l] = 0; }
        if (n + (size_t)l + tail >= cap) continue;   // whole lines only
        memcpy(out + n, ln, (size_t)l + 1); n += (size_t)l; shown++;
    }
    bd2_unlock();
    if (k > shown && n + tail <= cap) snprintf(out + n, cap - n, "  (+%d more)\n", k - shown);
    return k;
}
void bd2_reg_folders_for(const char *name, int *total, int *enabled) {   // every registered folder for a target
    int t = 0, e = 0;
    bd2_lock();
    for (int i = 0; i < g_reg_n; i++) if (!strcasecmp(g_reg[i]->pub.name, name)) { t++; if (g_reg[i]->pub.enabled) e++; }
    bd2_unlock();
    if (total) *total = t; if (enabled) *enabled = e;
}

// ---------------------------------------------------------------- spine assets seen this session ----
static strvec g_seen;
bool bd2_seen_note(const char *name) {
    bd2_lock();
    bool added = sv_find(&g_seen, name) < 0;
    if (added) sv_push(&g_seen, name);
    bd2_unlock();
    return added;
}
int bd2_seen_count(void) { bd2_lock(); int n = g_seen.n; bd2_unlock(); return n; }
char *bd2ml_seen_assets(void) {
    bd2_lock();
    sbuf s = {0}; sb_putc(&s, 0); s.n = 0;
    for (int i = 0; i < g_seen.n; i++) {
        reg_mod *m = active_by_name(g_seen.v[i]);
        sb_puts(&s, g_seen.v[i]); sb_putc(&s, '\t');
        if (m) sb_puts(&s, m->pub.rel);
        sb_putc(&s, '\n');
    }
    bd2_unlock();
    if (!s.b) { s.b = malloc(1); if (s.b) s.b[0] = 0; }
    return s.b;
}
