// state.c — the manager's own state in SQLite: <base>/manager.db (since 0.5.1).
// Tables: disabled_mods(rel) — mods switched off (relative to mods/); known_mods(rel, name, sig) (0.9.0) — the mods the
// last scan listed, so the next one can tell a moved folder from a new one (registry.c); settings(key, value) — manager
// preferences and the core's settings; meta(key, value) — housekeeping; characters + character_dating (0.6.14) — the
// Characters tab's data built from the running game (bd2_db_characters_replace / _load; meta characters_source names
// the game it came from).
// Users are not meant to edit the file; the manager owns it. One connection, serialised by a mutex, opened lazily.
#include "internal.h"
#include <sqlite3.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static sqlite3 *g_db;
static pthread_mutex_t g_db_mu = PTHREAD_MUTEX_INITIALIZER;
static bool g_db_failed, g_db_readonly;
// Health for Status (bd2_db_health): the open error, the last failed write (time, what, the sqlite message and extended
// code). Every failure is logged as E once per kind (the statement or the settings key) per session.
static char g_db_open_err[200], g_db_fail[240], g_db_fail_at[12];
static void db_failed(const char *what, const char *detail) {   // g_db_mu held
    int xc = g_db ? sqlite3_extended_errcode(g_db) : 0;
    const char *msg = detail ? detail : g_db ? sqlite3_errmsg(g_db) : "no connection";
    time_t now = time(NULL); struct tm tmv; localtime_r(&now, &tmv); strftime(g_db_fail_at, sizeof g_db_fail_at, "%H:%M:%S", &tmv);
    snprintf(g_db_fail, sizeof g_db_fail, "%s: %s (%d)", what, msg, xc);
    static uint64_t seen[64]; static int n;
    uint64_t h = 1469598103934665603ull; for (const char *c = what; *c; c++) { h ^= (unsigned char)*c; h *= 1099511628211ull; }
    for (int i = 0; i < n; i++) if (seen[i] == h) return;
    if (n < 64) seen[n++] = h;
    LOGE(MODS, "manager.db: %s failed: %s (extended code %d)", what, msg, xc);
}
static bool g_ch_skin;   // the characters table has its skin_of and skin_type columns
static bool g_ch_art;    // and its art_of column (API 23)
static bool g_known;     // the known_mods table exists (0.9.0)
static bool db_has_column(const char *table, const char *col) {
    char sql[160]; snprintf(sql, sizeof sql, "SELECT %s FROM %s LIMIT 0", col, table);
    sqlite3_stmt *st = NULL; bool ok = sqlite3_prepare_v2(g_db, sql, -1, &st, NULL) == SQLITE_OK; sqlite3_finalize(st);
    return ok;
}
static bool db_exec(const char *sql) {
    char *err = NULL;
    if (sqlite3_exec(g_db, sql, NULL, NULL, &err) != SQLITE_OK) {
        char what[80]; snprintf(what, sizeof what, "'%.60s%s'", sql, strlen(sql) > 60 ? "\xE2\x80\xA6" : "");
        db_failed(what, err); sqlite3_free(err); return false;
    }
    return true;
}
static bool db_open_locked(void) {   // g_db_mu held
    if (g_db) return true;
    if (g_db_failed) return false;
    const char *path = bd2_db_path();
    if (sqlite3_open_v2(path, &g_db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, NULL) != SQLITE_OK) {
        snprintf(g_db_open_err, sizeof g_db_open_err, "%s (%d)", g_db ? sqlite3_errmsg(g_db) : "?", g_db ? sqlite3_extended_errcode(g_db) : 0);
        char rel[300]; bd2_rel_of(path, rel, sizeof rel);
        LOGE(MODS, "manager.db: cannot open '%s': %s", rel, g_db_open_err);
        if (g_db) sqlite3_close(g_db);
        g_db = NULL; g_db_failed = true;
        return false;
    }
    sqlite3_busy_timeout(g_db, 2000);
    g_db_readonly = sqlite3_db_readonly(g_db, "main") == 1;
    if (g_db_readonly) LOGW(MODS, "manager.db: opened read-only; switched-off mods and settings cannot be saved");
    bool ok = db_exec("PRAGMA synchronous=NORMAL;"
                      "CREATE TABLE IF NOT EXISTS disabled_mods(rel TEXT PRIMARY KEY) WITHOUT ROWID;"
                      "CREATE TABLE IF NOT EXISTS settings(key TEXT PRIMARY KEY, value TEXT NOT NULL) WITHOUT ROWID;"
                      "CREATE TABLE IF NOT EXISTS meta(key TEXT PRIMARY KEY, value TEXT NOT NULL) WITHOUT ROWID;"
                      "CREATE TABLE IF NOT EXISTS characters(id TEXT PRIMARY KEY, character_id INTEGER NOT NULL DEFAULT 0, grade INTEGER NOT NULL DEFAULT 0,"
                      " element TEXT, standing INTEGER NOT NULL DEFAULT 0, cutscene INTEGER NOT NULL DEFAULT 0, icon TEXT, portrait TEXT,"
                      " name_en TEXT, name_kr TEXT, name_jp TEXT, name_cn TEXT, name_tw TEXT, char_en TEXT, char_kr TEXT, char_jp TEXT, char_cn TEXT, char_tw TEXT,"
                      " skin_of TEXT, skin_type INTEGER, art_of TEXT) WITHOUT ROWID;"
                      "CREATE TABLE IF NOT EXISTS character_dating(dating_id INTEGER PRIMARY KEY, costume_id TEXT NOT NULL) WITHOUT ROWID;");
    if (!ok) { sqlite3_close(g_db); g_db = NULL; g_db_failed = true; return false; }
    // characters.skin_of / skin_type (API 22): a table made by an earlier version gets the columns. The rows are
    // rebuilt from the game anyway (the build's source string changed with it). Without them (a read-only database)
    // the rows are read with no skin.
    bool skin_of = db_has_column("characters", "skin_of") || (db_exec("ALTER TABLE characters ADD COLUMN skin_of TEXT") && db_has_column("characters", "skin_of"));
    bool skin_type = db_has_column("characters", "skin_type") || (db_exec("ALTER TABLE characters ADD COLUMN skin_type INTEGER") && db_has_column("characters", "skin_type"));
    g_ch_skin = skin_of && skin_type;
    g_ch_art = db_has_column("characters", "art_of") || (db_exec("ALTER TABLE characters ADD COLUMN art_of TEXT") && db_has_column("characters", "art_of"));   // API 23, the same way
    // known_mods (0.9.0) is made the same way: a database that cannot take it (read-only) stays usable, and a moved
    // folder is then a new one, as before.
    g_known = db_has_column("known_mods", "rel") || (!g_db_readonly && db_exec("CREATE TABLE IF NOT EXISTS known_mods(rel TEXT PRIMARY KEY, name TEXT NOT NULL, sig INTEGER NOT NULL) WITHOUT ROWID") && db_has_column("known_mods", "rel"));
    return true;
}
bool bd2_db_available(void) { pthread_mutex_lock(&g_db_mu); bool ok = db_open_locked(); pthread_mutex_unlock(&g_db_mu); return ok; }

