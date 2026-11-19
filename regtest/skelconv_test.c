// Host-side test of core/skelconv.c (the Spine converters in the dylib: 4.1 JSON -> 4.1 binary, 4.1 binary -> 4.2 binary).
//
//   skelconv_test <in.json> <out.skel>          converts one file (exit = the converter's code: 0, 1 broken, 2 unsupported)
//   skelconv_test --check <dir> <ref_dir>       converts every .json under <dir> and compares the bytes with
//                                               <ref_dir>/<same relative path>.skel, the Python tool's output
//                                               (tools/spine_json2skel.py); exit 1 on any difference or failure
//
// Spine 4.1 binary -> Spine 4.2 binary (bd2_skel_41to42, the port of tools/spine_skel41to42.py) and bd2_skel_version:
//
//   skelconv_test --to42 <in.skel> [<out.skel>] converts one file (exit = the converter's code: 0, 1 not a 4.1 skeleton
//                                               or broken, 2 the 4.2 binary cannot carry it); without <out.skel> it
//                                               only says the result
//   skelconv_test --check42 <mods> <ref_dir>    converts every .skel under <mods> that names Spine 4.1 and compares the
//                                               bytes with <ref_dir>/<same relative path>.42.skel, and every
//                                               <ref_dir>/**.41.skel with the .42.skel beside it (the Python tool's
//                                               outputs); also reads the version of every .json under <mods>; exit 1 on
//                                               any difference, failure or missing reference
//   skelconv_test --versions <v> <file>...      bd2_skel_version of every file must be <v> (401, 402, 0 for none)
//   skelconv_test --selftest                    bd2_skel_version on built-in inputs, the hand-built skeletons below with
//                                               the results they must give, and inputs built to cost time or memory
//   skelconv_test --synth <dir>                 writes the hand-built 4.1 skeletons, for a comparison with the Python tool
//   skelconv_test --mutants <in.skel> <pack> <count>   writes <count> damaged copies of a small skeleton into <pack>, and
//                                               into <pack>.tsv per copy: offset, length, our result, output length, CRC-32
//                                               (regtest/run.sh has the Python tool convert the same copies)
//   skelconv_test --robust [<variants>] <in.skel>...   cuts every file at many offsets (every offset of the first 4 KiB,
//                                               3000 spread over the rest, the last 64) and damages <variants> copies
//                                               (default 4000, fixed seed, three in four within the first 64 KiB): the
//                                               converter must answer 0, 1 or 2 every time, give an output exactly
//                                               when it answers 0, stay within the time and memory limits and free what
//                                               it took. Build it with -DSKELCONV_TRACK (this file alone, it then
//                                               includes skelconv.c and counts its allocations) and
//                                               -fsanitize=address,undefined, so that a read outside the input stops it.
#include "skelconv.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>
#include <setjmp.h>
#include <math.h>
#include <dirent.h>
#include <sys/stat.h>
#include <time.h>

// ---- SKELCONV_TRACK: the converter's allocations, counted. skelconv.c is compiled as part of this file with its
// malloc, calloc, realloc and free going through the counters below. Every header it includes is included above, so
// the four names are only replaced in its own code.
#ifdef SKELCONV_TRACK
static struct { void *p; size_t n; } t_live[128];
static size_t t_now, t_peak, t_largest, t_count;
static void t_reset(void) { t_peak = t_now; t_largest = 0; t_count = 0; }
static void t_add(void *p, size_t n) {
    for (int i = 0; i < 128; i++) if (!t_live[i].p) {
        t_live[i].p = p; t_live[i].n = n; t_now += n; t_count++;
        if (t_now > t_peak) t_peak = t_now;
        if (n > t_largest) t_largest = n;
        return;
    }
    fprintf(stderr, "skelconv_test: more than 128 allocations alive at once\n"); abort();
}
static size_t t_del(void *p) {
    for (int i = 0; i < 128; i++) if (t_live[i].p == p) { size_t n = t_live[i].n; t_live[i].p = NULL; t_now -= n; return n; }
    fprintf(stderr, "skelconv_test: a block was freed that was not allocated\n"); abort();
}
static void *t_malloc(size_t n) { void *p = malloc(n); if (p) t_add(p, n); return p; }
static void *t_calloc(size_t a, size_t b) { void *p = calloc(a, b); if (p) t_add(p, a * b); return p; }
static void *t_realloc(void *o, size_t n) {
    void *p = realloc(o, n); if (!p) return NULL;
    size_t old = o ? t_del(o) : 0;
    if (n > old && t_now + old + n > t_peak) t_peak = t_now + old + n;   // a block that grows may be held twice while it moves
    t_add(p, n); return p;
}
static void t_free(void *p) { if (p) t_del(p); free(p); }
#define malloc t_malloc
#define calloc t_calloc
#define realloc t_realloc
#define free t_free
#include "skelconv.c"
#undef malloc
#undef calloc
#undef realloc
#undef free
#define conv_free t_free
#else
#define conv_free free
#endif

static unsigned char *read_all(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb"); if (!f) return NULL;
    fseek(f, 0, SEEK_END); long len = ftell(f); fseek(f, 0, SEEK_SET);
    unsigned char *b = malloc((size_t)len + 1); if (b && fread(b, 1, (size_t)len, f) != (size_t)len) { free(b); b = NULL; }
    fclose(f); if (b) { b[len] = 0; *n = (size_t)len; } return b;
}
static double now_ms(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6; }
static bool ends_with(const char *s, const char *suffix) { size_t a = strlen(s), b = strlen(suffix); return a >= b && !strcasecmp(s + a - b, suffix); }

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
    free(ref); conv_free(out); free(b);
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

