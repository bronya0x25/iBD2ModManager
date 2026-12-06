// storage_test.c -- core/storage.c with core/texcache.c on the host (regtest/run.sh): what each mod and its cache
// files take, which cache file belongs to which mod, and the pruning by mod.
//   storage_test <scratch folder>
#include "storage.h"
#include "texcache.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/time.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void mkdirs(const char *p) { char b[1400]; snprintf(b, sizeof b, "mkdir -p '%s'", p); if (system(b)) { printf("mkdir failed\n"); exit(2); } }
static void put(const char *path, const char *data, size_t n) {
    char dir[1400]; snprintf(dir, sizeof dir, "%s", path); *strrchr(dir, '/') = 0; mkdirs(dir);
    FILE *f = fopen(path, "wb"); if (!f) { printf("cannot write %s\n", path); exit(2); } fwrite(data, 1, n, f); fclose(f);
}
static bool exists(const char *base, const char *rel) { char p[1400]; snprintf(p, sizeof p, "%s/%s", base, rel); struct stat st; return lstat(p, &st) == 0; }
static long long size_of(const char *base, const char *rel) { char p[1400]; snprintf(p, sizeof p, "%s/%s", base, rel); struct stat st; return stat(p, &st) ? -1 : (long long)st.st_size; }
// A file of a mod.
static void file(const char *base, const char *rel, const char *content) { char p[1400]; snprintf(p, sizeof p, "%s/%s", base, rel); put(p, content, strlen(content)); }
// A page PNG of a mod (any bytes do: only the bytes are hashed), its baked file of `tex_bytes` bytes and its memo line.
// `name` gets the page's name.
static void page(const char *base, const char *rel, const char *content, size_t tex_bytes, char name[33]) {
    char p[1400], t[1400]; snprintf(p, sizeof p, "%s/%s", base, rel); put(p, content, strlen(content));
    bd2_tc_key((const unsigned char *)content, strlen(content), name);
    bd2_tc_file(base, name, t, sizeof t);
    char *fill = calloc(1, tex_bytes ? tex_bytes : 1); put(t, fill, tex_bytes); free(fill);
    struct stat st; stat(p, &st); bd2_tc_note(base, p, &st, name);
}
// An entry of the skeleton cache made from the skeleton file at `rel` (which must exist), `payload` bytes of binary.
static void skel_entry(const char *base, const char *key, const char *rel, size_t payload, const char *magic) {
    char p[1400], src[1400]; snprintf(p, sizeof p, "%s/cache/skel/%s.skel", base, key); snprintf(src, sizeof src, "%s/%s", base, rel);
    struct stat st; if (stat(src, &st)) { printf("no source %s\n", src); exit(2); }
    bd2_skelhdr_t hd; memset(&hd, 0, sizeof hd); memcpy(hd.magic, magic, 8); hd.path_len = (uint32_t)strlen(rel); hd.hdr_len = (uint32_t)(sizeof hd + hd.path_len);
    hd.json_size = (int64_t)st.st_size; hd.json_mtime = (int64_t)st.st_mtime; hd.skel_size = (uint32_t)payload; hd.target = 402;
    size_t n = sizeof hd + hd.path_len + payload; char *b = calloc(1, n); memcpy(b, &hd, sizeof hd); memcpy(b + sizeof hd, rel, hd.path_len);
    put(p, b, n); free(b);
}
static const bd2ml_mod_storage_t *mod_of(const bd2ml_storage_t *s, const char *rel) {
    for (int i = 0; i < s->n_mods; i++) if (!strcmp(s->mods[i].rel, rel)) return &s->mods[i];
    return NULL;
}
// How many of a mod's cache files have `users` users, and the bytes of all of them.
static int with_users(const bd2ml_storage_t *s, const bd2ml_mod_storage_t *m, int users) {
    int n = 0; for (int i = 0; i < m->cache_n; i++) if (s->cache[s->uses[m->cache_first + i]].users == users) n++;
    return n;
}
static long long cache_total(const bd2ml_storage_t *s) { long long t = 0; for (int i = 0; i < s->n_cache; i++) t += s->cache[i].bytes; return t; }
static int cache_without_user(const bd2ml_storage_t *s) { int n = 0; for (int i = 0; i < s->n_cache; i++) if (!s->cache[i].users) n++; return n; }