int bd2_db_disabled(char ***out) {
    *out = NULL;
    pthread_mutex_lock(&g_db_mu);
    if (!db_open_locked()) { pthread_mutex_unlock(&g_db_mu); return -1; }
    sqlite3_stmt *st = NULL; int n = 0, cap = 0; char **v = NULL;
    if (sqlite3_prepare_v2(g_db, "SELECT rel FROM disabled_mods ORDER BY rel", -1, &st, NULL) == SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW) {
            const unsigned char *rel = sqlite3_column_text(st, 0); if (!rel || !*rel) continue;
            if (n == cap) { int nc = cap ? cap * 2 : 32; char **nv = realloc(v, (size_t)nc * sizeof *nv); if (!nv) break; v = nv; cap = nc; }
            v[n++] = strdup((const char *)rel);
        }
    }
    sqlite3_finalize(st);
    pthread_mutex_unlock(&g_db_mu);
    *out = v;
    return n;
}
void bd2_db_free_list(char **v, int n) { for (int i = 0; i < n; i++) free(v[i]); free(v); }

bool bd2_db_replace_disabled(const char *const *rels, int n) {
    pthread_mutex_lock(&g_db_mu);
    if (!db_open_locked()) { pthread_mutex_unlock(&g_db_mu); return false; }
    bool ok = db_exec("BEGIN IMMEDIATE") && db_exec("DELETE FROM disabled_mods");
    sqlite3_stmt *st = NULL;
    if (ok && sqlite3_prepare_v2(g_db, "INSERT OR IGNORE INTO disabled_mods(rel) VALUES(?1)", -1, &st, NULL) == SQLITE_OK) {
        for (int i = 0; ok && i < n; i++) {
            if (!rels[i] || !*rels[i]) continue;
            sqlite3_bind_text(st, 1, rels[i], -1, SQLITE_TRANSIENT);
            ok = sqlite3_step(st) == SQLITE_DONE;
            if (!ok) db_failed("write of the switched-off mods", NULL);
            sqlite3_reset(st);
        }
    } else ok = false;
    sqlite3_finalize(st);
    ok = ok ? db_exec("COMMIT") : (db_exec("ROLLBACK"), false);
    pthread_mutex_unlock(&g_db_mu);
    return ok;
}
// The mods the last scan listed. Sorted by rel as bytes (BINARY is the column's collation), which is the order
// registry.c merges them in.
int bd2_db_known(bd2_known_t **out) {
    *out = NULL;
    pthread_mutex_lock(&g_db_mu);
    if (!db_open_locked() || !g_known) { pthread_mutex_unlock(&g_db_mu); return -1; }
    sqlite3_stmt *st = NULL; int n = 0, cap = 0; bd2_known_t *v = NULL;
    if (sqlite3_prepare_v2(g_db, "SELECT rel, name, sig FROM known_mods ORDER BY rel", -1, &st, NULL) == SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW) {
            const unsigned char *rel = sqlite3_column_text(st, 0), *name = sqlite3_column_text(st, 1); if (!rel || !*rel || !name) continue;
            if (n == cap) { int nc = cap ? cap * 2 : 64; bd2_known_t *nv = realloc(v, (size_t)nc * sizeof *nv); if (!nv) break; v = nv; cap = nc; }
            v[n].rel = strdup((const char *)rel); v[n].name = strdup((const char *)name); v[n].sig = (uint64_t)sqlite3_column_int64(st, 2);
            if (!v[n].rel || !v[n].name) { free(v[n].rel); free(v[n].name); break; }
            n++;
        }
    }
    sqlite3_finalize(st);
    pthread_mutex_unlock(&g_db_mu);
    *out = v;
    return n;
}
void bd2_db_known_free(bd2_known_t *v, int n) { for (int i = 0; i < n; i++) { free(v[i].rel); free(v[i].name); } free(v); }
bool bd2_db_replace_known(const bd2_known_t *rows, int n) {
    pthread_mutex_lock(&g_db_mu);
    if (!db_open_locked() || !g_known || g_db_readonly) { pthread_mutex_unlock(&g_db_mu); return false; }   // read-only: said once when it was opened
    bool ok = db_exec("BEGIN IMMEDIATE") && db_exec("DELETE FROM known_mods");
    sqlite3_stmt *st = NULL;
    if (ok && sqlite3_prepare_v2(g_db, "INSERT OR REPLACE INTO known_mods(rel,name,sig) VALUES(?1,?2,?3)", -1, &st, NULL) == SQLITE_OK) {
        for (int i = 0; ok && i < n; i++) {
            if (!rows[i].rel || !*rows[i].rel) continue;
            sqlite3_bind_text(st, 1, rows[i].rel, -1, SQLITE_TRANSIENT); sqlite3_bind_text(st, 2, rows[i].name ? rows[i].name : "", -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(st, 3, (sqlite3_int64)rows[i].sig);
            ok = sqlite3_step(st) == SQLITE_DONE;
            if (!ok) db_failed("write of the known mods", NULL);
            sqlite3_reset(st);
        }
    } else ok = false;
    sqlite3_finalize(st);
    ok = ok ? db_exec("COMMIT") : (db_exec("ROLLBACK"), false);
    pthread_mutex_unlock(&g_db_mu);
    return ok;
}
// Status: "ok (78 switched-off rows)", "read-only", "unusable: <error>", plus the last failed write.
void bd2_db_health(char *out, size_t cap) {
    pthread_mutex_lock(&g_db_mu);
    bool up = db_open_locked(); int rows = -1;
    if (up) { sqlite3_stmt *st = NULL; if (sqlite3_prepare_v2(g_db, "SELECT count(*) FROM disabled_mods", -1, &st, NULL) == SQLITE_OK && sqlite3_step(st) == SQLITE_ROW) rows = sqlite3_column_int(st, 0); sqlite3_finalize(st); }
    size_t n = 0;
    if (!up) n += (size_t)snprintf(out + n, cap - n, "unusable: %s", g_db_open_err[0] ? g_db_open_err : g_db_fail[0] ? g_db_fail : "not opened");
    else n += (size_t)snprintf(out + n, cap - n, "%s (%d switched-off row%s)", g_db_readonly ? "read-only" : "ok", rows, rows == 1 ? "" : "s");
    if (g_db_fail[0] && n < cap) snprintf(out + n, cap - n, "; last failure %s: %s", g_db_fail_at, g_db_fail);
    pthread_mutex_unlock(&g_db_mu);
}
const char *bd2_db_error(void) { return g_db_fail[0] ? g_db_fail : g_db_open_err[0] ? g_db_open_err : "no error recorded"; }   // the last failure, for log lines

static bool kv_get(const char *table, const char *key, char *out, size_t cap) {   // g_db_mu held
    char sql[96]; snprintf(sql, sizeof sql, "SELECT value FROM %s WHERE key=?1", table);
    sqlite3_stmt *st = NULL; bool found = false;
    if (sqlite3_prepare_v2(g_db, sql, -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, key, -1, SQLITE_TRANSIENT);
        if (sqlite3_step(st) == SQLITE_ROW) { const unsigned char *v = sqlite3_column_text(st, 0); if (out && cap) snprintf(out, cap, "%s", v ? (const char *)v : ""); found = true; }
    }
    sqlite3_finalize(st);
    return found;
}
static bool kv_set(const char *table, const char *key, const char *value) {   // g_db_mu held; NULL deletes
    char sql[128]; sqlite3_stmt *st = NULL; bool ok = false;
    if (value) snprintf(sql, sizeof sql, "INSERT INTO %s(key,value) VALUES(?1,?2) ON CONFLICT(key) DO UPDATE SET value=excluded.value", table);
    else snprintf(sql, sizeof sql, "DELETE FROM %s WHERE key=?1", table);
    if (sqlite3_prepare_v2(g_db, sql, -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, key, -1, SQLITE_TRANSIENT);
        if (value) sqlite3_bind_text(st, 2, value, -1, SQLITE_TRANSIENT);
        ok = sqlite3_step(st) == SQLITE_DONE;
    }
    if (!ok) { char what[120]; snprintf(what, sizeof what, "write of %s '%.60s'", table, key); db_failed(what, NULL); }
    sqlite3_finalize(st);
    return ok;
}
bool bd2_db_get(const char *key, char *out, size_t cap) {
    pthread_mutex_lock(&g_db_mu); bool r = db_open_locked() && kv_get("settings", key, out, cap); pthread_mutex_unlock(&g_db_mu); return r;
}
bool bd2_db_set(const char *key, const char *value) {
    pthread_mutex_lock(&g_db_mu); bool r = db_open_locked() && kv_set("settings", key, value); pthread_mutex_unlock(&g_db_mu); return r;
}
bool bd2_db_meta_get(const char *key, char *out, size_t cap) {
    pthread_mutex_lock(&g_db_mu); bool r = db_open_locked() && kv_get("meta", key, out, cap); pthread_mutex_unlock(&g_db_mu); return r;
}
bool bd2_db_meta_set(const char *key, const char *value) {
    pthread_mutex_lock(&g_db_mu); bool r = db_open_locked() && kv_set("meta", key, value); pthread_mutex_unlock(&g_db_mu); return r;
}
// Several settings in one transaction (keys[i] -> values[i], NULL value deletes).
bool bd2_db_set_many(const char *const *keys, const char *const *values, int n) {
    pthread_mutex_lock(&g_db_mu);
    if (!db_open_locked()) { pthread_mutex_unlock(&g_db_mu); return false; }
    bool ok = db_exec("BEGIN IMMEDIATE");
    for (int i = 0; ok && i < n; i++) ok = kv_set("settings", keys[i], values[i]);
    ok = ok ? db_exec("COMMIT") : (db_exec("ROLLBACK"), false);
    pthread_mutex_unlock(&g_db_mu);
    return ok;
}

// ---------------------------------------------------------------- character data (0.6.14) ----
// One build replaces both tables and the meta keys in one transaction; a reader gets a snapshot in one malloc block
// (the struct, the two arrays, then every string), so the UI frees it with one call whatever thread built it.
#define CH_COLS "id,character_id,grade,element,standing,cutscene,icon,portrait,name_en,name_kr,name_jp,name_cn,name_tw,char_en,char_kr,char_jp,char_cn,char_tw"   // then skin_of, skin_type, art_of
static void bind_opt(sqlite3_stmt *st, int i, const char *s) { if (s && *s) sqlite3_bind_text(st, i, s, -1, SQLITE_TRANSIENT); else sqlite3_bind_null(st, i); }
bool bd2_db_characters_replace(const bd2ml_costume_t *rows, int n, const bd2ml_dating_t *dating, int nd,
                               const char *label, const char *source, const char *built, int language, int skipped) {
    pthread_mutex_lock(&g_db_mu);
    if (!db_open_locked()) { pthread_mutex_unlock(&g_db_mu); return false; }
    bool ok = db_exec("BEGIN IMMEDIATE") && db_exec("DELETE FROM characters") && db_exec("DELETE FROM character_dating");
    sqlite3_stmt *st = NULL;
    if (ok && sqlite3_prepare_v2(g_db, g_ch_art ? "INSERT OR REPLACE INTO characters(" CH_COLS ",skin_of,skin_type,art_of) VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12,?13,?14,?15,?16,?17,?18,?19,?20,?21)"
                                                  : "INSERT OR REPLACE INTO characters(" CH_COLS ",skin_of,skin_type) VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12,?13,?14,?15,?16,?17,?18,?19,?20)", -1, &st, NULL) == SQLITE_OK) {
        for (int i = 0; ok && i < n; i++) {
            const bd2ml_costume_t *c = &rows[i]; if (!c->id || !*c->id) continue;
            sqlite3_bind_text(st, 1, c->id, -1, SQLITE_TRANSIENT); sqlite3_bind_int(st, 2, c->character_id); sqlite3_bind_int(st, 3, c->grade);
            bind_opt(st, 4, c->element); sqlite3_bind_int(st, 5, c->standing); sqlite3_bind_int(st, 6, c->cutscene); bind_opt(st, 7, c->icon); bind_opt(st, 8, c->portrait);
            bind_opt(st, 9, c->name.en); bind_opt(st, 10, c->name.kr); bind_opt(st, 11, c->name.jp); bind_opt(st, 12, c->name.cn); bind_opt(st, 13, c->name.tw);
            bind_opt(st, 14, c->character.en); bind_opt(st, 15, c->character.kr); bind_opt(st, 16, c->character.jp); bind_opt(st, 17, c->character.cn); bind_opt(st, 18, c->character.tw); bind_opt(st, 19, c->skin_of);
            if (c->skin_of && *c->skin_of && c->skin_type >= 0) sqlite3_bind_int(st, 20, c->skin_type); else sqlite3_bind_null(st, 20);
            if (g_ch_art) bind_opt(st, 21, c->art_of);
            ok = sqlite3_step(st) == SQLITE_DONE; sqlite3_reset(st);
        }
    } else ok = false;
    sqlite3_finalize(st); st = NULL;
    if (ok && sqlite3_prepare_v2(g_db, "INSERT OR REPLACE INTO character_dating(dating_id,costume_id) VALUES(?1,?2)", -1, &st, NULL) == SQLITE_OK) {
        for (int i = 0; ok && i < nd; i++) {
            if (!dating[i].costume_id || !*dating[i].costume_id) continue;
            sqlite3_bind_int(st, 1, dating[i].dating_id); sqlite3_bind_text(st, 2, dating[i].costume_id, -1, SQLITE_TRANSIENT);
            ok = sqlite3_step(st) == SQLITE_DONE; sqlite3_reset(st);
        }
    } else ok = false;
    sqlite3_finalize(st);
    char lang[16], skip[16]; snprintf(lang, sizeof lang, "%d", language); snprintf(skip, sizeof skip, "%d", skipped);
    const char *keys[] = { "characters_label", "characters_source", "characters_built", "characters_language", "characters_skipped" };
    const char *vals[] = { label ? label : "", source ? source : "", built ? built : "", lang, skip };
    for (size_t i = 0; ok && i < sizeof keys / sizeof *keys; i++) ok = kv_set("meta", keys[i], vals[i]);
    ok = ok ? db_exec("COMMIT") : (db_exec("ROLLBACK"), false);
    pthread_mutex_unlock(&g_db_mu);
    return ok;
}
typedef struct { char *p; size_t n, cap; } arena_t;
static size_t arena_put(arena_t *a, const unsigned char *s) {   // offset + 1 (0 = NULL); (size_t)-1 = out of memory
    if (!s || !*s) return 0;
    size_t len = strlen((const char *)s) + 1;
    if (a->n + len > a->cap) { size_t nc = a->cap ? a->cap * 2 : 8192; while (nc < a->n + len) nc *= 2; char *np = realloc(a->p, nc); if (!np) return (size_t)-1; a->p = np; a->cap = nc; }
    memcpy(a->p + a->n, s, len); a->n += len;
    return a->n - len + 1;
}
#define OFF(x) ((const char *)(uintptr_t)(x))
#define FIX(f) do { uintptr_t o = (uintptr_t)(f); (f) = o ? strings + o - 1 : NULL; } while (0)
bd2ml_characters_t *bd2_db_characters_load(void) {
    arena_t a = { 0 }; bd2ml_costume_t *cs = NULL; int nc = 0, cap = 0; bd2ml_dating_t *dt = NULL; int ndt = 0, dcap = 0;
    size_t label = 0, built = 0; int skipped = 0; bool oom = false;
    pthread_mutex_lock(&g_db_mu);
    if (db_open_locked()) {
        sqlite3_stmt *st = NULL;
        char sql[400]; snprintf(sql, sizeof sql, "SELECT " CH_COLS ",%s,%s FROM characters ORDER BY id", g_ch_skin ? "skin_of,IFNULL(skin_type,-1)" : "NULL,-1", g_ch_art ? "art_of" : "NULL");
        if (sqlite3_prepare_v2(g_db, sql, -1, &st, NULL) == SQLITE_OK) {
            while (!oom && sqlite3_step(st) == SQLITE_ROW) {
                if (nc == cap) { int n2 = cap ? cap * 2 : 256; bd2ml_costume_t *v = realloc(cs, (size_t)n2 * sizeof *v); if (!v) { oom = true; break; } cs = v; cap = n2; }
                bd2ml_costume_t *c = &cs[nc]; memset(c, 0, sizeof *c);
                size_t o[21]; for (int i = 0; i < 21; i++) o[i] = 0;
                static const int text_cols[] = { 0, 3, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 20 };
                for (size_t k = 0; k < sizeof text_cols / sizeof *text_cols; k++) { int i = text_cols[k]; o[i] = arena_put(&a, sqlite3_column_text(st, i)); if (o[i] == (size_t)-1) { oom = true; break; } }
                if (oom) break;
                c->id = OFF(o[0]); c->character_id = sqlite3_column_int(st, 1); c->grade = sqlite3_column_int(st, 2); c->element = OFF(o[3]);
                c->standing = sqlite3_column_int(st, 4) != 0; c->cutscene = sqlite3_column_int(st, 5) != 0; c->icon = OFF(o[6]); c->portrait = OFF(o[7]);
                c->name.en = OFF(o[8]); c->name.kr = OFF(o[9]); c->name.jp = OFF(o[10]); c->name.cn = OFF(o[11]); c->name.tw = OFF(o[12]);
                c->character.en = OFF(o[13]); c->character.kr = OFF(o[14]); c->character.jp = OFF(o[15]); c->character.cn = OFF(o[16]); c->character.tw = OFF(o[17]); c->skin_of = OFF(o[18]); c->skin_type = o[18] ? sqlite3_column_int(st, 19) : -1;
                c->art_of = OFF(o[20]);
                nc++;
            }
        }
        sqlite3_finalize(st); st = NULL;
        if (!oom && sqlite3_prepare_v2(g_db, "SELECT dating_id, costume_id FROM character_dating ORDER BY dating_id", -1, &st, NULL) == SQLITE_OK) {
            while (!oom && sqlite3_step(st) == SQLITE_ROW) {
                if (ndt == dcap) { int n2 = dcap ? dcap * 2 : 32; bd2ml_dating_t *v = realloc(dt, (size_t)n2 * sizeof *v); if (!v) { oom = true; break; } dt = v; dcap = n2; }
                size_t o = arena_put(&a, sqlite3_column_text(st, 1)); if (o == (size_t)-1) { oom = true; break; }
                dt[ndt].dating_id = sqlite3_column_int(st, 0); dt[ndt].costume_id = OFF(o); ndt++;
            }
        }
        sqlite3_finalize(st);
        char v[200];
        if (!oom && kv_get("meta", "characters_label", v, sizeof v)) { label = arena_put(&a, (const unsigned char *)v); if (label == (size_t)-1) oom = true; }
        if (!oom && kv_get("meta", "characters_built", v, sizeof v)) { built = arena_put(&a, (const unsigned char *)v); if (built == (size_t)-1) oom = true; }
        if (!oom && kv_get("meta", "characters_skipped", v, sizeof v)) skipped = atoi(v);
    }
    pthread_mutex_unlock(&g_db_mu);
    bd2ml_characters_t *out = NULL;
    if (!oom) {
        size_t hdr = sizeof *out, csz = (size_t)nc * sizeof *cs, dsz = (size_t)ndt * sizeof *dt;
        out = malloc(hdr + csz + dsz + a.n + 1);
        if (out) {
            memset(out, 0, hdr);
            out->costumes = (bd2ml_costume_t *)((char *)out + hdr); out->n_costumes = nc;
            out->dating = (bd2ml_dating_t *)((char *)out + hdr + csz); out->n_dating = ndt;
            char *strings = (char *)out + hdr + csz + dsz;
            if (nc) memcpy(out->costumes, cs, csz); if (ndt) memcpy(out->dating, dt, dsz); if (a.n) memcpy(strings, a.p, a.n); strings[a.n] = 0;
            for (int i = 0; i < nc; i++) { bd2ml_costume_t *c = &out->costumes[i]; FIX(c->id); FIX(c->element); FIX(c->icon); FIX(c->portrait);
                FIX(c->name.en); FIX(c->name.kr); FIX(c->name.jp); FIX(c->name.cn); FIX(c->name.tw); FIX(c->character.en); FIX(c->character.kr); FIX(c->character.jp); FIX(c->character.cn); FIX(c->character.tw); FIX(c->skin_of); FIX(c->art_of); }
            for (int i = 0; i < ndt; i++) FIX(out->dating[i].costume_id);
            out->label = label ? strings + label - 1 : NULL; out->built = built ? strings + built - 1 : NULL; out->skipped = skipped;
        }
    }
    free(cs); free(dt); free(a.p);
    return out;
}
#undef OFF
#undef FIX