// ---------------------------------------------------------------- --check42 ----
static struct { int skel41, skel_other, json41, json_other, converted, same, differ, failed, missing, restated, shown; double in, out, ms; size_t worst_peak, worst_peak_in; } k42;
// Converts one 4.1 binary and compares it with the Python tool's output at `refpath`.
static void check42_one(const unsigned char *b, size_t n, const char *rel, const char *refpath) {
    unsigned char *out = NULL; size_t outlen = 0, peak = 0; char err[240]; int restated = 0;
    double t0 = now_ms(); int rc = bd2_skel_41to42(b, n, &out, &outlen, err, sizeof err, &restated, &peak); double ms = now_ms() - t0;
    k42.converted++; k42.ms += ms; k42.in += (double)n;
    if ((double)peak / (double)(n ? n : 1) > (double)k42.worst_peak / (double)(k42.worst_peak_in ? k42.worst_peak_in : 1)) { k42.worst_peak = peak; k42.worst_peak_in = n; }
    size_t rn = 0; unsigned char *ref = read_all(refpath, &rn); bool show = k42.shown < 20;
    if (!ref) { k42.missing++; if (show) { printf("MISSING %s: no reference %s (ours: rc %d)\n", rel, refpath, rc); k42.shown++; } }
    else if (rc) { k42.failed++; if (show) { printf("FAIL %s: rc %d: %s, but the Python tool converted it\n", rel, rc, err); k42.shown++; } }
    else if (rn != outlen || memcmp(ref, out, outlen)) {
        size_t i = 0; while (i < rn && i < outlen && ref[i] == out[i]) i++;
        k42.differ++; if (show) { printf("DIFF %s: ours %zu bytes, the Python tool's %zu, first difference at byte %zu\n", rel, outlen, rn, i); k42.shown++; }
    } else { k42.same++; k42.out += (double)outlen; k42.restated += restated; }
    free(ref); conv_free(out);
}
static void walk42(const char *dir, const char *base, const char *refdir, bool is_ref) {
    DIR *d = opendir(dir); if (!d) return; struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char path[4096], rel[4096], refpath[4200]; snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        snprintf(rel, sizeof rel, "%s%s%s", base, *base ? "/" : "", e->d_name);
        struct stat st; if (stat(path, &st)) continue;
        if (S_ISDIR(st.st_mode)) { walk42(path, rel, refdir, is_ref); continue; }
        bool skel = is_ref ? ends_with(rel, ".41.skel") : ends_with(rel, ".skel"), json = !is_ref && ends_with(rel, ".json");
        if (!skel && !json) continue;
        size_t n; unsigned char *b = read_all(path, &n); if (!b) { printf("FAIL read %s\n", rel); k42.failed++; continue; }
        bool isj = false; int v = bd2_skel_version(b, n, &isj);
        if (json) { if (v == 401 && isj) k42.json41++; else { k42.json_other++; printf("note %s: a JSON that names version %d%s\n", rel, v, isj ? "" : " and does not read as JSON"); } }
        else if (v != 401 || isj) { k42.skel_other++; printf("note %s: names version %d%s, not converted\n", rel, v, isj ? " and reads as JSON" : ""); if (is_ref) k42.failed++; }
        else {
            k42.skel41++;
            if (is_ref) snprintf(refpath, sizeof refpath, "%s/%.*s.42.skel", refdir, (int)(strlen(rel) - 8), rel);   // the .42.skel beside the .41.skel
            else snprintf(refpath, sizeof refpath, "%s/%s.42.skel", refdir, rel);
            check42_one(b, n, rel, refpath);
        }
        free(b);
    }
    closedir(d);
}
static int check42(const char *mods, const char *refdir) {
    walk42(mods, "", refdir, false);
    int mod_skel = k42.skel41, mod_same = k42.same; double mod_in = k42.in;
    printf("check42: mods: %d .skel name Spine 4.1 (%d others left alone), %d .json name 4.1 (%d others); %d of the %d conversions are identical to the Python tool's (%.1f MiB)\n",
           mod_skel, k42.skel_other, k42.json41, k42.json_other, mod_same, mod_skel, mod_in / 1048576.0);
    walk42(refdir, "", refdir, true);
    printf("check42: reference: %d .41.skel, %d identical to the .42.skel beside them (%.1f MiB)\n", k42.skel41 - mod_skel, k42.same - mod_same, (k42.in - mod_in) / 1048576.0);
    printf("check42: %d conversion(s): %d identical, %d different, %d failed, %d without a reference; %d mesh(es) with a restated hull count; %.1f MiB -> %.1f MiB in %.0f ms (%.0f MiB/s); most held: %.2f times the input\n",
           k42.converted, k42.same, k42.differ, k42.failed, k42.missing, k42.restated, k42.in / 1048576.0, k42.out / 1048576.0, k42.ms, k42.in / 1048576.0 / (k42.ms / 1000.0 > 0 ? k42.ms / 1000.0 : 1),
           (double)k42.worst_peak / (double)(k42.worst_peak_in ? k42.worst_peak_in : 1));
    return (k42.differ || k42.failed || k42.missing || !k42.converted) ? 1 : 0;
}

// ---------------------------------------------------------------- hand-built 4.1 skeletons ----
// Small Spine 4.1 binaries that no JSON gives: the string table and the references are written by hand. `want` is the
// result the converter must give (-1: whatever the Python tool gives, regtest/run.sh compares the two on all of them).
static unsigned char S[1 << 24]; static size_t SN;
static void s8(unsigned v) { S[SN++] = (unsigned char)v; }
static void sv(uint64_t v) { while (v > 0x7F) { s8((unsigned)(v & 0x7F) | 0x80); v >>= 7; } s8((unsigned)v); }
static void ss(const char *t) { if (!t) { s8(0); return; } size_t l = strlen(t); sv(l + 1); memcpy(S + SN, t, l); SN += l; }
static void sf(float f) { uint32_t u; memcpy(&u, &f, 4); s8(u >> 24); s8(u >> 16); s8(u >> 8); s8(u); }
static void sz(size_t n, unsigned v) { memset(S + SN, (int)v, n); SN += n; }
static void s_head(const char *version, bool ne) {
    SN = 0; for (unsigned i = 1; i <= 8; i++) s8(0x11 * i);
    ss(version); sf(-1); sf(2); sf(30); sf(40); s8(ne);
    if (ne) { sf(30); ss("img/"); ss(NULL); }
}
static void s_strings(const char *const *t, int n) { sv((uint64_t)n); for (int i = 0; i < n; i++) ss(t[i]); }
static void s_bones(int n, bool ne) {   // b0 is the root, the others hang on it
    sv((uint64_t)n);
    for (int i = 0; i < n; i++) { char nm[16]; snprintf(nm, sizeof nm, "b%d", i); ss(nm); if (i) sv(0); for (int k = 0; k < 8; k++) sf(k == 3 || k == 4 ? 1 : 0.5f * (float)k); sv(0); s8(0); if (ne) sz(4, 0x98); }
}
static void s_slots(int n) { sv((uint64_t)n); for (int i = 0; i < n; i++) { char nm[16]; snprintf(nm, sizeof nm, "s%d", i); ss(nm); sv(0); sz(8, 0xFF); sv(0); sv(0); } }
static void s_body(int bones, int slots, bool ne) { s_bones(bones, ne); s_slots(slots); sv(0); sv(0); sv(0); }   // no IK, transform or path constraints
static void s_region(uint64_t key, uint64_t name) { sv(key); sv(name); s8(0); sv(0); sf(0); sf(1); sf(2); sf(1); sf(1); sf(8); sf(8); sz(4, 0xFF); s8(0); }
// A mesh of `verts` unweighted vertices with the triangle indices `tri`.
static void s_mesh(uint64_t key, unsigned verts, const unsigned *tri, unsigned ntri, uint64_t hull, bool ne) {
    sv(key); sv(0); s8(2); sv(0); sz(4, 0xFF);
    sv(verts); for (unsigned i = 0; i < verts * 2; i++) sf((float)i * 0.25f);
    sv(ntri); for (unsigned i = 0; i < ntri; i++) { s8(tri[i] >> 8); s8(tri[i]); }
    s8(0); for (unsigned i = 0; i < verts * 2; i++) sf((float)i);
    sv(hull); s8(0);
    if (ne) { sv(2); s8(0x40); s8(0x00); s8(0x00); s8(0x7F); sf(16); sf(32); }   // two edges, width, height
}
static void s_linked(uint64_t key, uint64_t skin, uint64_t parent, bool ne) { sv(key); sv(0); s8(3); sv(0); sz(4, 0xFF); sv(skin); sv(parent); s8(1); s8(0); if (ne) { sf(4); sf(5); } }
static void s_skin_head(uint64_t name) { sv(name); sv(0); sv(0); sv(0); sv(0); }   // no bones or constraints of its own
static void s_tail(void) { sv(0); sv(0); }   // no events, no animations
static const unsigned TRI4[] = { 0, 1, 2, 2, 3, 0 };