int main(int argc, char **argv) {
    if (argc < 2) { printf("usage: storage_test <scratch folder>\n"); return 2; }
    char base[1200]; snprintf(base, sizeof base, "%s/base", argv[1]);
    char cmd[1400]; snprintf(cmd, sizeof cmd, "rm -rf '%s'", base); if (system(cmd)) return 2;
    mkdirs(base); bd2_tc_reset();
    char dir[1400]; snprintf(dir, sizeof dir, "%s/cache/tex", base); mkdirs(dir); snprintf(dir, sizeof dir, "%s/cache/skel", base); mkdirs(dir);

    // Three mods. A is in use, B (inside a grouping folder) and C are not. A and B hold the same page (s.png). D was
    // deleted and left a page and a skeleton entry. M was moved by hand after its page was baked, so its line names a
    // path that is gone. One baked file and one skeleton file are of nobody's records.
    char nA[33], nS[33], nS2[33], nB[33], nC[33], nD[33], nM[33];
    file(base, "mods/A/char000101.modfile", "{}"); file(base, "mods/A/a.json", "{\"skeleton\":1}"); file(base, "mods/A/.hidden", "xyz");
    page(base, "mods/A/a.png", "PAGE-A", 1000, nA); page(base, "mods/A/textures/s.png", "PAGE-SHARED", 4000, nS);
    file(base, "mods/grp/B/char000101.modfile", "{}"); file(base, "mods/grp/B/b.json", "{\"skeleton\":22}");
    page(base, "mods/grp/B/b.png", "PAGE-B", 2000, nB); page(base, "mods/grp/B/s.png", "PAGE-SHARED", 4000, nS2);
    page(base, "mods/grp/B/b_copy.png", "PAGE-B", 2000, nB);                                   // the same page twice in one mod
    file(base, "mods/C/char000201.modfile", "{}"); file(base, "mods/C/c.json", "{\"skeleton\":333}");
    page(base, "mods/C/c.png", "PAGE-C", 3000, nC);
    file(base, "mods/D/d.json", "{}"); page(base, "mods/D/d.png", "PAGE-D", 500, nD);
    file(base, "mods/M/char000301.modfile", "{}"); page(base, "mods/M/m.png", "PAGE-M", 700, nM);
    file(base, "mods/Mod..v2/x.txt", "x");                                                     // two dots inside a name are no ".."
    CHECK(!strcmp(nS, nS2), "one page, one name");
    skel_entry(base, "aaaa", "mods/A/a.json", 100, BD2_SKEL_MAGIC);
    skel_entry(base, "cccc", "mods/C/c.json", 300, BD2_SKEL_MAGIC);
    skel_entry(base, "dddd", "mods/D/d.json", 50, BD2_SKEL_MAGIC);
    skel_entry(base, "bbbb", "mods/grp/B/b.json", 200, BD2_SKEL_MAGIC);
    skel_entry(base, "oldf", "mods/A/a.json", 70, "BD2SKEL2");                                 // an entry of an older format
    file(base, "mods/grp/B/b.json", "{\"skeleton\":22, \"changed\":true}");                     // B's skeleton changed since its entry was made
    snprintf(cmd, sizeof cmd, "rm -rf '%s/mods/D' && mkdir -p '%s/mods/moved' && mv '%s/mods/M' '%s/mods/moved/M'", base, base, base, base); if (system(cmd)) return 2;   // D is deleted, M is moved
    file(base, "cache/tex/ffffffffffffffffffffffffffffffff.tex", "unknown!");                   // 8 bytes nobody's line names
    file(base, "cache/tex/notes.tmp", "x"); file(base, "cache/skel/half.skel.tmp.7", "x");     // not cache files

    char fA[1400], fB[1400], fC[1400], fM[1400];
    snprintf(fA, sizeof fA, "%s/mods/A", base); snprintf(fB, sizeof fB, "%s/mods/grp/B", base); snprintf(fC, sizeof fC, "%s/mods/C", base); snprintf(fM, sizeof fM, "%s/mods/moved/M", base);
    const bd2_stor_mod_t mods[4] = { { "A", fA, true }, { "grp/B", fB, false }, { "C", fC, false }, { "moved/M", fM, true } };
    long long skel_hdr = (long long)sizeof(bd2_skelhdr_t);
    char tA[80], tS[80], tB[80], tC[80], tD[80], tM[80];
    snprintf(tA, sizeof tA, "cache/tex/%s.tex", nA); snprintf(tS, sizeof tS, "cache/tex/%s.tex", nS); snprintf(tB, sizeof tB, "cache/tex/%s.tex", nB);
    snprintf(tC, sizeof tC, "cache/tex/%s.tex", nC); snprintf(tD, sizeof tD, "cache/tex/%s.tex", nD); snprintf(tM, sizeof tM, "cache/tex/%s.tex", nM);

    {   // the scan
        bd2ml_storage_t *s = bd2_storage_scan(base, mods, 4);
        CHECK(s && s->n_mods == 4, "scan");
        if (!s) return 1;
        const bd2ml_mod_storage_t *a = mod_of(s, "A"), *b = mod_of(s, "grp/B"), *c = mod_of(s, "C"), *m = mod_of(s, "moved/M");
        CHECK(a == &s->mods[0] && b == &s->mods[1] && c == &s->mods[2] && m == &s->mods[3], "the mods come in the order given");
        CHECK(a->files == 5 && a->bytes == 2 + 14 + 3 + 6 + 11, "A: %d files, %lld bytes (a dot file counts, a folder below is walked)", a->files, a->bytes);
        CHECK(b->files == 5 && b->bytes == 2 + 31 + 6 + 11 + 6, "B: %d files, %lld bytes", b->files, b->bytes);
        CHECK(c->files == 3 && c->bytes == 2 + 16 + 6, "C: %d files, %lld bytes", c->files, c->bytes);
        CHECK(m->files == 2 && m->bytes == 2 + 6 && m->cache_n == 0, "M: %d files, and no cache file is its own until a pass lists it under its new path", m->files);
        CHECK(s->n_cache == 7 + 5, "%d cache files: seven baked pages (A, shared, B, C, D, M, unknown) and five skeleton files", s->n_cache);
        CHECK(a->cache_n == 3 && a->cache_bytes == 1000 + 4000 + skel_hdr + 13 + 100, "A: %d cache files, %lld bytes (its page, the shared page, its skeleton)", a->cache_n, a->cache_bytes);
        CHECK(b->cache_n == 2 && b->cache_bytes == 2000 + 4000, "B: %d cache files, %lld bytes (one page held twice counts once, the entry of the changed skeleton is not its any more)", b->cache_n, b->cache_bytes);
        CHECK(c->cache_n == 2 && c->cache_bytes == 3000 + skel_hdr + 13 + 300, "C: %d cache files, %lld bytes", c->cache_n, c->cache_bytes);
        CHECK(with_users(s, a, 2) == 1 && with_users(s, a, 1) == 2 && with_users(s, b, 2) == 1 && with_users(s, b, 1) == 1 && with_users(s, c, 1) == 2, "the shared page has two users, every other file one");
        CHECK(s->n_uses == 7, "%d uses", s->n_uses);
        CHECK(cache_without_user(s) == 6, "%d files without a user (D's page and skeleton, M's page, the unknown page, B's stale entry, the old-format entry)", cache_without_user(s));
        CHECK(cache_total(s) == 1000 + 4000 + 2000 + 3000 + 500 + 700 + 8 + (skel_hdr + 13 + 100) + (skel_hdr + 13 + 300) + (skel_hdr + 13 + 50) + (skel_hdr + 17 + 200) + (skel_hdr + 13 + 70), "all cache files: %lld bytes", cache_total(s));
        int kinds[2] = {0, 0}; for (int i = 0; i < s->n_cache; i++) if (s->cache[i].kind == 0 || s->cache[i].kind == 1) kinds[s->cache[i].kind]++;
        CHECK(kinds[0] == 7 && kinds[1] == 5, "kinds: %d pages, %d skeletons", kinds[0], kinds[1]);
        bd2ml_storage_free(s);
    }
    {   // no mods at all: sizes of the caches still come, with no user anywhere
        bd2ml_storage_t *s = bd2_storage_scan(base, NULL, 0);
        CHECK(s && s->n_mods == 0 && s->n_cache == 12 && s->n_uses == 0 && cache_without_user(s) == 12, "a scan without mods");
        bd2ml_storage_free(s); bd2ml_storage_free(NULL);
    }
    {   // a deleted mod: D's page and skeleton go, and nothing else, also not what the moved M left under its old path
        bd2ml_cache_pruned_t r;
        const char *none[5] = { "A", "grp/B", "C/../A", "/A", "" };                               // still there, or no path below mods/
        CHECK(bd2_storage_drop_deleted(base, none, 5, &r) && r.pages == 0 && r.skels == 0 && r.bytes == 0, "a folder that is still there loses nothing");
        CHECK(exists(base, tA) && exists(base, tB) && exists(base, "cache/skel/aaaa.skel"), "A's and B's files stay");
        const char *gone[2] = { "D", "Mod..v2/never" };
        CHECK(bd2_storage_drop_deleted(base, gone, 2, &r), "drop D");
        CHECK(r.pages == 1 && r.skels == 1 && r.bytes == 500 + (skel_hdr + 13 + 50), "D: %d page(s), %d skeleton(s), %lld bytes", r.pages, r.skels, r.bytes);
        CHECK(!exists(base, tD) && !exists(base, "cache/skel/dddd.skel"), "D's files are deleted");
        CHECK(exists(base, tA) && exists(base, tS) && exists(base, tB) && exists(base, tC) && exists(base, "cache/skel/aaaa.skel") && exists(base, "cache/skel/cccc.skel") && exists(base, "cache/skel/bbbb.skel"), "every other mod's files stay");
        CHECK(exists(base, tM), "the page of the moved mod stays: the next pass finds it again under the new path");
        CHECK(exists(base, "cache/tex/ffffffffffffffffffffffffffffffff.tex") && exists(base, "cache/skel/oldf.skel") && exists(base, "cache/tex/notes.tmp") && exists(base, "cache/skel/half.skel.tmp.7"), "what no record attributes is not touched");
        CHECK(bd2_storage_drop_deleted(base, gone, 2, &r) && r.pages == 0 && r.skels == 0 && r.bytes == 0, "a second run finds nothing");
        CHECK(bd2_storage_drop_deleted(base, NULL, 0, &r) && r.pages == 0, "no mods, nothing to do");
        bd2ml_storage_t *s = bd2_storage_scan(base, mods, 4);
        CHECK(s && s->n_cache == 10 && cache_without_user(s) == 4 && s->n_uses == 7, "after it: %d cache files, %d without a user", s ? s->n_cache : -1, s ? cache_without_user(s) : -1);
        bd2ml_storage_free(s);
    }
    {   // the mods folder cannot be read: nothing is decided
        char other[1300]; snprintf(other, sizeof other, "%s/nomods", argv[1]); snprintf(cmd, sizeof cmd, "rm -rf '%s'", other); if (system(cmd)) return 2;
        snprintf(dir, sizeof dir, "%s/cache/tex", other); mkdirs(dir); file(other, "cache/tex/00000000000000000000000000000000.tex", "x");
        bd2ml_cache_pruned_t r; bd2_tc_reset(); const char *x[1] = { "X" };
        CHECK(!bd2_storage_prune_unused(other, NULL, 0, &r) && r.pages == 0 && exists(other, "cache/tex/00000000000000000000000000000000.tex"), "no mods folder: nothing deleted");
        CHECK(!bd2_storage_drop_deleted(other, x, 1, &r) && r.pages == 0, "no mods folder: nothing dropped");
        bd2_tc_reset();
    }
    {   // the caches of the mods not in use: B's and C's own files go, the page B shares with A stays
        bd2ml_cache_pruned_t r;
        CHECK(bd2_storage_prune_unused(base, mods, 4, &r), "prune unused");
        CHECK(r.pages == 2 && r.skels == 2 && r.bytes == 2000 + 3000 + (skel_hdr + 13 + 300) + (skel_hdr + 17 + 200), "unused: %d page(s), %d skeleton(s), %lld bytes", r.pages, r.skels, r.bytes);
        CHECK(!exists(base, tB) && !exists(base, tC) && !exists(base, "cache/skel/cccc.skel"), "B's and C's own files are deleted");
        CHECK(!exists(base, "cache/skel/bbbb.skel"), "and the entry of B's changed skeleton, which nothing can read any more");
        CHECK(exists(base, tA) && exists(base, tS) && exists(base, "cache/skel/aaaa.skel") && size_of(base, tS) == 4000, "A's files stay, the shared page among them");
        CHECK(exists(base, tM), "the page of the moved mod in use stays");
        CHECK(exists(base, "cache/tex/ffffffffffffffffffffffffffffffff.tex") && exists(base, "cache/skel/oldf.skel"), "what no record attributes is not touched");
        CHECK(exists(base, "mods/grp/B/b.png") && exists(base, "mods/C/c.png") && exists(base, "mods/C/c.json"), "no mod file is touched");
        char p[1400], name[33]; struct stat st;
        snprintf(p, sizeof p, "%s/mods/grp/B/b.png", base); stat(p, &st); CHECK(!bd2_tc_known(base, p, &st, name), "B's page is forgotten: it is baked again when B is next used");
        snprintf(p, sizeof p, "%s/mods/grp/B/s.png", base); stat(p, &st); CHECK(!bd2_tc_known(base, p, &st, name), "B's line of the shared page is forgotten too");
        snprintf(p, sizeof p, "%s/mods/A/textures/s.png", base); stat(p, &st); CHECK(bd2_tc_known(base, p, &st, name) && !strcmp(name, nS), "A's line of the shared page stays");
        bd2_tc_reset();                                                                          // and so says the memo on disk
        snprintf(p, sizeof p, "%s/mods/A/a.png", base); stat(p, &st); CHECK(bd2_tc_known(base, p, &st, name) && !strcmp(name, nA), "A's page is known after a reload of the memo");
        snprintf(p, sizeof p, "%s/mods/C/c.png", base); stat(p, &st); CHECK(!bd2_tc_known(base, p, &st, name), "C's page is not");
        CHECK(bd2_storage_prune_unused(base, mods, 4, &r) && r.pages == 0 && r.skels == 0, "a second run finds nothing");
        bd2ml_storage_t *s = bd2_storage_scan(base, mods, 4);
        const bd2ml_mod_storage_t *a = s ? mod_of(s, "A") : NULL, *b = s ? mod_of(s, "grp/B") : NULL, *c = s ? mod_of(s, "C") : NULL;
        CHECK(s && a && a->cache_n == 3 && b->cache_n == 0 && b->cache_bytes == 0 && c->cache_n == 0 && with_users(s, a, 1) == 3, "after it A has its three files to itself, B and C have none");
        CHECK(s && b->files == 5 && c->files == 3 && s->n_cache == 6, "the mods themselves are as before, %d cache files are left", s ? s->n_cache : -1);
        bd2ml_storage_free(s);
    }
    {   // with no mod in use, every file that is some mod's goes
        const bd2_stor_mod_t off[1] = { { "A", fA, false } };
        bd2ml_cache_pruned_t r;
        CHECK(bd2_storage_prune_unused(base, off, 1, &r) && r.pages == 2 && r.skels == 1, "nothing in use: %d page(s), %d skeleton(s)", r.pages, r.skels);
        CHECK(!exists(base, tA) && !exists(base, tS) && !exists(base, "cache/skel/aaaa.skel"), "A's files are deleted");
        CHECK(exists(base, "cache/tex/ffffffffffffffffffffffffffffffff.tex") && exists(base, "cache/skel/oldf.skel") && exists(base, tM), "the unknown page, the old-format entry and the moved mod's page stay");
    }
    {   // the moved mod's old folder named as deleted: now its page goes
        const char *m[1] = { "M" }; bd2ml_cache_pruned_t r;
        CHECK(bd2_storage_drop_deleted(base, m, 1, &r) && r.pages == 1 && r.bytes == 700 && !exists(base, tM), "M under its old path: %d page(s)", r.pages);
    }
    printf(fails ? "storage_test: %d FAILED\n" : "storage_test: ALL OK\n", fails);
    return fails ? 1 : 0;
}
