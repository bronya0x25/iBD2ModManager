// texcache_test.c -- core/texcache.c on the host (regtest/run.sh): the memo of baked pages and the sweep.
//   texcache_test <scratch folder>
#include "texcache.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/time.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void mkdirs(const char *p) { char b[1200]; snprintf(b, sizeof b, "mkdir -p '%s'", p); if (system(b)) { printf("mkdir failed\n"); exit(2); } }
static void put(const char *path, const char *data, size_t n) { FILE *f = fopen(path, "wb"); if (!f) { printf("cannot write %s\n", path); exit(2); } fwrite(data, 1, n, f); fclose(f); }
static bool exists(const char *p) { struct stat st; return stat(p, &st) == 0; }
static void age(const char *p, int seconds) { struct timeval tv[2]; gettimeofday(&tv[0], NULL); tv[0].tv_sec -= seconds; tv[1] = tv[0]; utimes(p, tv); }
// A page PNG (any bytes do: only the bytes are hashed) and its baked file, made old enough for the sweep.
static void page(const char *base, const char *rel, const char *content, char name[33]) {
    char p[1200], dir[1200]; snprintf(p, sizeof p, "%s/%s", base, rel); snprintf(dir, sizeof dir, "%s", p); *strrchr(dir, '/') = 0; mkdirs(dir);
    put(p, content, strlen(content));
    bd2_tc_key((const unsigned char *)content, strlen(content), name);
    char t[1200]; bd2_tc_file(base, name, t, sizeof t); put(t, "BD2TEX03", 8); age(t, 120);
}
static void note(const char *base, const char *rel, const char *name) {
    char p[1200]; snprintf(p, sizeof p, "%s/%s", base, rel); struct stat st; stat(p, &st); bd2_tc_note(base, p, &st, name);
}
static bool known(const char *base, const char *rel, char name[33]) {
    char p[1200]; snprintf(p, sizeof p, "%s/%s", base, rel); struct stat st; if (stat(p, &st)) return false; return bd2_tc_known(base, p, &st, name);
}
static bool baked(const char *base, const char *name) { char t[1200]; bd2_tc_file(base, name, t, sizeof t); return exists(t); }