typedef struct { const char *name; int want; int restated; } synth_t;
static const synth_t SYNTH[] = {
    { "s01_empty", 0, 0 }, { "s02_skin_names", 0, 0 }, { "s03_skin_missing", 1, 0 }, { "s04_no_default_skin", 1, 0 },
    { "s05_mesh_unsupported", 2, 0 }, { "s06_mesh_unsupported_editor_data", 2, 0 }, { "s07_hull_restated", 0, 2 },
    { "s08_varints", 0, 0 }, { "s09_varint_six_bytes", 1, 0 }, { "s10_event_key_string", 0, 0 }, { "s11_bytes_left", 1, 0 },
    { "s12_version_40", 1, 0 }, { "s13_version_42", 1, 0 }, { "s14_version_none", 1, 0 }, { "s15_version_41_bare", 0, 0 },
    { "s16_triangle_sizes", 0, 0 }, { "s17_skin_name_out_of_table", 1, 0 }, { "s18_null_skin_name", 0, 0 },
    { "s19_unsupported_then_bad_skin", 2, 0 }, { "s20_bad_skin_then_unsupported", 1, 0 }, { "s21_event_names", 0, 0 },
    { "s22_string_table_stride", 0, 0 },
};
enum { NSYNTH = sizeof SYNTH / sizeof SYNTH[0] };
static void synth(int i) {   // builds SYNTH[i] into S
    static const char *const two[] = { "a", "skinA" };
    switch (i) {
    case 0: s_head("4.1.24", false); sv(0); s_body(0, 0, false); sv(0); sv(0); s_tail(); break;
    case 1: {   // linked meshes name skins by a string of their own, by a second copy of the text, the default skin, and a skin further on
        static const char *const t[] = { "m", "one", "two", "two", "one", NULL, "three", "" };   // 3 and 4, 2 and 5: the same text twice
        s_head("4.1.24", true); s_strings(t, 8); s_body(2, 2, true);
        sv(1); sv(0); sv(5); s_mesh(1, 4, TRI4, 6, 4, true);
        s_linked(2, 0, 1, true); s_linked(3, 2, 1, true); s_linked(4, 5, 1, true); s_linked(5, 4, 1, true);   // default, "one", "one" (copy), "two" (copy)
        sv(5);
        s_skin_head(4); sv(1); sv(1); sv(2); s_region(2, 0); s_linked(3, 7, 1, true);   // "two" (the copy): index 1, and a mesh that names "three", which comes later
        s_skin_head(2); sv(1); sv(1); sv(1); s_linked(2, 3, 1, true);                   // "one": index 2. Its mesh names "two" by the first copy
        s_skin_head(3); sv(0);                                                          // "two" again, by the first copy: never the answer
        s_skin_head(7); sv(1); sv(0); sv(1); s_linked(1, 8, 1, true);                   // "three": index 4. Its mesh names "", the last skin
        s_skin_head(8); sv(0);                                                          // "": index 5
        s_tail(); break; }
    case 2: {   // a linked mesh names a string that no skin has
        s_head("4.1.24", false); s_strings(two, 2); s_body(1, 1, false);
        sv(1); sv(0); sv(1); s_linked(1, 1, 1, false);
        sv(1); s_skin_head(2); sv(0); s_tail(); break; }
    case 3: {   // a linked mesh in a named skin names the default skin, which has no slots
        s_head("4.1.24", false); s_strings(two, 2); s_body(1, 1, false);
        sv(0);
        sv(1); s_skin_head(2); sv(1); sv(0); sv(1); s_linked(1, 0, 1, false);
        s_tail(); break; }
    case 4: case 5: {   // a mesh with two triangle indices, without and with editor data behind it
        static const unsigned tri[] = { 0, 1 }; bool ne = i == 5;
        s_head("4.1.24", ne); sv(0); s_body(1, 1, ne);
        sv(1); sv(0); sv(2); s_mesh(1, 4, tri, 2, 4, ne); s_region(2, 0);
        sv(0); s_tail(); break; }
    case 6: {   // 4 vertices and 2 triangles with a hull of 3, and 5 vertices and 1 triangle: both are restated
        static const unsigned tri1[] = { 0, 1, 2 };
        s_head("4.1.24", true); sv(0); s_body(1, 1, true);
        sv(1); sv(0); sv(3); s_mesh(1, 4, TRI4, 6, 3, true); s_mesh(2, 5, tri1, 3, 5, true); s_mesh(3, 4, TRI4, 6, 4, true);
        sv(0); s_tail(); break; }
    case 7: {   // numbers spelled with more bytes than they need, and numbers of 35 bits
        s_head("4.1.24", false); s8(0x80); s8(0x00);                                    // no strings, in two bytes
        sv(1); ss("root"); for (int k = 0; k < 8; k++) sf(0); s8(0x81); s8(0x80); s8(0x00); s8(0);   // inherit 1 in three bytes
        sv(1); ss("slot"); sv(0); sz(8, 0xFF); sz(4, 0xFF); s8(0x7F); s8(0x83); s8(0x80); s8(0x80); s8(0x80); s8(0x00);   // attachment 2^35 - 1, blend 3 in five bytes
        sv(0); sv(0); sv(0);
        sv(1); sv(0); sv(1); sv(0x7FFFFFFFFULL); sv(0x123456789ULL); s8(0); sv(0); sf(0); sf(1); sf(2); sf(1); sf(1); sf(8); sf(8); sz(4, 0xFF); s8(0);   // a region whose key and name are 35 bits
        sv(0); s_tail(); break; }
    case 8: s_head("4.1.24", false); sz(5, 0x80); s8(0); s_body(0, 0, false); sv(0); sv(0); s_tail(); break;   // a string count of six bytes
    case 9: {   // an event key that has its own string (a byte 1, then the string), followed by a second animation
        static const char *const t[] = { "hit" };
        s_head("4.1.24", false); s_strings(t, 1); s_body(1, 0, false); sv(0); sv(0);
        sv(1); sv(1); sv(0); sf(0); ss(""); ss(NULL);                                   // the event "hit", no audio
        sv(2);
        ss("a"); sv(1); sv(0); sv(0); sv(0); sv(0); sv(0); sv(0); sv(0); sv(1); sf(0.5f); sv(0); sv(0); sf(0); s8(1); ss("own");
        ss("b"); sv(0); sv(0); sv(0); sv(0); sv(0); sv(0); sv(0); sv(0); sv(0);
        break; }
    case 10: s_head("4.1.24", false); sv(0); s_body(0, 0, false); sv(0); sv(0); s_tail(); s8(0); break;
    case 11: s_head("4.0.64", false); sv(0); s_body(0, 0, false); sv(0); sv(0); s_tail(); break;
    case 12: s_head("4.2.43", false); sv(0); s_body(0, 0, false); sv(0); sv(0); s_tail(); break;
    case 13: s_head(NULL, false); sv(0); s_body(0, 0, false); sv(0); sv(0); s_tail(); break;
    case 14: s_head("4.1", true); sv(0); s_body(1, 1, true); sv(0); sv(0); s_tail(); break;
    case 15: {   // triangle and edge indices that take one, two and three bytes in 4.2
        static const unsigned tri[] = { 0, 0x7F, 0x80, 0x3FFF, 0x4000, 0xFFFF };
        s_head("4.1.24", true); sv(0); s_body(1, 1, true);
        sv(1); sv(0); sv(1); s_mesh(1, 4, tri, 6, 4, true);
        sv(0); s_tail(); break; }
    case 16: s_head("4.1.24", false); s_strings(two, 2); s_body(0, 0, false); sv(0); sv(1); s_skin_head(3); sv(0); s_tail(); break;   // a skin named by string 3 of 2
    case 17: {   // a skin without a name, one named by a null string, and linked meshes that name the null string
        static const char *const t[] = { NULL, "x" };
        s_head("4.1.24", false); s_strings(t, 2); s_body(1, 1, false);
        sv(1); sv(0); sv(1); s_linked(2, 1, 2, false);
        sv(3); s_skin_head(2); sv(0); s_skin_head(1); sv(0); s_skin_head(0); sv(1); sv(0); sv(1); s_linked(2, 1, 2, false);
        s_tail(); break; }
    case 18: case 19: {   // a mesh that 4.2 cannot carry and a linked mesh that names no skin: the one that comes first decides
        static const unsigned tri[] = { 0, 1 };
        s_head("4.1.24", false); s_strings(two, 2); s_body(1, 1, false);
        sv(1); sv(0); sv(2);
        if (i == 18) { s_mesh(1, 4, tri, 2, 4, false); s_linked(2, 1, 1, false); } else { s_linked(2, 1, 1, false); s_mesh(1, 4, tri, 2, 4, false); }
        sv(0); s_tail(); break; }
    case 20: {   // events: names written in place, one named by no string, audio, and keys of both in an animation
        static const char *const t[] = { "hit", "", "a long event name that is written out at every use" };
        s_head("4.1.24", true); s_strings(t, 3); s_body(1, 0, true); sv(0); sv(0);
        sv(4);
        sv(1); sv(7); sf(1.5f); ss("text"); ss(NULL);
        sv(3); sv(0); sf(0); ss(NULL); ss("snd.wav"); sf(0.5f); sf(-1);
        sv(0); sv(1); sf(0); ss(""); ss("");  sf(1); sf(0);
        sv(2); sv(0); sf(0); ss(NULL); ss(NULL);
        sv(1); ss("anim"); sv(1); sv(0); sv(0); sv(0); sv(0); sv(0); sv(0); sv(0);
        sv(3); sf(0); sv(0); sv(9); sf(1); s8(0); sf(0.5f); sv(1); sv(4); sf(2); s8(0); sf(1); sf(0.25f); sf(1); sv(2); sv(0); sf(0); s8(0); sf(1); sf(1);
        break; }
    case 21: {   // 40 strings, so that the names lie between the starts the converter keeps (every 16th)
        static char names[40][8]; static const char *t[40];
        for (int k = 0; k < 40; k++) { if (k % 7 == 3) names[k][0] = 0; else snprintf(names[k], sizeof names[k], "n%d", k); t[k] = k % 11 == 5 ? NULL : names[k]; }
        s_head("4.1.24", false); s_strings(t, 40); s_body(1, 1, false);
        sv(1); sv(0); sv(4); s_linked(1, 16, 1, false); s_linked(2, 17, 1, false); s_linked(3, 33, 1, false); s_linked(5, 40, 1, false);
        sv(5); s_skin_head(40); sv(0); s_skin_head(33); sv(0); s_skin_head(17); sv(0); s_skin_head(16); sv(0); s_skin_head(1); sv(0);
        sv(2); sv(15); sv(0); sf(0); ss(NULL); ss(NULL); sv(32); sv(0); sf(0); ss(NULL); ss(NULL);
        sv(0); break; }
    }
}
static int synth_write(const char *dir) {
    for (int i = 0; i < NSYNTH; i++) {
        char path[4096]; snprintf(path, sizeof path, "%s/%s.skel", dir, SYNTH[i].name); synth(i);
        FILE *f = fopen(path, "wb"); if (!f || fwrite(S, 1, SN, f) != SN) { fprintf(stderr, "%s: cannot write\n", path); return 1; }
        fclose(f);
    }
    printf("skelconv_test: %d hand-built 4.1 skeletons written to %s\n", NSYNTH, dir);
    return 0;
}

