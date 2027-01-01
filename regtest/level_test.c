// Game Tweaks settings, catalog scans and voice selection (core/level.c).
#include "internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <unistd.h>
#include <stdint.h>

void bd2ml_characters_free(bd2ml_characters_t *p) {
    free(p);
}

void bd2_logf_at(int level, bd2_area_t area, const char *fmt, ...) {
    (void)level;
    (void)area;
    va_list ap;
    va_start(ap, fmt);
    char b[1024];
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    printf("  LOG: %s\n", b);
}

void bd2_logf_ctx(int level, const char *fmt, ...) {
    (void)level;
    va_list ap;
    va_start(ap, fmt);
    char b[1024];
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    printf("  LOG: %s\n", b);
}

_Thread_local bd2_log_ctx_t bd2_log_ctx;

void bd2_rel_of(const char *path, char *out, size_t cap) {
    snprintf(out, cap, "%s", path ? path : "");
}

static char g_dbp[256];

const char *bd2_db_path(void) {
    if (!g_dbp[0]) snprintf(g_dbp, sizeof g_dbp, "%s/bd2_level_test_%d.db", getenv("HOME") ? getenv("HOME") : "/tmp", getpid());
    return g_dbp;
}

static int fails;
#define CHECK(c)                                                                                                                   \
    do {                                                                                                                           \
        if (!(c)) {                                                                                                                \
            fails++;                                                                                                               \
            printf("FAIL line %d: %s\n", __LINE__, #c);                                                                            \
        }                                                                                                                          \
    } while (0)

// A file of `total` bytes of filler with `key` written at each of the given offsets.
static void make(const char *path, size_t total, const size_t *at, const char *const *key, int n) {
    char *b = malloc(total);
    memset(b, 'a', total);
    for (size_t i = 97; i < total; i += 97) b[i] = '_'; // lone underscores, and "_v" starts that lead nowhere
    for (size_t i = 193; i + 2 < total; i += 193) {
        b[i] = '_';
        b[i + 1] = 'v';
        b[i + 2] = '9';
    }
    for (int i = 0; i < n; i++) memcpy(b + at[i], key[i], strlen(key[i]));
    FILE *f = fopen(path, "wb");
    fwrite(b, 1, total, f);
    fclose(f);
    free(b);
}

// ---- a small catalog for the voice bank reader ----
static void b64(const uint8_t *in, size_t n, char *out) {
    static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t k = 0;
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)in[i] << 16 | (i + 1 < n ? (uint32_t)in[i + 1] << 8 : 0) | (i + 2 < n ? in[i + 2] : 0);
        out[k++] = t[v >> 18];
        out[k++] = t[(v >> 12) & 63];
        out[k++] = i + 1 < n ? t[(v >> 6) & 63] : '=';
        out[k++] = i + 2 < n ? t[v & 63] : '=';
    }
    out[k] = 0;
}

