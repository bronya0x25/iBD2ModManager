// Unit test for the SQLite state (state.c): disabled list, preferences, meta.
#include "internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <unistd.h>
#include <sqlite3.h>
static int logs;
void bd2ml_characters_free(bd2ml_characters_t *p) { free(p); }
void bd2_logf_at(int level, bd2_area_t area, const char *fmt, ...) { (void)level; (void)area; va_list ap; va_start(ap, fmt); char b[1024]; vsnprintf(b, sizeof b, fmt, ap); va_end(ap); logs++; printf("  LOG: %s\n", b); }
void bd2_logf_ctx(int level, const char *fmt, ...) { (void)level; va_list ap; va_start(ap, fmt); char b[1024]; vsnprintf(b, sizeof b, fmt, ap); va_end(ap); logs++; printf("  LOG: %s\n", b); }
_Thread_local bd2_log_ctx_t bd2_log_ctx;
void bd2_rel_of(const char *path, char *out, size_t cap) { snprintf(out, cap, "%s", path ? path : ""); }
static char g_dbp[256];
const char *bd2_db_path(void) { if (!g_dbp[0]) snprintf(g_dbp, sizeof g_dbp, "/tmp/bd2_state_test_%d.db", getpid()); return g_dbp; }
static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
int main(void) {
    {   // a pose the game added after a mod was made is numbered on from the mod's own
        char have[][64] = { "idle", "motion", "_face0", "_face0_talk", "_face19", "_face19_talk", "_face3_v3" };
        #define LATER(s) bd2_pose_is_later(s, have, (int)(sizeof have / sizeof *have))
        CHECK(LATER("_face20") && LATER("_face23_talk") && LATER("_face100"));
        CHECK(!LATER("_face19") && !LATER("_face7") && !LATER("idle") && !LATER("idle2") && !LATER("loop_2") && !LATER("_face23_v3") && !LATER(""));
        #undef LATER
    }
    unlink(bd2_db_path());
    // a characters table made before API 22 (no skin_of / skin_type columns, no art_of of API 23): the first open adds them and its row is read
    {
        sqlite3 *old = NULL; CHECK(sqlite3_open(bd2_db_path(), &old) == SQLITE_OK);
        CHECK(sqlite3_exec(old, "CREATE TABLE characters(id TEXT PRIMARY KEY, character_id INTEGER NOT NULL DEFAULT 0, grade INTEGER NOT NULL DEFAULT 0,"
                                " element TEXT, standing INTEGER NOT NULL DEFAULT 0, cutscene INTEGER NOT NULL DEFAULT 0, icon TEXT, portrait TEXT,"
                                " name_en TEXT, name_kr TEXT, name_jp TEXT, name_cn TEXT, name_tw TEXT, char_en TEXT, char_kr TEXT, char_jp TEXT, char_cn TEXT, char_tw TEXT) WITHOUT ROWID;"
                                "INSERT INTO characters(id, name_en) VALUES('000777', 'Old Row');", NULL, NULL, NULL) == SQLITE_OK);
        sqlite3_close(old);
        bd2ml_characters_t *c = bd2_db_characters_load();
        CHECK(c && c->n_costumes == 1 && !strcmp(c->costumes[0].id, "000777") && c->costumes[0].name.en && !strcmp(c->costumes[0].name.en, "Old Row") && c->costumes[0].skin_of == NULL && c->costumes[0].skin_type == -1 && c->costumes[0].art_of == NULL);
        bd2ml_characters_free(c);
        bd2ml_costume_t one = { .id = "000778", .name = { .en = "New Row" }, .skin_of = "000777", .skin_type = 0 };
        CHECK(bd2_db_characters_replace(&one, 1, NULL, 0, "l", "s", "b", 1, 0));
        c = bd2_db_characters_load(); CHECK(c && c->n_costumes == 1 && c->costumes[0].skin_of && !strcmp(c->costumes[0].skin_of, "000777") && c->costumes[0].skin_type == 0 && c->costumes[0].art_of == NULL); bd2ml_characters_free(c);
        bd2ml_costume_t art = { .id = "101601", .standing = true, .name = { .en = "Named By Its Costume" }, .art_of = "060401", .skin_type = -1 };   // art under another id than its costume's (API 23)
        CHECK(bd2_db_characters_replace(&art, 1, NULL, 0, "l", "s", "b", 1, 0));
        c = bd2_db_characters_load(); CHECK(c && c->n_costumes == 1 && c->costumes[0].art_of && !strcmp(c->costumes[0].art_of, "060401") && c->costumes[0].skin_of == NULL && c->costumes[0].skin_type == -1); bd2ml_characters_free(c);
        CHECK(bd2_db_characters_replace(NULL, 0, NULL, 0, "", "", "", 0, 0));
    }
    // disabled mods
    char **rels = NULL; int n = bd2_db_disabled(&rels); CHECK(n == 0); bd2_db_free_list(rels, n);
    const char *d1[] = { "B/x", "A/y", "B/x", "" };
    CHECK(bd2_db_replace_disabled(d1, 4));
    n = bd2_db_disabled(&rels); CHECK(n == 2 && !strcmp(rels[0], "A/y") && !strcmp(rels[1], "B/x")); bd2_db_free_list(rels, n);
    CHECK(bd2_db_replace_disabled(NULL, 0));
    n = bd2_db_disabled(&rels); CHECK(n == 0); bd2_db_free_list(rels, n);
    // prefs
    char v[64];
    CHECK(!bd2_db_get("ui.language", v, sizeof v));
    CHECK(bd2_db_set("ui.language", "kr") && bd2_db_get("ui.language", v, sizeof v) && !strcmp(v, "kr"));
    CHECK(bd2_db_set("ui.language", "cn") && bd2_db_get("ui.language", v, sizeof v) && !strcmp(v, "cn"));
    CHECK(bd2_db_set("ui.language", NULL) && !bd2_db_get("ui.language", v, sizeof v));
    CHECK(bd2_db_meta_set("k", "1") && bd2_db_meta_get("k", v, sizeof v) && !strcmp(v, "1"));
    // characters (0.6.14): replace + load round trip, NULL texts, the dating map, meta
    {
        bd2ml_characters_t *e = bd2_db_characters_load(); CHECK(e && e->n_costumes == 0 && e->n_dating == 0 && e->label == NULL); bd2ml_characters_free(e);
        bd2ml_costume_t rows[2] = {
            { .id = "000101", .character_id = 10, .grade = 5, .element = "fire", .standing = true, .cutscene = true, .icon = "icon_char000101_1.png", .portrait = "illust_inven_char000101_1.png",
              .name = { .en = "Herb Tracker", .kr = "약초 추적자", .jp = "薬草トラッカー", .cn = NULL, .tw = "" }, .character = { .en = "Lathel", .kr = "라텔" } },
            { .id = "000102", .standing = true, .name = { .en = "Second" }, .character = { .en = "Lathel" }, .skin_of = "000101", .skin_type = 1 } };
        bd2ml_dating_t dm[2] = { { 3, "000101" }, { 1, "000102" } };
        CHECK(bd2_db_characters_replace(rows, 2, dm, 2, "game 1.0 · catalog abcd1234", "1.0|1|abcd1234|x", "2026-11-05T00:00:00Z", 2, 7));
        bd2ml_characters_t *c = bd2_db_characters_load(); CHECK(c != NULL);
        if (c) {
            CHECK(c->n_costumes == 2 && c->n_dating == 2 && c->skipped == 7);
            CHECK(c->label && !strcmp(c->label, "game 1.0 · catalog abcd1234") && c->built && !strcmp(c->built, "2026-11-05T00:00:00Z"));
            const bd2ml_costume_t *a = &c->costumes[0];
            CHECK(!strcmp(a->id, "000101") && a->character_id == 10 && a->grade == 5 && a->element && !strcmp(a->element, "fire") && a->standing && a->cutscene);
            CHECK(a->icon && !strcmp(a->icon, "icon_char000101_1.png") && a->portrait && !strcmp(a->portrait, "illust_inven_char000101_1.png"));
            CHECK(a->name.en && !strcmp(a->name.en, "Herb Tracker") && a->name.kr && !strcmp(a->name.kr, "약초 추적자") && a->name.jp && !strcmp(a->name.jp, "薬草トラッカー"));
            CHECK(a->name.cn == NULL && a->name.tw == NULL && a->character.en && !strcmp(a->character.en, "Lathel") && a->character.jp == NULL && a->skin_of == NULL && a->skin_type == -1);
            const bd2ml_costume_t *b2 = &c->costumes[1];
            CHECK(!strcmp(b2->id, "000102") && b2->character_id == 0 && b2->element == NULL && !b2->cutscene && b2->icon == NULL && b2->name.en && !strcmp(b2->name.en, "Second"));
            CHECK(b2->skin_of && !strcmp(b2->skin_of, "000101") && b2->skin_type == 1);   // a skin names its costume and its kind (API 22)
            CHECK(c->dating[0].dating_id == 1 && !strcmp(c->dating[0].costume_id, "000102") && c->dating[1].dating_id == 3 && !strcmp(c->dating[1].costume_id, "000101"));
        }
        bd2ml_characters_free(c);
        char mv[64]; CHECK(bd2_db_meta_get("characters_source", mv, sizeof mv) && !strcmp(mv, "1.0|1|abcd1234|x"));
        CHECK(bd2_db_meta_get("characters_language", mv, sizeof mv) && !strcmp(mv, "2"));
        CHECK(bd2_db_characters_replace(NULL, 0, NULL, 0, "", "", "", 0, 0));
        c = bd2_db_characters_load(); CHECK(c && c->n_costumes == 0 && c->n_dating == 0 && c->label == NULL); bd2ml_characters_free(c);
    }
    unlink(bd2_db_path());
    printf(fails ? "state_test: %d FAILURE(S)\n" : "state_test: ALL OK\n", fails);
    return fails != 0;
}