// ---------------------------------------------------------------- --selftest ----
static int st_fail;
static void expect(bool ok, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void expect(bool ok, const char *fmt, ...) {
    if (ok) return;
    va_list ap; va_start(ap, fmt); printf("selftest FAIL: "); vprintf(fmt, ap); printf("\n"); va_end(ap); st_fail++;
}
static void version_is(const char *what, const void *data, size_t n, int want, int want_json) {
    bool isj = !want_json; int v = bd2_skel_version(data, n, &isj);
    expect(v == want && isj == (want_json != 0), "bd2_skel_version(%s) = %d, %s; expected %d, %s", what, v, isj ? "JSON" : "binary", want, want_json ? "JSON" : "binary");
    expect(bd2_skel_version(data, n, NULL) == want, "bd2_skel_version(%s) without is_json", what);
}
#define VJ(text, want) version_is(text, text, sizeof text - 1, want, 1)
static void selftest_versions(void) {
    VJ("{\"skeleton\":{\"hash\":\"x\",\"spine\":\"4.1.24\",\"x\":0}}", 401);
    VJ("\xEF\xBB\xBF \r\n\t{ \"skeleton\" : { \"spine\" :\t\"4.2.43\" } }", 402);
    VJ("{\"skeleton\":{\"spine\":\"3.8.99\"}}", 308);
    VJ("{\"skeleton\":{\"spine\":\"4.1\"}}", 401);
    VJ("{\"skeleton\":{\"spine\":\"4.1-from-4.2\"}}", 0);
    VJ("{\"skeleton\":{\"spine\":\"4.\"}}", 0);
    VJ("{\"skeleton\":{\"spine\":\".1\"}}", 0);
    VJ("{\"skeleton\":{\"spine\":\"four\"}}", 0);
    VJ("{\"skeleton\":{\"spine\":4.1}}", 0);
    VJ("{\"skeleton\":{\"spine\":\"123.1\"}}", 0);
    VJ("{\"skeleton\":{\"spine\":\"4.1.24", 0);                                         // cut inside the value
    VJ("{\"skeleton\":{\"spine\"", 0);
    VJ("{\"skeleton\":{\"spine\":", 0);
    VJ("{", 0);
    VJ("{}", 0);
    VJ("{\"bones\":[{\"name\":\"spine\"},{\"name\":\"x\",\"parent\":\"spine\"}],\"animations\":{\"a\":{\"bones\":{\"spine\":{\"rotate\":[]}}}},\"skeleton\":{\"spine\":\"4.1.11\"}}", 401);
    VJ("{\"note\":\"the \\\"spine\\\": \\\"9.9\\\" key\",\"skeleton\":{\"spine\":\"4.0.64\"}}", 400);
    version_is("empty", "", 0, 0, 0);
    version_is("NULL", NULL, 0, 0, 0);
    static const char garbage[] = "\x00\x01\x02\x03garbage, not a skeleton at all\xFF\xFE", text[] = "spine 4.1.24", list[] = "[\"spine\",\"4.1.24\"]";
    version_is("garbage", garbage, sizeof garbage - 1, 0, 0);
    version_is("text", text, sizeof text - 1, 0, 0);
    version_is("a JSON list", list, sizeof list - 1, 0, 0);
    // a JSON whose "spine" key comes after megabytes of other keys, and one that never has it
    size_t far = 3u << 20, cap = far + 128, n = 0; char *big = malloc(cap);
    n += (size_t)snprintf(big + n, cap - n, "{\"bones\":[");
    while (n < far) n += (size_t)snprintf(big + n, cap - n, "{\"name\":\"spine\",\"x\":%zu},", n);
    size_t without = n + (size_t)snprintf(big + n, cap - n, "{\"name\":\"last\"}]}");
    version_is("a JSON without the key", big, without, 0, 1);
    n += (size_t)snprintf(big + n, cap - n, "{\"name\":\"last\"}],\"skeleton\":{\"hash\":\"h\",\"spine\":\"4.1.17\"}}");
    version_is("a JSON with the key 3 MiB in", big, n, 401, 1);
    version_is("the first 64 KiB of that JSON", big, 65536, 0, 1);
    free(big);
    // every head of a JSON and of a binary, in a block of exactly its size, and the JSON with every byte changed in turn
    static const char whole[] = "\xEF\xBB\xBF\n{ \"bones\": [ { \"name\": \"spine\" } ], \"skeleton\": { \"spine\" : \"4.1.24\", \"x\": 1 }, \"spine\":\"4.2.1\" }";
    synth(0);
    for (int kind = 0; kind < 2; kind++) {
        const unsigned char *src = kind ? S : (const unsigned char *)whole; size_t len = kind ? SN : sizeof whole - 1;
        for (size_t cut = 0; cut <= len; cut++) {
            unsigned char *block = malloc(cut ? cut : 16), *q = cut ? block : block + 16; bool isj; memcpy(q, src, cut);
            int v = bd2_skel_version(q, cut, &isj);
            expect(v == 0 || v == 401, "bd2_skel_version of the first %zu bytes of a %s = %d", cut, kind ? "binary" : "JSON", v);
            if (cut == len) for (size_t at = 0; at < len; at++) for (unsigned x = 0; x < 256; x += 5) { unsigned char old = q[at]; q[at] = (unsigned char)x; bd2_skel_version(q, cut, &isj); q[at] = old; }
            free(block);
        }
    }
    // binary heads
    synth(0); version_is("a 4.1 binary", S, SN, 401, 0);
    version_is("the first 12 bytes of it", S, 12, 0, 0);
    version_is("the first 15 bytes of it", S, 15, 401, 0);
    S[0] = '{'; version_is("a 4.1 binary whose hash begins with {", S, SN, 401, 0);
    S[0] = ' '; S[1] = '{'; version_is("a 4.1 binary whose hash begins with a space and {", S, SN, 401, 0);
    synth(12); version_is("a 4.2 binary", S, SN, 402, 0);
    synth(13); version_is("a binary without a version", S, SN, 0, 0);
    synth(14); version_is("a binary that says 4.1", S, SN, 401, 0);
    s_head("", false); version_is("a binary with an empty version", S, SN, 0, 0);
    s_head("4.1.24", false); S[8] = 0x87; memmove(S + 10, S + 9, SN - 9); S[9] = 0x00; version_is("a version length in two bytes", S, SN + 1, 401, 0);
    s_head("4.1.24", false); S[8] = 0x7F; version_is("a version longer than the file", S, SN, 0, 0);
    s_head("4.1.24", false); memset(S + 8, 0xFF, 6); version_is("a version length of six bytes", S, SN, 0, 0);
}
static int convert42(const char *what, int want, int want_restated, double limit_ms, double limit_held) {   // converts S; limit_held is in times the input
    unsigned char *out = NULL; size_t outlen = 0, peak = 0; char err[240] = "?"; int restated = -1;
    unsigned char *in = malloc(SN ? SN : 1); memcpy(in, S, SN);
    double t0 = now_ms(); int rc = bd2_skel_41to42(in, SN, &out, &outlen, err, sizeof err, &restated, &peak); double ms = now_ms() - t0;
    if (want >= 0) expect(rc == want, "%s: result %d (%s), expected %d", what, rc, err, want);
    expect(rc == 0 ? (out && outlen && !err[0]) : (!out && !outlen && err[0] && (rc == 1 || rc == 2)), "%s: result %d with %s output and the reason '%s'", what, rc, out ? "an" : "no", err);
    if (want == 0 && rc == 0) expect(restated == want_restated, "%s: %d restated hull counts, expected %d", what, restated, want_restated);
    if (rc) expect(restated == 0, "%s: %d restated hull counts on a failure", what, restated);
    if (limit_ms > 0) expect(ms <= limit_ms, "%s: %.0f ms, the limit is %.0f", what, ms, limit_ms);
    if (limit_held > 0) expect((double)peak <= limit_held * (double)SN + 65536, "%s: %zu bytes held for an input of %zu", what, peak, SN);
    if (rc == 0) expect(bd2_skel_version(out, outlen, NULL) == 402, "%s: the output does not name Spine 4.2", what);
    if (limit_ms > 0) printf("selftest: %s: %zu bytes, result %d in %.1f ms, %.2f times the input held\n", what, SN, rc, ms, (double)peak / (double)(SN ? SN : 1));
    conv_free(out); free(in); return rc;
}
// Inputs made to cost time or memory. Each has the result and the limits it must keep.
static void selftest_hostile(void) {
    static const char *const none[] = { "x" };
    // 1. 60000 skins named by two copies of one 200 KiB text in turn, and 60000 linked meshes that name the text by a third copy
    {
        size_t L = 200u << 10; char *text = malloc(L + 1); memset(text, 'q', L); text[L] = 0;
        const char *t[4] = { text, text, text, "m" };
        s_head("4.1.24", false); s_strings(t, 4); s_body(1, 1, false);
        sv(1); sv(0); sv(60001); s_mesh(4, 4, TRI4, 6, 4, false); for (unsigned k = 0; k < 60000; k++) s_linked(k + 5, 3, 4, false);
        sv(60000); for (unsigned k = 0; k < 60000; k++) { s_skin_head(1 + k % 2); sv(0); }
        s_tail();
        convert42("60000 skins and linked meshes on one long name: names add more than the file", 1, 0, 2000, 6);
        free(text);
    }
    // 2. the same with a short name: it converts, and every linked mesh gets the first skin
    {
        const char *t[4] = { "name", "name", "name", "m" };
        s_head("4.1.24", false); s_strings(t, 4); s_body(1, 1, false);
        sv(1); sv(0); sv(60001); s_mesh(4, 4, TRI4, 6, 4, false); for (unsigned k = 0; k < 60000; k++) s_linked(k + 5, 3, 4, false);
        sv(60000); for (unsigned k = 0; k < 60000; k++) { s_skin_head(1 + k % 2); sv(0); }
        s_tail();
        convert42("60000 skins and 60000 linked meshes", 0, 0, 2000, 6);
    }
    // 3. 3000 strings of 1 KiB that differ in their last bytes, a skin for each, and 100000 linked meshes that name them
    //    by a second copy of every string (so every lookup goes by the text)
    {
        enum { K = 3000, L = 1024 }; static char text[2 * K][L + 1]; static const char *t[2 * K];
        for (int k = 0; k < 2 * K; k++) { memset(text[k], 'z', L); snprintf(text[k] + L - 8, 9, "%08d", k % K); t[k] = text[k]; }
        s_head("4.1.24", false); s_strings(t, 2 * K); s_body(1, 1, false);
        sv(1); sv(0); sv(100001); s_mesh(1, 4, TRI4, 6, 4, false); for (unsigned k = 0; k < 100000; k++) s_linked(k + 2, K + 1 + (k * 7919u) % K, 1, false);
        sv(K); for (unsigned k = 0; k < K; k++) { s_skin_head(K - k); sv(0); }
        s_tail();
        convert42("3000 skins with long names and 100000 linked meshes that name them by other strings", 0, 0, 2000, 6);
    }
    // 4. counts that lie: 2^35 - 1 strings, bones, skins, animations in a file that ends right there
    for (int where = 0; where < 4; where++) {
        s_head("4.1.24", false);
        if (where == 0) sv(0x7FFFFFFFFULL);
        else { s_strings(none, 1); if (where == 1) sv(0x7FFFFFFFFULL); else { s_body(0, 0, false); sv(0); if (where == 2) { sv(0); sv(0x7FFFFFFFFULL); } else { sv(0); sv(0); sv(0x7FFFFFFFFULL); } } }
        convert42("a count of 2^35 - 1 at the end of the file", 1, 0, 100, 4);
    }
    // 5. a megabyte of null strings, with the count to match and nothing after them
    s_head("4.1.24", false); sv(1u << 20); sz(1u << 20, 0);
    convert42("a megabyte of null strings", 1, 0, 500, 4);
    // 6. a megabyte of empty skins (no name, nothing in them): the output is close to twice the input
    s_head("4.1.24", true); sv(0); s_body(0, 0, true); sv(0); sv(170000); for (unsigned k = 0; k < 170000; k++) { s_skin_head(0); sv(0); }
    s_tail();
    convert42("170000 empty skins", 0, 0, 500, 4);
    // 7. a mesh whose triangle indices all take three bytes in 4.2: the output is close to one and a half times the input
    {
        enum { N = 300000 }; static unsigned tri[N]; for (unsigned k = 0; k < N; k++) tri[k] = 0xFFFF - k % 1000;
        s_head("4.1.24", false); sv(0); s_body(1, 1, false);
        sv(1); sv(0); sv(1); s_mesh(1, 50001, tri, N, 4, false);
        sv(0); s_tail();
        convert42("a mesh of 100000 triangles with large indices, restated", 0, 1, 500, 4);
    }
    // 8. a vertex count, a triangle count and a key count far beyond the file
    s_head("4.1.24", false); sv(0); s_body(1, 1, false); sv(1); sv(0); sv(1); sv(1); sv(0); s8(2); sv(0); sz(4, 0xFF); sv(0x7FFFFFFFFULL); sz(64, 0);
    convert42("a mesh that claims 2^35 - 1 vertices", 1, 0, 100, 4);
    s_head("4.1.24", false); sv(0); s_body(1, 1, false); sv(0); sv(0); sv(0);
    sv(1); ss("a"); sv(1); sv(0); sv(1); sv(0); sv(1); s8(0); sv(0x7FFFFFFFFULL); sv(1); sz(64, 0);
    convert42("a bone timeline that claims 2^35 - 1 keys", 1, 0, 100, 4);
}
static int selftest(void) {
    selftest_versions();
    for (int i = 0; i < NSYNTH; i++) { synth(i); convert42(SYNTH[i].name, SYNTH[i].want, SYNTH[i].restated, 0, 4); }
    selftest_hostile();
    if (st_fail) { printf("skelconv_test --selftest: %d FAILED\n", st_fail); return 1; }
    printf("skelconv_test --selftest: ALL OK (bd2_skel_version, %d hand-built skeletons, inputs built to cost time or memory)\n", NSYNTH);
    return 0;
}

// ---------------------------------------------------------------- damaged copies (--mutants, --robust) ----
static uint64_t rng_s;
static uint64_t rng(void) { rng_s ^= rng_s >> 12; rng_s ^= rng_s << 25; rng_s ^= rng_s >> 27; return rng_s * 0x2545F4914F6CDD1DULL; }   // xorshift64*
typedef struct { size_t at[3]; unsigned char old[3]; int n; } edit_t;
// Most bytes of a skeleton are floats, and a changed float changes nothing for the converter. The bytes whose change
// did change the result (counts, types, references, lengths), and some of those whose change only changed the size of
// the output (a float that is written when it is not zero), are remembered here, and every second damaged copy starts
// at one of them or next to it.
static size_t hot[8192]; static int nhot;
static void hot_add(size_t at) { if (nhot < 8192) hot[nhot++] = at; else hot[rng() % 8192] = at; }
// One to three bytes of b[0..n) changed, most often within its first 64 KiB, where the structure of a skeleton is.
static void damage(unsigned char *b, size_t n, edit_t *e) {
    uint64_t r = rng(); e->n = r % 10 < 6 ? 1 : r % 10 < 9 ? 2 : 3;
    for (int i = 0; i < e->n; i++) {
        r = rng(); size_t head = n < 65536 ? n : 65536, at = (size_t)((r >> 8) % (r % 4 ? head : n));
        if (!i && nhot && (r >> 40) % 2) { at = hot[(r >> 44) % (uint64_t)nhot] + (size_t)((r >> 20) % 5); at = at >= 2 ? at - 2 : 0; if (at >= n) at = n - 1; }
        if (i && r % 3 == 0 && e->at[i - 1] + 1 < n) at = e->at[i - 1] + 1;   // sometimes the byte next to the last one
        e->at[i] = at; e->old[i] = b[at]; r = rng();
        switch (r % 8) {
        case 0: b[at] ^= (unsigned char)(1u << ((r >> 8) % 8)); break;
        case 1: b[at] = (unsigned char)(r >> 8); break;
        case 2: b[at] = 0x00; break;
        case 3: b[at] = 0xFF; break;
        case 4: b[at] = (unsigned char)(0x80 | (r >> 8)); break;   // a number that goes on
        case 5: b[at] = (unsigned char)(b[at] + 1); break;
        case 6: b[at] = (unsigned char)(b[at] - 1); break;
        default: b[at] = (unsigned char)((r >> 8) % 8); break;      // a small number: a type, a count
        }
    }
}
static void undo(unsigned char *b, const edit_t *e) { for (int i = e->n - 1; i >= 0; i--) b[e->at[i]] = e->old[i]; }
static uint32_t crc32_of(const unsigned char *p, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) { c ^= p[i]; for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1))); }
    return ~c;
}
static int mutants(const char *in, const char *pack, long count) {
    size_t n; unsigned char *b = read_all(in, &n); if (!b || !n) { fprintf(stderr, "%s: cannot read\n", in); return 1; }
    char tsv[4096]; snprintf(tsv, sizeof tsv, "%s.tsv", pack);
    FILE *fp = fopen(pack, "wb"), *ft = fopen(tsv, "w"); if (!fp || !ft) { fprintf(stderr, "%s: cannot write\n", pack); return 1; }
    rng_s = 0x9E3779B97F4A7C15ULL ^ (uint64_t)n; size_t off = 0, base_len = 0; int by_rc[3] = { 0, 0, 0 }, base_rc; nhot = 0;
    { unsigned char *o = NULL; char err[240]; base_rc = bd2_skel_41to42(b, n, &o, &base_len, err, sizeof err, NULL, NULL); conv_free(o); }   // the file as it is
    for (long i = 0; i < count; i++) {
        edit_t e = { .n = 0 }; size_t len = n;
        if (i % 8 == 7) len = (size_t)(rng() % n); else damage(b, n, &e);   // one in eight is cut short instead
        if (i % 16 == 3) len = n - (size_t)(rng() % (n < 64 ? n : 64));     // and some are damaged and lose their end
        unsigned char *out = NULL; size_t outlen = 0; char err[240];
        int rc = bd2_skel_41to42(b, len, &out, &outlen, err, sizeof err, NULL, NULL);
        if (rc < 0 || rc > 2) { fprintf(stderr, "%s: copy %ld: result %d\n", in, i, rc); return 1; }
        by_rc[rc]++; if (e.n && len == n && (rc != base_rc || (outlen != base_len && rng() % 8 == 0))) hot_add(e.at[0]);
        fwrite(b, 1, len, fp); fprintf(ft, "%zu\t%zu\t%d\t%zu\t%u\n", off, len, rc, outlen, rc ? 0 : crc32_of(out, outlen)); off += len;
        conv_free(out); undo(b, &e);
    }
    fclose(fp); fclose(ft); free(b);
    printf("skelconv_test: %ld damaged copies of %s: %d convert, %d broken, %d that 4.2 cannot carry\n", count, in, by_rc[0], by_rc[1], by_rc[2]);
    return 0;
}

