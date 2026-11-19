// Registry harness for core 0.5.1: one Documents/mods folder, switched-off mods in manager.db (state.c), one mod per target.
#include "internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "engine_stubs.inc"
static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } else printf("ok   " #c "\n"); } while (0)
static void mk(const char *p) { char cmd[2048]; snprintf(cmd, sizeof cmd, "mkdir -p '%s'", p); system(cmd); }
static void touch(const char *p, const char *txt) { FILE *f = fopen(p, "w"); fputs(txt, f); fclose(f); }
static bd2ml_mod_t find(const char *rel, int *found) {
    bd2ml_mod_t buf[64]; int n = bd2ml_list_mods(buf, 64); bd2ml_mod_t z; memset(&z, 0, sizeof z); *found = 0;
    for (int i = 0; i < n && i < 64; i++) if (!strcmp(buf[i].rel, rel)) { *found = 1; return buf[i]; }
    return z;
}
static void fake_load(const char *name, uint32_t h) {
    bd2_active_t a; if (!bd2_reg_find_active(name, &a)) { printf("no active %s\n", name); fails++; return; }
    if (!bd2_reg_begin_load(a.id)) { printf("begin_load failed %s\n", name); fails++; return; }
    bd2_objs_t o; memset(&o, 0, sizeof o); o.skel = (void *)(uintptr_t)h; o.n = 2; o.h[0] = h; o.h[1] = h + 1;
    if (!bd2_reg_finish_load(a.id, true, &o, NULL)) { printf("finish_load failed %s\n", name); fails++; }
}
static char *slurp_manager(char *buf, size_t cap) { buf[0] = 0; char **v = NULL; int n = bd2_db_disabled(&v); size_t L = 0; for (int i = 0; i < n && L + 2 < cap; i++) L += (size_t)snprintf(buf + L, cap - L, "|%s", v[i]); bd2_db_free_list(v, n); return buf; }
int main(void) {
    char b[1200]; const char *base = bd2ml_base_dir();
    const char *mods[] = { "A/char000101", "B/illust_special12", "C/illust_special12", "P/x1", "P/x2", "P/sub/x3", "Zed/npc0001" };
    for (int i = 0; i < 7; i++) {
        snprintf(b, sizeof b, "%s/mods/%s", base, mods[i]); mk(b);
        const char *stem = strrchr(mods[i], '/') + 1;
        char f[1400]; snprintf(f, sizeof f, "%s/%s.modfile", b, stem); touch(f, "{}");
    }
    int act = bd2ml_rescan();
    int found; bd2ml_mod_t m;
    CHECK(act == 6, "active=%d (expected 6: 7 mods, B and C share a name)", act);
    CHECK(bd2ml_list_mods(NULL, 0) == 7, "listed=%d", bd2ml_list_mods(NULL, 0));
    m = find("B/illust_special12", &found); CHECK(found && m.enabled && !m.conflict, "B wins (sort order)");
    m = find("C/illust_special12", &found); CHECK(found && !m.enabled && m.conflict, "C switched off (one mod per target)");
    char mj[2048]; slurp_manager(mj, sizeof mj); CHECK(strstr(mj, "C/illust_special12") != NULL, "C saved as switched off: %s", mj);
    m = find("P/sub/x3", &found); CHECK(found && m.enabled, "nested pack mod found (rel=%s)", m.rel);
    // 1) disable the winner -> loser takes over; disabled entry keeps its cached objects
    fake_load("illust_special12", 100);
    int r0 = retired_sets;
    CHECK(bd2ml_set_enabled("B/illust_special12", false), "disable B");
    m = find("B/illust_special12", &found); CHECK(found && !m.enabled && m.loaded && !m.conflict && retired_sets == r0, "B disabled, cached; nobody owns the name");
    bd2_active_t a; CHECK(!bd2_reg_find_active("illust_special12", &a), "no active variant until one is chosen");
    CHECK(bd2ml_choose("C/illust_special12") == 1, "choose C");
    bd2_reg_find_active("illust_special12", &a); CHECK(!strcmp(a.rel, "C/illust_special12"), "C owns the name (rel=%s)", a.rel);
    slurp_manager(mj, sizeof mj);
    CHECK(strstr(mj, "B/illust_special12") && !strstr(mj, "C/illust_special12"), "switched off = B: %s", mj);
    // 2) re-enable -> B wins again by sort order, C shadowed again
    CHECK(bd2ml_set_enabled("B/illust_special12", true), "re-enable B");
    bd2_reg_find_active("illust_special12", &a); CHECK(!strcmp(a.rel, "B/illust_special12"), "B owns again by sort order (rel=%s)", a.rel);
    m = find("C/illust_special12", &found); CHECK(found && m.conflict && !m.enabled, "C switched off again (one mod per target)");
    slurp_manager(mj, sizeof mj); CHECK(!strstr(mj, "B/illust") && strstr(mj, "C/illust"), "switched off = C: %s", mj);
    // 3) bulk disable: unknown skipped, one write
    const char *dis[] = { "P/x1", "P/sub/x3", "nope/x", "P/x1" };
    int ch = bd2ml_set_enabled_many(dis, 4, false);
    CHECK(ch == 2, "changed=%d", ch);
    CHECK(bd2ml_set_enabled_many(dis, 4, false) == 0, "disable again is a no-op");
    CHECK(bd2_reg_active_count() == 4, "active now %d", bd2_reg_active_count());
    // 4) .DS_Store is not a change; a real change retires the set
    fake_load("char000101", 200);
    snprintf(b, sizeof b, "%s/mods/A/char000101/.DS_Store", base); touch(b, "junk");
    bd2ml_rescan(); m = find("A/char000101", &found); CHECK(m.loaded, "A still loaded after .DS_Store");
    snprintf(b, sizeof b, "%s/mods/A/char000101/char000101.atlas", base); touch(b, "x");
    int r1 = retired_sets; bd2ml_rescan(); m = find("A/char000101", &found); CHECK(!m.loaded && retired_sets == r1 + 1, "A reloads after a real change");
    // 5) vanished folder: entry dropped, stale disabled entry pruned at the next write
    snprintf(b, sizeof b, "rm -rf '%s/mods/P/sub'", base); system(b);
    bd2ml_rescan(); m = find("P/sub/x3", &found); CHECK(!found, "vanished entry gone");
    CHECK(bd2ml_set_enabled("P/x1", true), "enable x1");
    slurp_manager(mj, sizeof mj); CHECK(!strstr(mj, "sub/x3") && !strstr(mj, "P/x1"), "stale + re-enabled entries pruned: %s", mj);
    CHECK(!bd2ml_set_enabled("nope/x", true), "unknown rel -> false");
    // 7) choose one variant per target: three folders share a name; the scan keeps only the first on
    const char *var[] = { "V/a/illust_dating3", "V/b/illust_dating3", "V/c/illust_dating3" };
    for (int i = 0; i < 3; i++) { snprintf(b, sizeof b, "%s/mods/%s", base, var[i]); mk(b); snprintf(b, sizeof b, "%s/mods/%s/illust_dating3.modfile", base, var[i]); touch(b, "{ \"version\": 2, }"); }
    bd2ml_rescan();
    m = find("V/a/illust_dating3", &found); CHECK(found && m.enabled && !m.conflict, "a wins by sort order");
    m = find("V/b/illust_dating3", &found); CHECK(found && !m.enabled && m.conflict, "b switched off at the scan");
    CHECK(bd2ml_choose("V/b/illust_dating3") == 2, "choose b: b on, a off (c already off)");
    bd2_reg_find_active("illust_dating3", &a); CHECK(!strcmp(a.rel, "V/b/illust_dating3"), "b owns the name (rel=%s)", a.rel);
    m = find("V/a/illust_dating3", &found); CHECK(found && !m.enabled, "a off");
    m = find("V/c/illust_dating3", &found); CHECK(found && !m.enabled, "c off");
    CHECK(bd2ml_choose("V/b/illust_dating3") == 0, "choose b again: nothing to change");
    CHECK(bd2ml_choose("V/c/illust_dating3") == 2, "choose c: c on, b off");
    bd2_reg_find_active("illust_dating3", &a); CHECK(!strcmp(a.rel, "V/c/illust_dating3"), "c owns the name (rel=%s)", a.rel);
    slurp_manager(mj, sizeof mj); CHECK(strstr(mj, "V/a/illust_dating3") && strstr(mj, "V/b/illust_dating3") && !strstr(mj, "V/c/illust_dating3"), "switched off = a, b: %s", mj);
    CHECK(bd2ml_choose("nope/none") == -2, "unknown rel -> -2");
    CHECK(bd2ml_choose("Zed/npc0001") == 0, "choose an already-on single-variant target changes nothing");
    // the registry by rel (the live preview, API 18) and the preview API without an engine (it refuses at once)
    bool act_rel = false;
    CHECK(bd2_reg_find_rel("V/c/illust_dating3", &a, &act_rel) && act_rel && !strcmp(a.name, "illust_dating3"), "find by rel: the variant in use");
    CHECK(bd2_reg_find_rel("V/a/illust_dating3", &a, &act_rel) && !act_rel, "find by rel: a variant that is off");
    CHECK(!bd2_reg_find_rel("nope/none", &a, &act_rel) && !act_rel, "find by rel: unknown folder");
    int ph = bd2ml_preview_start("V/c/illust_dating3", 640, 360); bd2ml_preview_status_t ps;
    CHECK(ph > 0 && bd2ml_preview_status(ph, &ps) && ps.state == BD2ML_PREVIEW_FAILED && ps.error == BD2ML_PREVIEW_ERR_NO_ENGINE, "preview without an engine: refused (no engine)");
    void *ptex = (void *)1; CHECK(!bd2ml_preview_texture(ph, &ptex, NULL, NULL, NULL) && !ptex, "preview: no texture without an engine");
    bd2ml_preview_anim_t pa[4]; float pt = -1, pd = -1; bool pp = true;
    CHECK(bd2ml_preview_animations(ph, pa, 4) == 0, "preview: no animation list without an engine");
    bd2ml_preview_animation(ph, "idle"); bd2ml_preview_pause(ph, true); bd2ml_preview_seek(ph, 1.5f);
    CHECK(!bd2ml_preview_time(ph, &pt, &pd, &pp) && pt == 0 && pd == 0 && !pp, "preview: no playhead without an engine");
    bd2ml_preview_stop(ph); CHECK(!bd2ml_preview_status(ph + 1, &ps), "preview: unknown handle");
    // API 24: a mod whose skeleton is older than the game's Spine is listed as compat once the game's Spine is known
    {
        const char *km[] = { "K/old/char000777", "K/new/char000778", "K/rules/char000779" }; const char *mark[] = { "spine41", "spine42", NULL };
        for (int i = 0; i < 3; i++) {
            snprintf(b, sizeof b, "%s/mods/%s", base, km[i]); mk(b);
            const char *stem = strrchr(km[i], '/') + 1; char f[1400];
            snprintf(f, sizeof f, "%s/%s.modfile", b, stem); touch(f, "{}");
            if (mark[i]) { snprintf(f, sizeof f, "%s/%s.skel", b, stem); touch(f, "x"); snprintf(f, sizeof f, "%s/%s", b, mark[i]); touch(f, ""); }
        }
        stub_game_spine = 0; bd2ml_rescan();
        m = find("K/old/char000777", &found); CHECK(found && m.skel_version == 401 && !m.compat, "an old skeleton is not compat while the game's Spine is unknown (version %d)", m.skel_version);
        bd2ml_status_t gs; bd2ml_get_status(&gs); CHECK(gs.api_version >= 24 && gs.game_spine == 0, "status: the game's Spine is unknown (%d)", gs.game_spine);
        stub_game_spine = 402; bd2ml_get_status(&gs); CHECK(gs.game_spine == 402, "status: the game's Spine (%d)", gs.game_spine);
        m = find("K/old/char000777", &found); CHECK(found && m.compat, "a Spine 4.1 skeleton on a Spine 4.2 game is compat");
        m = find("K/new/char000778", &found); CHECK(found && m.skel_version == 402 && !m.compat, "a Spine 4.2 skeleton on a Spine 4.2 game is not");
        m = find("K/rules/char000779", &found); CHECK(found && m.skel_version == 0 && !m.compat, "a mod without a skeleton is not");
        bd2_reg_summary_t rs; bd2_reg_summary(&rs); CHECK(rs.compat == 1 && rs.compat_active == 1, "summary: %d compat, %d active", rs.compat, rs.compat_active);
        stub_game_spine = 401; m = find("K/old/char000777", &found); CHECK(found && !m.compat, "a Spine 4.1 skeleton on a Spine 4.1 game is not compat");
        stub_game_spine = 0;
    }
    printf("%s (%d failure(s))\n", fails ? "FAILED" : "ALL OK", fails);
    return fails != 0;
}