static void put32(uint8_t *p, int32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

typedef struct {
    const char *id;
    long long size;
} cat_item_t; // size -1: an address without a record, -2: a record that is no JSON object

// Writes a catalog of the given addresses, each with one entry (in reverse order, so an entry's place says nothing) and a
// record of its size. `breakage`: 0 none, 1 the entries' text is not base64, 2 no records member, 3 an entry count too large.
static void make_catalog(const char *path, const cat_item_t *items, int n, int breakage) {
    static uint8_t ent[4096], ext[16384];
    static char e64[8192], x64[32768];
    size_t nx = 0;
    int32_t at[64];
    ext[nx++] = 0;
    ext[nx++] = 0;
    ext[nx++] = 0; // records do not start at 0
    for (int i = 0; i < n; i++) {
        if (items[i].size == -1) {
            at[i] = -1;
            continue;
        }
        at[i] = (int32_t)nx;
        if (items[i].size == -2) {
            ext[nx++] = 4;
            ext[nx++] = 1;
            ext[nx++] = 2;
            ext[nx++] = 3;
            ext[nx++] = 4;
            continue;
        }
        const char *an = "Unity.ResourceManager, Version=0.0.0.0",
                   *cn = "UnityEngine.ResourceManagement.ResourceProviders.AssetBundleRequestOptions";
        char js[300];
        int jl = snprintf(js, sizeof js,
                          "{\"m_Hash\":\"abc\",\"m_Crc\":0,\"m_BundleName\":\"n%d\",\"m_BundleSize\":%lld,\"m_Timeout\":0}", i,
                          items[i].size);
        ext[nx++] = 7;
        ext[nx++] = (uint8_t)strlen(an);
        memcpy(ext + nx, an, strlen(an));
        nx += strlen(an);
        ext[nx++] = (uint8_t)strlen(cn);
        memcpy(ext + nx, cn, strlen(cn));
        nx += strlen(cn);
        put32(ext + nx, jl * 2);
        nx += 4;
        for (int k = 0; k < jl; k++) {
            ext[nx++] = (uint8_t)js[k];
            ext[nx++] = 0;
        }
    }
    put32(ent, breakage == 3 ? n + 1000 : n);
    for (int e = 0; e < n; e++) {
        int i = n - 1 - e;
        uint8_t *r = ent + 4 + e * 28;
        memset(r, 0xFF, 28);
        put32(r, i);
        put32(r + 16, at[i]);
    }
    b64(ent, 4 + (size_t)n * 28, e64);
    b64(ext, nx, x64);
    if (breakage == 1) e64[10] = '*';
    FILE *f = fopen(path, "wb");
    fputs("{\"m_LocatorId\":\"AddressablesMainContentCatalog\",\"m_ProviderIds\":[\"x\"],\"m_InternalIds\":[", f);
    for (int i = 0; i < n; i++) fprintf(f, "%s\"%s\"", i ? "," : "", items[i].id);
    fprintf(f, "],\"m_KeyDataString\":\"AAAA\",\"m_BucketDataString\":\"AAAA\",\"m_EntryDataString\":\"%s\"", e64);
    if (breakage != 2) fprintf(f, ",\"m_ExtraDataString\":\"%s\"", x64);
    fputs(",\"m_resourceTypes\":[],\"m_InternalIdPrefixes\":[]}", f);
    fclose(f);
}

#define VB "{BDNetwork.CdnInfo.Info}/iOS/{BDNetwork.CdnInfo.Resolution}/{BDNetwork.CdnInfo.Version}/localize-localizesound-"

static void voice_tests(const char *p) {
    bd2_voice_bank_t b;
    bool r18 = false;
    // one address: folder kind, language, name and level
    CHECK(bd2_voice_parse_id(VB "localvoice_jp_assets_localvoice_jp_r18/local_common_000201_jp_r18.bytes.bundle",
                             strlen(VB "localvoice_jp_assets_localvoice_jp_r18/local_common_000201_jp_r18.bytes.bundle"), &b,
                             &r18) &&
          r18 && !strcmp(b.dir, "localvoice") && !strcmp(b.lang, "jp") && !strcmp(b.name, "local_common_000201") && b.r18 == -1 &&
          b.store == -1);
#define PID(s) bd2_voice_parse_id(s, strlen(s), &b, &r18)
    CHECK(PID(VB "localvoice_assets_localvoice/local_npc.bytes.bundle") && !r18 && !strcmp(b.dir, "localvoice") && !b.lang[0] &&
          !strcmp(b.name, "local_npc"));
    CHECK(PID(VB "localvoice_assets_localvisualnovel_r18/local_char003604_r18.bytes.bundle") && r18 &&
          !strcmp(b.dir, "localvisualnovel") && !b.lang[0] && !strcmp(b.name, "local_char003604"));
    CHECK(PID("x/A_Assets_LocalVoice_JP/Local_Common_NPC_JP.bytes.bundle") == false); // the marker is in lower case in a catalog
    CHECK(PID("x/a_assets_LocalVoice_JP/Local_Common_NPC_JP.bytes.bundle") && !r18 && !strcmp(b.lang, "jp") &&
          !strcmp(b.name, "local_common_npc"));
    CHECK(!PID(
        VB
        "localvoice_jp_assets_localvoice_jp_r18/local_common_000201_jp.bytes.bundle")); // the folder is the level's, the file is not
    CHECK(!PID(VB "localvoice_jp_assets_localvoice_jp/local_common_000201.bytes.bundle")); // the file lacks the folder's language
    CHECK(!PID(VB "localvoice_jp_assets_localvoice_jp/_jp.bytes.bundle"));                 // nothing but the language
    CHECK(!PID(VB "localvoice_jp_assets_localvoice_jp.bundle"));                           // the folder's own bundle
    CHECK(!PID(VB "titlevoice_jp_assets_titlevoice_jp_r18/x_jp_r18.bytes.bundle"));        // another folder kind
    CHECK(!PID(VB "localvoice_assets_localvoice_long/x_long.bytes.bundle"));               // no language of four letters
    CHECK(!PID(VB "localvoice_assets_localvoice_/x_.bytes.bundle"));
    CHECK(!PID("local_common_000201.bytes.bundle") && !PID("/local_common_000201.bytes.bundle") && !PID(".bytes.bundle") &&
          !PID(""));
    // the rule
    bd2_voice_bank_t r = {.r18 = 1465, .store = 4900000};
    CHECK(bd2_voice_falls(&r)); // no recordings
    r.r18 = 735386;
    r.store = 2170116;
    CHECK(bd2_voice_falls(&r)); // a part of them
    r.r18 = 4165000;
    r.store = 4900000;
    CHECK(!bd2_voice_falls(&r)); // 0.85
    r.r18 = 600;
    r.store = 1000;
    CHECK(!bd2_voice_falls(&r));
    r.r18 = 599;
    CHECK(bd2_voice_falls(&r)); // the edge: three fifths
    r.r18 = -1;
    r.store = 1000;
    CHECK(bd2_voice_falls(&r)); // no bank of the level at all
    r.r18 = 1465;
    r.store = -1;
    CHECK(!bd2_voice_falls(&r)); // nothing to fall back to
    r.r18 = -1;
    r.store = -1;
    CHECK(!bd2_voice_falls(&r));
    r.r18 = 0;
    r.store = 0;
    CHECK(!bd2_voice_falls(&r));
    // the manager's voice version, once the banks are chosen
    CHECK(bd2_voice_version_now(1, false, false) == 0 &&
          bd2_voice_version_now(1, true, false) == 0);  // the game set 1 (a visit of the title screen): the store's from here on
    CHECK(bd2_voice_version_now(0, true, false) == -1); // lowered already
    CHECK(bd2_voice_version_now(0, true, true) == 1);   // the Secret Event screen opens: the game's own 1 again
    CHECK(bd2_voice_version_now(1, true, true) == -1 && bd2_voice_version_now(1, false, true) == -1); // open, and 1: left
    CHECK(bd2_voice_version_now(0, false, true) == -1 &&
          bd2_voice_version_now(0, false, false) == -1); // never lowered from here: the game's own 0 stays
    CHECK(bd2_voice_version_now(2, true, false) == -1 && bd2_voice_version_now(-1, true, true) == -1 &&
          bd2_voice_version_now(7, false, false) == -1); // a value this build does not know
    // the voice actor flag: what the manager is to hold (hidden, held, show)
    CHECK(bd2_actor_names_now(1, false, true) == 0 &&
          bd2_actor_names_now(1, true, true) == 0); // the game hides them, the override shows them (also when the game set it anew)
    CHECK(bd2_actor_names_now(0, true, true) == -1 && bd2_actor_names_now(0, false, true) == -1); // shown already
    CHECK(bd2_actor_names_now(0, true, false) == 1);   // switched off again: the 1 the game set comes back
    CHECK(bd2_actor_names_now(0, false, false) == -1); // a 0 the game set itself stays
    CHECK(bd2_actor_names_now(1, false, false) == -1 &&
          bd2_actor_names_now(1, true, false) == -1); // override off, hidden: the game's own
    CHECK(bd2_actor_names_now(2, false, true) == -1 && bd2_actor_names_now(-1, true, false) == -1 &&
          bd2_actor_names_now(7, true, true) == -1); // a value this build does not know
    // a catalog
    const cat_item_t items[] = {
        {"_default_F.asset", -1},
        {VB "localvoice_jp_assets_localvoice_jp_r18/local_common_000201_jp_r18.bytes.bundle", 4900100}, // recorded anew
        {VB "localvoice_jp_assets_localvoice_jp/local_common_000201_jp.bytes.bundle", 4900000},
        {"Assets/Sound/Local_Common_000201_JP.bytes", -1},
        {VB "localvoice_jp_assets_localvoice_jp_r18/local_common_000101_jp_r18.bytes.bundle", 1465}, // no recordings
        {VB "localvoice_jp_assets_localvoice_jp/local_common_000101_jp.bytes.bundle", 1563001},
        {VB "localvoice_jp_assets_localvoice_jp_r18/local_common_021001_jp_r18.bytes.bundle", 1465}, // no store twin
        {VB "localvoice_jp_assets_localvoice_jp/local_common_000301_jp.bytes.bundle", 900000},       // no bank of the level
        {VB "localvoice_jp_assets_localvoice_jp_r18/local_common_npc_jp_r18.bytes.bundle", 735386},  // a part
        {VB "localvoice_jp_assets_localvoice_jp/local_common_npc_jp.bytes.bundle", 2170116},
        {VB "localvoice_jp_assets_localvoice_jp_r18/local_npc_jp_r18.bytes.bundle", 11000000},
        {VB "localvoice_jp_assets_localvoice_jp/local_npc_jp.bytes.bundle", 11633649},
        {VB "localvoice_jp_assets_localvisualnovel_jp_r18/local_char003604_jp_r18.bytes.bundle", 1456},
        {VB "localvoice_jp_assets_localvisualnovel_jp/local_char003604_jp.bytes.bundle", 25389921},
        {VB "localvoice_assets_localvoice_r18/local_common_000201_r18.bytes.bundle", 5000000}, // Korean: the same recordings
        {VB "localvoice_assets_localvoice/local_common_000201.bytes.bundle", 5000300},
        {VB "localvoice_assets_localvoice_r18/local_common_000101_r18.bytes.bundle", 1600000},
        {VB "localvoice_assets_localvoice/local_common_000101.bytes.bundle", 1600000},
        {VB "localvoice_jp_assets_localvoice_jp_r18/local_common_000401_jp_r18.bytes.bundle",
         -2}, // a record that is no object: no size
        {VB "localvoice_jp_assets_localvoice_jp/local_common_000401_jp.bytes.bundle", 700000},
        {VB "localvoice_jp_assets_localvoice_jp.bundle", 123},
        {"common-skeleton-data_assets_all.bundle", 999}};
    const int ni = (int)(sizeof items / sizeof items[0]);
    static bd2_voice_bank_t v[BD2_VOICE_BANKS_MAX], w[BD2_VOICE_BANKS_MAX];
    make_catalog(p, items, ni, 0);
    int n = bd2_voice_scan_catalog(p, v, BD2_VOICE_BANKS_MAX);
    CHECK(n == 10);
    const bd2_voice_bank_t *f;
    CHECK((f = bd2_voice_find(v, n, "jp", "localvoice", "local_common_000201")) && f->r18 == 4900100 && f->store == 4900000 &&
          !bd2_voice_falls(f));
    CHECK((f = bd2_voice_find(v, n, "JP", "LocalVoice", "Local_Common_000101")) && f->r18 == 1465 && f->store == 1563001 &&
          bd2_voice_falls(f));
    CHECK((f = bd2_voice_find(v, n, "jp", "localvoice", "local_common_021001")) && f->r18 == 1465 && f->store == -1 &&
          !bd2_voice_falls(f));
    CHECK((f = bd2_voice_find(v, n, "jp", "localvoice", "local_common_000301")) && f->r18 == -1 && f->store == 900000 &&
          bd2_voice_falls(f));
    CHECK((f = bd2_voice_find(v, n, "jp", "localvoice", "local_common_000401")) && f->r18 == -1 && f->store == 700000 &&
          bd2_voice_falls(f));
    CHECK((f = bd2_voice_find(v, n, "jp", "localvoice", "local_common_npc")) && bd2_voice_falls(f));
    CHECK((f = bd2_voice_find(v, n, "jp", "localvoice", "local_npc")) && !bd2_voice_falls(f));
    CHECK((f = bd2_voice_find(v, n, "jp", "localvisualnovel", "local_char003604")) && f->r18 == 1456 && bd2_voice_falls(f));
    CHECK((f = bd2_voice_find(v, n, "", "localvoice", "local_common_000201")) && f->r18 == 5000000 && f->store == 5000300 &&
          !bd2_voice_falls(f));
    CHECK(!bd2_voice_find(v, n, "", "localvoice", "local_common_npc") &&
          !bd2_voice_find(v, n, "en", "localvoice", "local_common_000201") &&
          !bd2_voice_find(v, n, "jp", "localvisualnovel", "local_common_000201"));
    // the selector's pattern: the characters kept, in the game's own pattern
    char pat[256];
    const char *orig = "Local_Common_(\\d{6})$";
    CHECK(bd2_voice_pattern(orig, v, n, "jp", pat, sizeof pat) == 2 && !strcmp(pat, "Local_Common_(000201|021001)$"));
    CHECK(bd2_voice_pattern(orig, v, n, "", pat, sizeof pat) == -1);   // Korean: nothing falls back, the game's own stays
    CHECK(bd2_voice_pattern(orig, v, n, "en", pat, sizeof pat) == -1); // a language without banks
    CHECK(bd2_voice_pattern("Voice_(\\d{6})_x", v, n, "jp", pat, sizeof pat) == 2 && !strcmp(pat, "Voice_(000201|021001)_x"));
    CHECK(bd2_voice_pattern("Local_Common_(\\d+)$", v, n, "jp", pat, sizeof pat) == -1); // another shape: left alone
    CHECK(bd2_voice_pattern("(\\d{6})(\\d{6})", v, n, "jp", pat, sizeof pat) == -1);
    CHECK(bd2_voice_pattern(NULL, v, n, "jp", pat, sizeof pat) == -1);
    CHECK(bd2_voice_pattern(orig, v, n, "jp", pat, 20) == -1); // no room: nothing half written is used
    {
        bd2_voice_bank_t one[2] = {{"localvoice", "jp", "local_common_000101", 1465, 1563001},
                                   {"localvoice", "jp", "local_npc", 1454, 11633649}};
        CHECK(bd2_voice_pattern(orig, one, 2, "jp", pat, sizeof pat) == 0 && !strcmp(pat, "Local_Common_((?!))$"));
    } // none kept: a pattern nothing matches
    // as text and back
    static char text[65536];
    size_t tl = bd2_voice_format(v, n, text, sizeof text);
    CHECK(tl > 0 && strstr(text, "jp/localvoice/local_common_000201:4900100:4900000\n") &&
          strstr(text, "/localvoice/local_common_000101:1600000:1600000\n") &&
          strstr(text, "jp/localvoice/local_common_021001:1465:-1\n"));
    CHECK(bd2_voice_parse(text, w, BD2_VOICE_BANKS_MAX) == n && !memcmp(v, w, sizeof v[0] * (size_t)n));
    CHECK(bd2_voice_parse("", w, 8) == 0 && bd2_voice_parse(NULL, w, 8) == 0 &&
          bd2_voice_parse("nonsense\njp/localvoice:1:2\njp//x:1:2\njp/localvoice/x:1\n", w, 8) == 0);
    CHECK(bd2_voice_parse("jp/localvoice/a:1:2\n/localvisualnovel/b:-1:7", w, 8) == 2 && !strcmp(w[0].lang, "jp") &&
          w[0].r18 == 1 && w[0].store == 2 && !w[1].lang[0] && !strcmp(w[1].dir, "localvisualnovel") && w[1].r18 == -1 &&
          w[1].store == 7);
    CHECK(bd2_voice_parse(text, w, 3) == 3);
    // catalogs this reader must not take an answer from
    CHECK(bd2_voice_scan_catalog("/nonexistent/catalog.json", v, BD2_VOICE_BANKS_MAX) == -1);
    make_catalog(p, items, ni, 1);
    CHECK(bd2_voice_scan_catalog(p, v, BD2_VOICE_BANKS_MAX) == -1);
    make_catalog(p, items, ni, 2);
    CHECK(bd2_voice_scan_catalog(p, v, BD2_VOICE_BANKS_MAX) == -1);
    make_catalog(p, items, ni, 3);
    CHECK(bd2_voice_scan_catalog(p, v, BD2_VOICE_BANKS_MAX) == -1);
    make_catalog(p, items, ni, 0);
    CHECK(bd2_voice_scan_catalog(p, v, 4) == -1); // more banks than there is room for
    {
        FILE *fh = fopen(p, "wb");
        fputs(
            "{\"m_LocatorId\":\"x\",\"m_InternalIds\":[\"a.asset\",\"b.bundle\"],\"m_EntryDataString\":\"AAAA\",\"m_ExtraDataString\":\"AAAA\"}                 ",
            fh);
        fclose(fh);
        CHECK(bd2_voice_scan_catalog(p, v, BD2_VOICE_BANKS_MAX) == 0);
    } // a catalog without voice banks
    {
        FILE *fh = fopen(p, "wb");
        fputs(
            "{\"m_LocatorId\":\"x\",\"m_InternalIds\":[\"a.asset\",\"b.bundle                                                      ",
            fh);
        fclose(fh);
        CHECK(bd2_voice_scan_catalog(p, v, BD2_VOICE_BANKS_MAX) == -1);
    } // cut inside the addresses
    {
        FILE *fh = fopen(p, "wb");
        fputs(
            "{\"m_LocatorId\":\"x\"}                                                                                              ",
            fh);
        fclose(fh);
        CHECK(bd2_voice_scan_catalog(p, v, BD2_VOICE_BANKS_MAX) == -1);
    }
    {
        FILE *fh = fopen(p, "wb");
        fclose(fh);
        CHECK(bd2_voice_scan_catalog(p, v, BD2_VOICE_BANKS_MAX) == -1);
    }
#undef PID
}

int main(void) {
    unlink(bd2_db_path());
    char t[64];
    // the saved level: no row is the game's own, and only "v2" / "v3" (any case) name a level
    CHECK(bd2_level_from_db() == 0);
    CHECK(bd2_level_to_db(2) && bd2_level_from_db() == 2 && bd2_db_get("resource_level", t, sizeof t) && !strcmp(t, "v3"));
    CHECK(bd2_level_to_db(1) && bd2_level_from_db() == 1 && bd2_db_get("resource_level", t, sizeof t) && !strcmp(t, "v2"));
    CHECK(bd2_level_to_db(0) && bd2_level_from_db() == 0 && !bd2_db_get("resource_level", t, sizeof t));
    CHECK(bd2_level_to_db(7) && bd2_level_from_db() == 2); // above the highest: the highest
    CHECK(bd2_level_to_db(-1) && bd2_level_from_db() == 0);
    CHECK(bd2_db_set("resource_level", "V3") && bd2_level_from_db() == 2);
    CHECK(bd2_db_set("resource_level", "default") && bd2_level_from_db() == 0);
    CHECK(bd2_db_set("resource_level", "3") && bd2_level_from_db() == 0);
    CHECK(bd2_db_set("resource_level", "") && bd2_level_from_db() == 0);
    bd2_db_set("resource_level", NULL);
    CHECK(!bd2_actor_names_from_db());
    CHECK(bd2_db_set("voice_actor_names", "1") && bd2_actor_names_from_db());
    CHECK(bd2_db_set("voice_actor_names", "0") && !bd2_actor_names_from_db());
    CHECK(bd2_db_set("voice_actor_names", "on") && bd2_actor_names_from_db());
    CHECK(bd2_db_set("voice_actor_names", "off") && !bd2_actor_names_from_db());

    // the catalog count: keys anywhere in a file, also across the megabyte the file is read by, and at its very end
    char p[300];
    snprintf(p, sizeof p, "%s/level_catalog_%d.json", getenv("HOME") ? getenv("HOME") : "/tmp", getpid());
    int n2 = -1, n3 = -1;
    const size_t M = 1 << 20;
    CHECK(!bd2_level_scan_catalog("/nonexistent/catalog.json", &n2, &n3));
    {
        FILE *f = fopen(p, "wb");
        fclose(f);
        CHECK(bd2_level_scan_catalog(p, &n2, &n3) && n2 == 0 && n3 == 0);
    }
    {
        FILE *f = fopen(p, "wb");
        fputs("_v3.prefab", f);
        fclose(f);
        CHECK(bd2_level_scan_catalog(p, &n2, &n3) && n2 == 0 && n3 == 1);
    }
    {
        FILE *f = fopen(p, "wb");
        fputs("_v3.prefa", f);
        fclose(f);
        CHECK(bd2_level_scan_catalog(p, &n2, &n3) && n2 == 0 && n3 == 0);
    }
    { // names that must not count: another version number, another kind of file, upper case
        FILE *f = fopen(p, "wb");
        fputs(
            "CutScene1_v4.prefab captcha_images_v2.bundle Char1_v3.playable X_V3.prefab x_v2_prefab _v2.prefabs CutScene3502_v2.prefab",
            f);
        fclose(f);
        CHECK(bd2_level_scan_catalog(p, &n2, &n3) && n2 == 2 && n3 == 0); // "_v2.prefabs" and the real one
    }
    { // every position around the first chunk's end, one file each
        int bad = 0;
        for (size_t off = M - 30; off <= M + 30; off++) {
            const size_t at[1] = {off};
            const char *const key[1] = {"_v3.prefab"};
            make(p, M + 64, at, key, 1);
            if (!bd2_level_scan_catalog(p, &n2, &n3) || n2 != 0 || n3 != 1) {
                bad++;
                printf("  key at %zu: counted %d / %d\n", off, n2, n3);
            }
        }
        CHECK(bad == 0);
    }
    { // several keys in a file of three chunks and a bit: start, both chunk ends, the very end
        const size_t total = 3 * M + 1000;
        const size_t at[7] = {0, 500, M - 5, M + 16, 2 * M - 10, 2 * M + 20 + 1000, total - 10};
        const char *const key[7] = {"_v2.prefab", "_v3.prefab", "_v3.prefab", "_v2.prefab",
                                    "_v2.prefab", "_v3.prefab", "_v3.prefab"};
        make(p, total, at, key, 7);
        CHECK(bd2_level_scan_catalog(p, &n2, &n3) && n2 == 3 && n3 == 4);
    }
    { // a file of exactly one chunk, and of one chunk and nine bytes
        const size_t at[2] = {100, M - 10};
        const char *const key[2] = {"_v2.prefab", "_v3.prefab"};
        make(p, M, at, key, 2);
        CHECK(bd2_level_scan_catalog(p, &n2, &n3) && n2 == 1 && n3 == 1);
        const size_t at2[2] = {100, M - 1};
        make(p, M + 9, at2, key, 2);
        CHECK(bd2_level_scan_catalog(p, &n2, &n3) && n2 == 1 && n3 == 1);
    }
    voice_tests(p);
    unlink(p);
    unlink(bd2_db_path());
    printf(fails ? "level_test: %d FAILED\n" : "level_test: ALL OK\n", fails);
    return fails ? 1 : 0;
}