static struct { long calls, by_rc[3], bad; double slowest, limit_ms; size_t most_held, largest, n, last_outlen; int last_rc; const char *name; } rb;
static struct { long calls; double slowest; size_t largest; } rb_all;
// One call on b[0..n), a block of exactly n bytes, so that the address sanitizer sees a read past its end.
static void robust_call(const unsigned char *b, size_t n, const char *what, size_t where) {
    unsigned char *out = NULL; size_t outlen = 0, peak = 0; char err[240]; int restated = -1; bool isj; err[0] = '?'; err[1] = 0;
#ifdef SKELCONV_TRACK
    size_t before = t_now; t_reset();
#endif
    double t0 = now_ms(); int rc = bd2_skel_41to42(b, n, &out, &outlen, err, sizeof err, &restated, &peak); double ms = now_ms() - t0;
    const char *bad = NULL; size_t held = peak;
    if (rc < 0 || rc > 2) bad = "a result other than 0, 1 and 2";
    else if (rc == 0 && (!out || !outlen || err[0] || restated < 0)) bad = "result 0 without an output";
    else if (rc != 0 && (out || outlen || !err[0] || restated != 0)) bad = "a failure with an output, or without a reason";
    else if (rc == 0 && outlen > 3 * n + 65536) bad = "an output of more than three times the input";
    else if (ms > rb.limit_ms) bad = "slower than the limit";
#ifdef SKELCONV_TRACK
    held = t_peak - before;
    if (!bad && t_now - before != (rc ? 0 : outlen)) bad = "memory that was not freed";
    if (!bad && held > peak + 4096 + t_largest / 2) bad = "more memory held than the converter reports";   // but for its own context, and a block that is held twice while it grows to at least double
    if (t_largest > rb.largest) rb.largest = t_largest;
#endif
    if (!bad && held > 6 * n + (1u << 20)) bad = "more than six times the input held";
    bd2_skel_version(b, n, &isj);
    rb.calls++; if (rc >= 0 && rc <= 2) rb.by_rc[rc]++;
    rb.last_rc = rc; rb.last_outlen = outlen;
    if (ms > rb.slowest) rb.slowest = ms;
    if (held > rb.most_held) rb.most_held = held;
    if (bad) { if (rb.bad++ < 10) printf("robust FAIL %s: %s at %zu: %s (result %d, %zu -> %zu bytes, %.1f ms, %zu bytes held, reason '%s')\n", rb.name, what, where, bad, rc, n, outlen, ms, held, err); }
    conv_free(out);
}
static void robust_cut(const unsigned char *b, size_t len) {
    unsigned char *block = malloc(len ? len : 16), *p = len ? block : block + 16;   // a cut at 0: a pointer to the end of a block
    memcpy(p, b, len);
    robust_call(p, len, "cut", len);
    free(block);
}
static int robust(const char *path, long variants) {
    size_t n; unsigned char *file = read_all(path, &n); if (!file) { fprintf(stderr, "%s: cannot read\n", path); return 1; }
    unsigned char *b = malloc(n ? n : 1); memcpy(b, file, n); free(file);
    const char *slash = strrchr(path, '/'); memset(&rb, 0, sizeof rb); rb.name = slash ? slash + 1 : path; rb.n = n; rb.limit_ms = 1e9;
    double t0 = now_ms(); robust_call(b, n, "the file as it is", 0); double base = now_ms() - t0; int base_rc = rb.by_rc[0] ? 0 : rb.by_rc[1] ? 1 : 2;
    size_t base_held = rb.most_held, base_outlen = rb.last_outlen; nhot = 0;
    rb.limit_ms = 20 * base + 1000; memset(rb.by_rc, 0, sizeof rb.by_rc); rb.calls = 0; rb.slowest = 0; rb.most_held = 0; rb.largest = 0;
    long cuts = 0; rng_s = 0x9E3779B97F4A7C15ULL ^ (uint64_t)n;
    size_t head = n < 4096 ? n : 4096;
    for (size_t len = 0; len < head; len++, cuts++) robust_cut(b, len);
    if (n > 4096 + 64) for (int i = 0; i < 3000; i++, cuts++) { size_t span = n - 64 - 4096; robust_cut(b, 4096 + (size_t)((double)i / 3000.0 * (double)span) + (size_t)(rng() % (span / 3000 + 1))); }
    for (size_t len = n > 4096 + 64 ? n - 64 : head; len < n; len++, cuts++) robust_cut(b, len);
    for (long i = 0; i < variants && n; i++) {
        edit_t e; damage(b, n, &e); robust_call(b, n, "damage near", e.at[0]); undo(b, &e);
        if (rb.last_rc != base_rc || (rb.last_outlen != base_outlen && rng() % 8 == 0)) hot_add(e.at[0]);
    }
    printf("robust %s: %zu bytes (result %d in %.1f ms, %zu bytes held): %ld cuts and %ld damaged copies gave %ld x 0, %ld x 1, %ld x 2; slowest call %.1f ms (limit %.0f); most held %zu bytes = %.2f times the input (limit: 6 times + 1 MiB)",
           rb.name, n, base_rc, base, base_held, cuts, variants, rb.by_rc[0], rb.by_rc[1], rb.by_rc[2], rb.slowest, rb.limit_ms, rb.most_held, (double)rb.most_held / (double)(n ? n : 1));
#ifdef SKELCONV_TRACK
    printf("; largest single allocation %zu bytes", rb.largest);
#else
    printf(" (as the converter reports it: build with -DSKELCONV_TRACK to count)");
#endif
    printf("; %ld failure(s)\n", rb.bad);
    rb_all.calls += rb.calls; if (rb.slowest > rb_all.slowest) rb_all.slowest = rb.slowest; if (rb.largest > rb_all.largest) rb_all.largest = rb.largest;
    free(b);
    return rb.bad ? 1 : 0;
}

