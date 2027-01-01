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
    static bd2ml_mod_t buf[128]; int n = bd2ml_list_mods(buf, 128); bd2ml_mod_t z; memset(&z, 0, sizeof z); *found = 0;
    for (int i = 0; i < n && i < 128; i++) if (!strcmp(buf[i].rel, rel)) { *found = 1; return buf[i]; }
    return z;
}
static void fake_load(const char *name, uint32_t h) {
    bd2_active_t a; if (!bd2_reg_find_active(name, &a)) { printf("no active %s\n", name); fails++; return; }
    if (!bd2_reg_begin_load(a.id)) { printf("begin_load failed %s\n", name); fails++; return; }
    bd2_objs_t o; memset(&o, 0, sizeof o); o.skel = (void *)(uintptr_t)h; o.n = 2; o.h[0] = h; o.h[1] = h + 1;
    if (!bd2_reg_finish_load(a.id, true, &o, NULL)) { printf("finish_load failed %s\n", name); fails++; }
}
static char *slurp_manager(char *buf, size_t cap) { buf[0] = 0; char **v = NULL; int n = bd2_db_disabled(&v); size_t L = 0; for (int i = 0; i < n && L + 2 < cap; i++) L += (size_t)snprintf(buf + L, cap - L, "|%s", v[i]); bd2_db_free_list(v, n); return buf; }
// `op` on mods/<a> (and mods/<b2>, when given, whose parent folder is made first): "mv", "cp -Rp", "rm -rf"
static void sh(const char *op, const char *base, const char *a, const char *b2) {
    char cmd[4096];
    if (b2) snprintf(cmd, sizeof cmd, "mkdir -p \"$(dirname '%s/mods/%s')\" && %s '%s/mods/%s' '%s/mods/%s'", base, b2, op, base, a, base, b2);
    else snprintf(cmd, sizeof cmd, "%s '%s/mods/%s'", op, base, a);
    if (system(cmd) != 0) { fails++; printf("FAIL shell: %s\n", cmd); }
}
static void mkmod(const char *base, const char *rel) {   // mods/<rel>/<last component>.modfile
    char b[2400], f[2800]; snprintf(b, sizeof b, "%s/mods/%s", base, rel); mk(b);
    snprintf(f, sizeof f, "%s/%s.modfile", b, strrchr(rel, '/') ? strrchr(rel, '/') + 1 : rel); touch(f, "{}");
}
static int count_named(const char *name) {
    static bd2ml_mod_t buf[128]; int n = bd2ml_list_mods(buf, 128), k = 0;
    for (int i = 0; i < n && i < 128; i++) if (!strcmp(buf[i].name, name)) k++;
    return k;
}
// The second run on the first run's HOME: folders moved while the game was closed keep their switch (known_mods).
static int phase_moved(void) {
    const char *base = bd2ml_base_dir(); int found; bd2ml_mod_t m; char mj[4096];
    sh("mv", base, "X", "Y/Z/X");                 // an off mod and an on mod move
    sh("rm -rf", base, "W/b", NULL);                                          // the off twin of an on mod is deleted
    bd2ml_rescan();
    bd2ml_level_state_t level;
    bd2ml_level_state(&level);
    CHECK(level.saved == BD2ML_LEVEL_V3 && level.voice_actor_names, "both Game Tweaks survive a relaunch");
    CHECK(bd2ml_level_set(BD2ML_LEVEL_STORE), "return to the default level");
    bd2ml_level_state(&level);
    CHECK(level.saved == BD2ML_LEVEL_STORE && level.voice_actor_names, "changing the level keeps the voice preference");
    m = find("Y/Z/X/char000930", &found); CHECK(found && !m.enabled, "moved while closed: the off mod stays off");
    m = find("Y/Z/X/char000931", &found); CHECK(found && m.enabled, "moved while closed: the on mod stays on");
    slurp_manager(mj, sizeof mj); CHECK(strstr(mj, "|Y/Z/X/char000930") && !strstr(mj, "|X/char000930"), "moved while closed: the switch is saved under the new path: %s", mj);
    m = find("W/a/char000940", &found); CHECK(found && m.enabled, "the off twin deleted while closed: the on twin stays on");
    m = find("Deep/a/b/c/d/e/f/g/char000900", &found); CHECK(found && !m.enabled, "an unmoved off mod is still off");
    printf("%s (%d failure(s))\n", fails ? "FAILED" : "ALL OK", fails);
    return fails != 0;
}
int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "moved")) return phase_moved();
    char b[1200]; const char *base = bd2ml_base_dir();
    const char *mods[] = { "A/char000101", "B/illust_special12", "C/illust_special12", "P/x1", "P/x2", "P/sub/x3", "Zed/npc0001" };
    for (int i = 0; i < 7; i++) {
        snprintf(b, sizeof b, "%s/mods/%s", base, mods[i]); mk(b);
        const char *stem = strrchr(mods[i], '/') + 1;
        char f[1400]; snprintf(f, sizeof f, "%s/%s.modfile", b, stem); touch(f, "{}");
    }
    int act = bd2ml_rescan();
    bd2ml_level_state_t level;
    bd2ml_level_state(&level);
    CHECK(level.saved == BD2ML_LEVEL_STORE && !level.voice_actor_names, "Game Tweaks start at the game defaults");
    CHECK(bd2ml_level_set(BD2ML_LEVEL_V3) && bd2ml_voice_actor_names_set(true), "save both Game Tweaks");
    CHECK(!bd2ml_level_set(3), "reject an unknown expression level");
    bd2ml_level_state(&level);
    CHECK(level.saved == BD2ML_LEVEL_V3 && level.voice_actor_names, "the two preferences are independent");
    int found; bd2ml_mod_t m;
    CHECK(act == 6, "active=%d (expected 6: 7 mods, B and C share a name)", act);
    CHECK(bd2ml_list_mods(NULL, 0) == 7, "listed=%d", bd2ml_list_mods(NULL, 0));
    m = find("B/illust_special12", &found); CHECK(found && m.enabled && !m.conflict, "B wins (sort order)");
    m = find("C/illust_special12", &found); CHECK(found && !m.enabled && m.conflict, "C switched off (one mod per target)");
    char mj[4096]; slurp_manager(mj, sizeof mj); CHECK(strstr(mj, "C/illust_special12") != NULL, "C saved as switched off: %s", mj);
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
    // 0.9.0: a mod may lie any number of folders deep
    mkmod(base, "Deep/a/b/c/d/e/f/g/char000900");
    bd2ml_rescan();
    m = find("Deep/a/b/c/d/e/f/g/char000900", &found); CHECK(found && m.enabled, "a mod eight folders deep is listed");
    // a link back into the folders above it ends the walk there: the mod below is listed once
    mkmod(base, "Loop/in/char000901");
    sh("ln -s ..", base, "Loop/in/back", NULL);
    bd2ml_rescan(); CHECK(count_named("char000901") == 1, "a link loop: the mod is listed once (%d)", count_named("char000901"));
    // a path that does not fit the registry's field is left out whole, a shorter one beside it is taken
    {
        char seg[201]; memset(seg, 'n', 200); seg[200] = 0; char rel[900];
        snprintf(rel, sizeof rel, "L/%s/%s/char000902", seg, seg); mkmod(base, rel);            // 414 bytes
        snprintf(rel, sizeof rel, "L/%s/%s/%s/char000903", seg, seg, seg); mkmod(base, rel);    // 615 bytes
        bd2ml_rescan();
        CHECK(count_named("char000902") == 1, "a 414-byte path is listed");
        CHECK(count_named("char000903") == 0, "a 615-byte path is left out");
    }
    // a moved folder keeps its switch: off stays off (saved under the new path), on stays on
    mkmod(base, "M/char000910"); mkmod(base, "M/char000911"); bd2ml_rescan();
    CHECK(bd2ml_set_enabled("M/char000910", false), "switch M/char000910 off");
    sh("mv", base, "M", "Sorted/By Creator/M");
    bd2ml_rescan();
    m = find("Sorted/By Creator/M/char000910", &found); CHECK(found && !m.enabled, "moved: the off mod stays off");
    m = find("Sorted/By Creator/M/char000911", &found); CHECK(found && m.enabled, "moved: the on mod stays on");
    slurp_manager(mj, sizeof mj); CHECK(strstr(mj, "|Sorted/By Creator/M/char000910") && !strstr(mj, "|M/char000910"), "moved: the switch is saved under the new path: %s", mj);
    // moved and changed at once: a new mod (on)
    mkmod(base, "M2/char000912"); bd2ml_rescan(); CHECK(bd2ml_set_enabled("M2/char000912", false), "switch M2/char000912 off");
    sh("mv", base, "M2", "M3"); snprintf(b, sizeof b, "%s/mods/M3/char000912/extra.png", base); touch(b, "x");
    bd2ml_rescan(); m = find("M3/char000912", &found); CHECK(found && m.enabled, "moved and changed: a new mod, on");
    // identical folders (same names, sizes and times): deleting the off one must not switch the on one off
    mkmod(base, "T/a/char000920"); sh("cp -Rp", base, "T/a", "T/b");
    bd2ml_rescan();
    m = find("T/a/char000920", &found); CHECK(found && m.enabled, "twins: a is in use");
    m = find("T/b/char000920", &found); CHECK(found && !m.enabled, "twins: b is switched off");
    sh("rm -rf", base, "T/b", NULL); bd2ml_rescan();
    m = find("T/a/char000920", &found); CHECK(found && m.enabled, "twins: b deleted, a stays on");
    // ... and when both are off and move together, both stay off
    sh("cp -Rp", base, "T/a", "T/b"); bd2ml_rescan();
    CHECK(bd2ml_set_enabled("T/a/char000920", false), "twins: a off too");
    sh("mv", base, "T", "U"); bd2ml_rescan();
    m = find("U/a/char000920", &found); CHECK(found && !m.enabled, "twins moved: a stays off");
    m = find("U/b/char000920", &found); CHECK(found && !m.enabled, "twins moved: b stays off");
    // new folders that come in switched off (bd2ml_add_off, an import with "Activate Imported Mods" off)
    {   // the rule it is there for: a new folder sorted before the mod in use takes the target at a plain scan
        mkmod(base, "Q/zz/char000951"); bd2ml_rescan();
        m = find("Q/zz/char000951", &found); CHECK(found && m.enabled, "control: zz is in use");
        mkmod(base, "Q/aa/char000951"); bd2ml_rescan();
        m = find("Q/aa/char000951", &found); int aa_on = found && m.enabled; m = find("Q/zz/char000951", &found);
        CHECK(aa_on && found && !m.enabled, "control: a new folder sorted first takes the target at a plain scan");
        // with add_off the mod in use stays, and the new one is off from its first scan
        mkmod(base, "P/zz/char000950"); bd2ml_rescan();
        mkmod(base, "P/aa/char000950");
        const char *one[1] = { "P/aa/char000950" };
        CHECK(bd2ml_add_off(one, 1) == 1, "add off: one folder added");
        m = find("P/aa/char000950", &found); CHECK(found && !m.enabled, "add off: the new folder is registered, switched off");
        m = find("P/zz/char000950", &found); CHECK(found && m.enabled, "add off: the mod in use stays in use");
        slurp_manager(mj, sizeof mj); CHECK(strstr(mj, "|P/aa/char000950") != NULL, "add off: saved: %s", mj);
        CHECK(bd2ml_add_off(one, 1) == 0, "add off: a second call adds nothing");
        // a target without any other mod: the new folder is off too, nothing is in use for it
        mkmod(base, "P/only/char000953");
        const char *only[3] = { "P/only/char000953", "P/nowhere/char000954", "" };
        CHECK(bd2ml_add_off(only, 3) == 1, "add off: a folder that is not there and an empty name are left out");
        m = find("P/only/char000953", &found); CHECK(found && !m.enabled, "add off: the only mod of a target comes in off");
        bd2_active_t act; CHECK(!bd2_reg_find_active("char000953", &act), "add off: nothing is in use for that target");
        // the caller spells the name precomposed, the folder is stored decomposed: the stored name is what is saved
        mkmod(base, "P/e\xCC\x81 pack/char000952");
        const char *nfc[1] = { "P/\xC3\xA9 pack/char000952" };
        int r952 = bd2ml_add_off(nfc, 1);
        m = find("P/e\xCC\x81 pack/char000952", &found);
        CHECK(r952 == 1 && found && !m.enabled, "add off: a name spelled with another normalization finds its folder (returned %d, found %d, enabled %d)", r952, found, (int)m.enabled);
        const char *abs[2] = { "/tmp", "../outside" };
        CHECK(bd2ml_add_off(abs, 2) == 0 && bd2ml_add_off(NULL, 3) == 0 && bd2ml_add_off(one, 0) == 0, "add off: paths outside mods/ and empty lists do nothing");
    }
    // left for the second run (phase_moved): an off and an on mod in X, twins in W (a on, b off), an off mod deep down
    mkmod(base, "X/char000930"); mkmod(base, "X/char000931"); mkmod(base, "W/a/char000940"); sh("cp -Rp", base, "W/a", "W/b");
    bd2ml_rescan();
    CHECK(bd2ml_set_enabled("X/char000930", false), "switch X/char000930 off");
    CHECK(bd2ml_set_enabled("Deep/a/b/c/d/e/f/g/char000900", false), "switch the deep mod off");
    m = find("W/b/char000940", &found); CHECK(found && !m.enabled, "W/b is off");
    printf("%s (%d failure(s))\n", fails ? "FAILED" : "ALL OK", fails);
    return fails != 0;
}