int main(int argc, char **argv) {
    if (argc < 2) { printf("usage: texcache_test <scratch folder>\n"); return 2; }
    char root[1000], base[1100], moved[1100], cmd[2300];
    snprintf(root, sizeof root, "%s", argv[1]); snprintf(cmd, sizeof cmd, "rm -rf '%s'", root); system(cmd);
    snprintf(base, sizeof base, "%s/A1/Documents", root); snprintf(moved, sizeof moved, "%s/B2/Documents", root);
    char d[1200]; snprintf(d, sizeof d, "%s/cache/tex", base); mkdirs(d);

    // the name is the old one: SHA-256 of the bytes and the int32 1
    char k[33]; bd2_tc_key((const unsigned char *)"abc", 3, k);
    CHECK(strlen(k) == 32, "key length %zu", strlen(k));

    char ka[33], kb[33], kc[33], kon[33], ko[33], kn[33], kx[33];
    page(base, "mods/A/p.png", "page A", ka);
    page(base, "mods/B/p.png", "page B", kb);
    page(base, "mods/C/p.png", "page A", kc);          // the same bytes as A: one shared file
    page(base, "mods/Off/p.png", "page off", kon);     // a mod that is switched off: its PNG stays
    CHECK(!strcmp(ka, kc), "same bytes, same name");
    note(base, "mods/A/p.png", ka); note(base, "mods/B/p.png", kb); note(base, "mods/C/p.png", kc); note(base, "mods/Off/p.png", kon);

    // the memo is kept with paths inside Documents and survives a reload
    char got[33];
    CHECK(known(base, "mods/A/p.png", got) && !strcmp(got, ka), "A known");
    bd2_tc_reset();
    CHECK(known(base, "mods/B/p.png", got) && !strcmp(got, kb), "B known after a reload");
    char memo[1200]; snprintf(memo, sizeof memo, "%s/cache/tex/pages.txt", base);
    FILE *f = fopen(memo, "r"); char line[2000] = ""; bool rel_only = true;
    while (f && fgets(line, sizeof line, f)) if (strstr(line, root)) rel_only = false;
    if (f) fclose(f);
    CHECK(rel_only, "pages.txt holds no absolute path");

    // a page whose PNG changed is not known any more
    snprintf(d, sizeof d, "%s/mods/B/p.png", base); age(d, 30);
    CHECK(!known(base, "mods/B/p.png", got), "B changed (mtime)");
    note(base, "mods/B/p.png", kb);

    // an orphan (no PNG names it, old) and a fresh file (written since the pass started) in the folder
    char t[1200];
    bd2_tc_key((const unsigned char *)"gone long ago", 13, ko); bd2_tc_file(base, ko, t, sizeof t); put(t, "x", 1); age(t, 120);
    bd2_tc_key((const unsigned char *)"just written", 12, kn); bd2_tc_file(base, kn, t, sizeof t); put(t, "x", 1);

    // delete mod B and mod A (C still holds A's bytes)
    snprintf(cmd, sizeof cmd, "rm -rf '%s/mods/B' '%s/mods/A'", base, base); system(cmd);
    bd2_tc_sweep_t r; time_t start = time(NULL) - 5;
    CHECK(bd2_tc_sweep(base, start, &r), "sweep ran");
    CHECK(r.removed == 2 && r.forgotten == 2, "removed %d (2), forgotten %d (2)", r.removed, r.forgotten);
    CHECK(!baked(base, kb), "B's page went with B");
    CHECK(!baked(base, ko), "the orphan went");
    CHECK(baked(base, ka), "A's bytes stay: C uses them");
    CHECK(baked(base, kon), "the switched-off mod's page stays");
    CHECK(baked(base, kn), "a file newer than the pass stays");
    int lines = 0; f = fopen(memo, "r"); while (f && fgets(line, sizeof line, f)) lines++; if (f) fclose(f);
    CHECK(lines == 2, "pages.txt compacted to one line per PNG: %d (2)", lines);
    bd2_tc_reset();
    CHECK(!known(base, "mods/A/p.png", got), "A forgotten on disk too");
    CHECK(known(base, "mods/C/p.png", got) && !strcmp(got, kc), "C still known");

    // the 0.6.x index: absolute paths of an older data folder, no names. Its PNGs that still exist are hashed once.
    page(base, "mods/Old/p.png", "page old", kx);
    snprintf(d, sizeof d, "%s/mods/Old/p.png", base); struct stat st; stat(d, &st);
    char idx[1200]; snprintf(idx, sizeof idx, "%s/cache/tex/index.txt", base);
    f = fopen(idx, "w");
    fprintf(f, "%lld %lld 1 a4 /var/mobile/Containers/Data/Application/0LD/Documents/mods/Old/p.png\n", (long long)st.st_size, (long long)st.st_mtime);
    fprintf(f, "12 34 1 a4 /var/mobile/Containers/Data/Application/0LD/Documents/mods/Gone/p.png\n");
    fclose(f);
    bd2_tc_reset();
    CHECK(bd2_tc_sweep(base, start, &r), "sweep with the old index");
    CHECK(r.migrated == 1, "migrated %d (1)", r.migrated);
    CHECK(baked(base, kx), "the old index's page stays");
    CHECK(!exists(idx), "index.txt deleted");
    CHECK(known(base, "mods/Old/p.png", got) && !strcmp(got, kx), "the old index's page is in the memo");

    // the app's data folder moves (a phone installs the app again): the memo still knows every page
    snprintf(d, sizeof d, "%s/B2", root); mkdirs(d);
    if (rename(base, moved)) { printf("rename failed\n"); return 2; }
    bd2_tc_reset();
    CHECK(known(moved, "mods/C/p.png", got) && !strcmp(got, kc), "C known in the moved folder");
    CHECK(bd2_tc_sweep(moved, start, &r) && r.removed == 0 && r.forgotten == 0, "nothing removed after the move (removed %d, forgotten %d)", r.removed, r.forgotten);

    // no mods folder: nothing is decided
    snprintf(cmd, sizeof cmd, "rm -rf '%s/mods'", moved); system(cmd);
    bd2_tc_reset();
    CHECK(!bd2_tc_sweep(moved, start, &r) && baked(moved, kc), "no mods folder: nothing deleted");

    // every mod deleted: every page goes
    snprintf(d, sizeof d, "%s/mods", moved); mkdirs(d);
    CHECK(bd2_tc_sweep(moved, start, &r) && !baked(moved, kc) && !baked(moved, kon) && !baked(moved, kx), "all mods gone: all pages gone (removed %d)", r.removed);

    snprintf(cmd, sizeof cmd, "rm -rf '%s'", root); system(cmd);
    if (fails) { printf("texcache_test: %d FAILED\n", fails); return 1; }
    printf("texcache_test: ALL OK\n");
    return 0;
}