int main(int argc, char **argv) {
    if (argc == 4 && !strcmp(argv[1], "--check")) {
        walk(argv[2], "", argv[3]);
        printf("skelconv: %d skeleton(s) checked: %d identical to the Python tool, %d different, %d failed, %d without a reference; %.1f MiB -> %.1f MiB in %.0f ms, at most %.0f MiB held\n",
               checked, same, differ, failed, missing, total_in / 1048576.0, total_out / 1048576.0, total_ms, max_peak / 1048576.0);
        return (differ || failed) ? 1 : 0;
    }
    if (argc == 4 && !strcmp(argv[1], "--check42")) return check42(argv[2], argv[3]);
    if (argc == 2 && !strcmp(argv[1], "--selftest")) return selftest();
    if (argc == 3 && !strcmp(argv[1], "--synth")) return synth_write(argv[2]);
    if (argc == 5 && !strcmp(argv[1], "--mutants")) return mutants(argv[2], argv[3], atol(argv[4]));
    if (argc >= 3 && !strcmp(argv[1], "--robust")) {
        int first = 2, bad = 0; long variants = 4000;
        if (argv[2][0] && strspn(argv[2], "0123456789") == strlen(argv[2])) { variants = atol(argv[2]); first = 3; }
        for (int i = first; i < argc; i++) bad |= robust(argv[i], variants);
        if (first >= argc) { fprintf(stderr, "usage: skelconv_test --robust [<variants>] <in.skel>...\n"); return 64; }
        printf("skelconv_test --robust: %s (%d file(s), %ld calls, slowest %.1f ms, largest single allocation %zu bytes)\n", bad ? "FAILED" : "ALL OK", argc - first, rb_all.calls, rb_all.slowest, rb_all.largest);
        return bad;
    }
    if (argc >= 4 && !strcmp(argv[1], "--versions")) {
        int want = atoi(argv[2]), bad = 0;
        for (int i = 3; i < argc; i++) {
            size_t n; unsigned char *b = read_all(argv[i], &n); if (!b) { fprintf(stderr, "%s: cannot read\n", argv[i]); bad++; continue; }
            bool isj = false; int v = bd2_skel_version(b, n, &isj); int head = bd2_skel_version(b, n < 4096 ? n : 4096, NULL);
            if (v != want) { printf("versions FAIL %s: %d (%s), expected %d\n", argv[i], v, isj ? "JSON" : "binary", want); bad++; }
            else if (head != v && !(isj && n > 4096)) { printf("versions FAIL %s: %d from the whole file, %d from its first 4 KiB\n", argv[i], v, head); bad++; }
            free(b);
        }
        printf("skelconv_test --versions %d: %d file(s), %s\n", want, argc - 3, bad ? "FAILED" : "ALL OK");
        return bad ? 1 : 0;
    }
    if ((argc == 3 || argc == 4) && !strcmp(argv[1], "--to42")) {
        size_t n; unsigned char *b = read_all(argv[2], &n); if (!b) { fprintf(stderr, "%s: cannot read\n", argv[2]); return 1; }
        unsigned char *out = NULL; size_t outlen = 0, peak = 0; char err[240]; int restated = 0;
        double t0 = now_ms(); int rc = bd2_skel_41to42(b, n, &out, &outlen, err, sizeof err, &restated, &peak); double ms = now_ms() - t0;
        if (rc) { fprintf(stderr, "%s: %s: %s\n", argv[2], rc == 2 ? "not converted" : "cannot convert", err); free(b); return rc; }
        if (argc == 4) {
            FILE *f = fopen(argv[3], "wb"); if (!f || fwrite(out, 1, outlen, f) != outlen) { fprintf(stderr, "%s: cannot write\n", argv[3]); return 1; }
            fclose(f);
        }
        printf("%s: Spine 4.1, %zu bytes -> Spine 4.2, %zu bytes in %.1f ms, %.2f MiB held, %d mesh(es) with a restated hull count\n", argv[2], n, outlen, ms, peak / 1048576.0, restated);
        conv_free(out); free(b);
        return 0;
    }
    if (argc != 3 || argv[1][0] == '-') { fprintf(stderr, "usage: skelconv_test <in.json> <out.skel> | --check <dir> <ref_dir> | --to42 <in.skel> [<out.skel>] | --check42 <mods> <ref_dir> | --versions <v> <file>... | --selftest | --synth <dir> | --mutants <in.skel> <pack> <count> | --robust [<variants>] <in.skel>...\n"); return 64; }
    size_t n; unsigned char *b = read_all(argv[1], &n); if (!b) { fprintf(stderr, "%s: cannot read\n", argv[1]); return 1; }
    unsigned char *out = NULL; size_t outlen = 0, peak = 0; char err[240];
    double t0 = now_ms(); int rc = bd2_skel_convert(b, n, true, &out, &outlen, err, sizeof err, &peak); double ms = now_ms() - t0;
    if (rc) { fprintf(stderr, "%s: %s: %s\n", argv[1], rc == 2 ? "unsupported" : "error", err); free(b); return rc; }
    FILE *f = fopen(argv[2], "wb"); if (!f || fwrite(out, 1, outlen, f) != outlen) { fprintf(stderr, "%s: cannot write\n", argv[2]); return 1; }
    fclose(f);
    printf("%s: %zu -> %zu bytes (%.1f%%) in %.0f ms, %.1f MiB held\n", argv[2], n, outlen, 100.0 * (double)outlen / (double)(n ? n : 1), ms, peak / 1048576.0);
    conv_free(out); free(b);
    return 0;
}
