// Log writer test (core/api.c): the line format for every level and area, escaping, the 4 KiB cut on a
// UTF-8 boundary, the session header and the previous session, the UI entry points (unknown area included), the log
// context, the per-call-site limit, the session valve for info lines and the mid-session rotation. Runs in a throw-away
// HOME (regtest/run.sh).
#include "internal.h"
#include <pthread.h>
#include <regex.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>
#include "engine_stubs.inc"
static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } else printf("ok   %s\n", #c); } while (0)

// ---- reading the log back: the lines written since the last call
static char *g_lines[30000]; static int g_nl; static long g_off;
static void lines_free(void) { for (int i = 0; i < g_nl; i++) free(g_lines[i]); g_nl = 0; }
static int read_new(void) {
    lines_free();
    FILE *f = fopen(bd2ml_log_path(), "rb"); if (!f) return 0;
    fseek(f, g_off, SEEK_SET);
    char *buf = NULL; size_t cap = 0; ssize_t n;
    while ((n = getline(&buf, &cap, f)) > 0 && g_nl < 30000) {
        if (buf[n - 1] == '\n') buf[n - 1] = 0;
        g_lines[g_nl++] = strdup(buf);
        g_off += n;
    }
    free(buf); fclose(f);
    return g_nl;
}
static const char *find_line(const char *needle) { for (int i = 0; i < g_nl; i++) if (strstr(g_lines[i], needle)) return g_lines[i]; return NULL; }
static int count_lines(const char *needle) { int k = 0; for (int i = 0; i < g_nl; i++) if (strstr(g_lines[i], needle)) k++; return k; }
static bool utf8_ok(const char *s) {
    for (const unsigned char *p = (const unsigned char *)s; *p; ) {
        int need = *p < 0x80 ? 0 : (*p & 0xE0) == 0xC0 ? 1 : (*p & 0xF0) == 0xE0 ? 2 : (*p & 0xF8) == 0xF0 ? 3 : -1;
        if (need < 0) return false;
        p++;
        for (int i = 0; i < need; i++, p++) if ((*p & 0xC0) != 0x80) return false;
    }
    return true;
}
// The format: `YYYY-MM-DD HH:MM:SS.mmm L [main] area:   message`, the level at column 24, the thread at 26, the area
// field (8 wide) at 33, the message at 41.
static regex_t g_re;
static bool line_ok(const char *l) {
    if (regexec(&g_re, l, 0, NULL, 0) != 0) return false;
    if (strlen(l) < 41 || !strchr("IWE", l[24]) || l[40] != ' ') return false;
    const char *colon = strchr(l + 33, ':'); if (!colon || colon > l + 40) return false;
    for (const char *p = colon + 1; p < l + 41; p++) if (*p != ' ') return false;
    return utf8_ok(l) && strlen(l) <= 4096 + 96 && !strchr(l, '\r') && !strchr(l, '\t');
}
static int bad_lines(void) { int k = 0; for (int i = 0; i < g_nl; i++) if (!line_ok(g_lines[i])) { if (k++ < 5) printf("     bad line: %.120s\n", g_lines[i]); } return k; }
static const char *msg_of(const char *l) { return l && strlen(l) >= 41 ? l + 41 : ""; }

static void *bg_thread(void *arg) { (void)arg; LOG(BAKE, "probe from a background thread"); return NULL; }

int main(void) {
    char *areas = NULL; size_t al = 0;
    for (int a = 0; a < BD2_A_COUNT; a++) { size_t l = strlen(bd2_area_name(a)); areas = realloc(areas, al + l + 2); if (al) areas[al++] = '|'; memcpy(areas + al, bd2_area_name(a), l + 1); al += l; }
    char pat[512]; snprintf(pat, sizeof pat, "^[0-9]{4}-[0-9]{2}-[0-9]{2} [0-9]{2}:[0-9]{2}:[0-9]{2}\\.[0-9]{3} [IWE] (\\[main\\]|\\[bg\\]  ) (%s):", areas);
    free(areas);
    if (regcomp(&g_re, pat, REG_EXTENDED | REG_NOSUB) != 0) { printf("FAIL: regex\n"); return 1; }

    // ---- the previous session, the startup rotation, the header
    const char *lp = bd2ml_log_path(); char cmd[1400];
    snprintf(cmd, sizeof cmd, "mkdir -p \"$(dirname '%s')\"", lp); system(cmd);
    FILE *f = fopen(lp, "w");
    fputs("2026-01-01 10:00:00.000 I [main] boot:   ==== session start: iBD2ModManager 0.0.1 (api 1, build X), game 1 (1), iOS 18.0 (x), device a / b, pid 4242, tz +00:00, data mode ====\n"
          "2026-01-01 10:05:00.123 I [bg]   mods:   the previous session's last line\n", f);
    fclose(f);
    bd2_log_rotate(8L << 20);
    bd2_log_session_header();
    char pts[32]; int ppid = 0; bd2_log_previous(pts, sizeof pts, &ppid);
    CHECK(!strcmp(pts, "2026-01-01 10:05:00.123") && ppid == 4242, "previous session: last line %s, pid %d", pts, ppid);
    struct stat st; stat(lp, &st); g_off = 0; read_new();
    const char *h = find_line("==== session start: iBD2ModManager " BD2ML_LOADER_VERSION);
    char apis[16]; snprintf(apis, sizeof apis, "(api %d,", BD2ML_API_VERSION);
    CHECK(h && strstr(h, apis) && strstr(h, ", data mode") && strstr(h, " boot:   ==== ") && h[24] == 'I', "header: %s", h ? h : "(none)");
#ifndef BD2_EXT
    CHECK(h && !strstr(h, "extension present"), "the public header names no extension");
#endif
    CHECK(h && (strstr(h, ", tz +") || strstr(h, ", tz -")), "header carries the time zone");

    // ---- every level and area
    for (int l = 0; l < 3; l++) for (int a = 0; a < BD2_A_COUNT; a++) bd2_logf_at(l, (bd2_area_t)a, "probe level %d area %s", l, bd2_area_name(a));
    read_new();
    CHECK(g_nl == 3 * BD2_A_COUNT, "%d lines for %d probes", g_nl, 3 * BD2_A_COUNT);
    CHECK(bad_lines() == 0, "every probe line has the format");
    int right = 0;
    for (int i = 0; i < g_nl; i++) {
        int l = -1; char an[16] = ""; sscanf(msg_of(g_lines[i]), "probe level %d area %15s", &l, an);
        char field[16]; snprintf(field, sizeof field, "%s:", an);
        if (l >= 0 && g_lines[i][24] == "IWE"[l] && !strncmp(g_lines[i] + 33, field, strlen(field)) && !strncmp(g_lines[i] + 26, "[main]", 6)) right++;
    }
    CHECK(right == g_nl, "level letter, area field and thread match the call (%d of %d)", right, g_nl);

    // ---- escaping and UTF-8
    LOG(MODS, "a\nb\tc\rd\x01" "e\x7f" "f");
    LOG(MODS, "char000101 '\xe5\x90\x8d\xe5\x89\x8d/\xe4\xb8\xad\xe6\x96\x87': in use");
    read_new();
    CHECK(g_nl == 2 && !strcmp(msg_of(g_lines[0]), "a\\nb\\tc\\rd\\x01e\\x7ff"), "control characters escaped: %s", g_nl ? msg_of(g_lines[0]) : "");
    CHECK(g_nl == 2 && !strcmp(msg_of(g_lines[1]), "char000101 '\xe5\x90\x8d\xe5\x89\x8d/\xe4\xb8\xad\xe6\x96\x87': in use"), "CJK passes unchanged");

    // ---- the 4 KiB cut, on a UTF-8 boundary whatever the alignment, through every path
    char big[5200]; size_t bn = 0; while (bn + 3 < 5000) { memcpy(big + bn, "\xe4\xb8\x80", 3); bn += 3; } big[bn] = 0;
    for (int pre = 0; pre < 4; pre++) LOG(TEX, "%.*s%s", pre, "xyz", big);
    for (int pre = 0; pre < 4; pre++) { char m[5300]; snprintf(m, sizeof m, "%.*s%s", pre, "xyz", big); bd2ml_log_area(1, "ui", m); }
    char ctl[2100]; memset(ctl, 1, 2000); ctl[2000] = 0; LOG(TEX, "%s", ctl);   // 8000 bytes once escaped
    read_new();
    CHECK(g_nl == 9, "%d lines for 9 long calls", g_nl);
    CHECK(bad_lines() == 0, "long lines: format, UTF-8 and <= 4 KiB");
    CHECK(count_lines(" \xe2\x80\xa6 (+") == 9, "every cut line carries the mark (%d)", count_lines(" \xe2\x80\xa6 (+"));

    // ---- the UI entry points
    bd2ml_log("panel: opened");
    bd2ml_log_at(2, "import: the archive is damaged");
    bd2ml_log_area(1, "nosuch", "an unknown area");
    bd2ml_log_area(0, NULL, "no area");
    bd2ml_log_area(0, "mods", "switched on from the panel");
    bd2ml_log_area(0, "ui", NULL);   // ignored
    read_new();
    CHECK(g_nl == 5 && bad_lines() == 0, "%d UI lines, all in the format", g_nl);
    const char *u = find_line("panel: opened");
    CHECK(u && u[24] == 'I' && !strncmp(u + 33, "ui:     panel: opened", 21), "bd2ml_log: info, area ui, no prefix: %s", u ? u + 24 : "");
    u = find_line("archive is damaged"); CHECK(u && u[24] == 'E' && !strncmp(u + 33, "ui:", 3), "bd2ml_log_at keeps the level, area ui");
    u = find_line("an unknown area"); CHECK(u && u[24] == 'W' && !strcmp(msg_of(u), "nosuch? an unknown area") && !strncmp(u + 33, "ui:", 3), "an unknown area goes to ui with its name: %s", u ? msg_of(u) : "");
    u = find_line("no area"); CHECK(u && !strcmp(msg_of(u), "(null)? no area"), "a NULL area goes to ui");
    u = find_line("from the panel"); CHECK(u && !strncmp(u + 33, "mods:   switched on", 19), "bd2ml_log_area with a known area");

    // ---- the log context and the thread column
    { LOG_CTX(LOAD, "char000101 'A/char000101'"); LOGC(1, "texture %s missing", "char000101_2.png"); LOG_CTX_END(); }
    LOGC(0, "outside any context");
    pthread_t th; pthread_create(&th, NULL, bg_thread, NULL); pthread_join(th, NULL);
    read_new();
    u = find_line("texture char000101_2.png missing");
    CHECK(u && u[24] == 'W' && !strcmp(u + 33, "load:   char000101 'A/char000101': texture char000101_2.png missing"), "LOGC: area and subject from the context: %s", u ? u + 33 : "");
    u = find_line("outside any context"); CHECK(u && !strncmp(u + 33, "spine:  outside", 15), "LOG_CTX_END restores the default context");
    u = find_line("from a background thread"); CHECK(u && !strncmp(u + 26, "[bg]   bake:", 12), "a background thread writes [bg]");

    // ---- the per-call-site limit (format pointer; area + first word for UI lines) and the counters
    bd2_log_stats_t s0; bd2_log_stats(&s0);
    for (int i = 0; i < 250; i++) LOG(SCENE, "repeat %d", i);
    for (int i = 0; i < 250; i++) { char m[32]; snprintf(m, sizeof m, "tap %d", i); bd2ml_log_area(0, "ui", m); }
    for (int i = 0; i < 3; i++) { char m[32]; snprintf(m, sizeof m, "other %d", i); bd2ml_log_area(0, "ui", m); }
    read_new();
    bd2_log_stats_t s1; bd2_log_stats(&s1);
    CHECK(count_lines("scene:  repeat ") == 200 && count_lines("ui:     tap ") == 200 && count_lines("ui:     other ") == 3, "200 lines per call site (%d, %d)", count_lines("scene:  repeat "), count_lines("ui:     tap "));
    CHECK(count_lines("log: further lines like \"repeat 199") == 1 && count_lines("log: further lines like \"tap 199") == 1, "one note per limited call site");
    CHECK(s1.suppressed - s0.suppressed == 100, "suppressed counted: %u", s1.suppressed - s0.suppressed);
    CHECK(bad_lines() == 0, "limit notes in the format");
    // warnings: the probes, 4 long UI lines, the unknown area, the LOGC line; errors: the probes, bd2ml_log_at(2)
    CHECK(s1.lines[1] == BD2_A_COUNT + 6 && s1.lines[2] == BD2_A_COUNT + 1, "warnings %u, errors %u counted", s1.lines[1], s1.lines[2]);
    CHECK(strstr(s1.first_w, "boot:   probe level 1 area boot") == s1.first_w + 9, "first warning: %s", s1.first_w);
    CHECK(strstr(s1.last_e, "ui:     import: the archive is damaged") != NULL, "last error: %s", s1.last_e);
    CHECK(utf8_ok(s1.first_w) && utf8_ok(s1.last_e), "the Status copies are valid UTF-8");
    LOGE(TEX, "%s", big); bd2_log_stats(&s1);
    CHECK(utf8_ok(s1.last_e) && strlen(s1.last_e) < sizeof s1.last_e, "a long last error is cut on a UTF-8 boundary");

    // ---- the session valve: past 20,000 lines only warnings and errors are written
    for (int i = 0; i < 20500; i++) { char m[48]; snprintf(m, sizeof m, "v%d filler", i); bd2ml_log_area(0, "chars", m); }
    LOGW(MEM, "a warning after the valve");
    read_new();
    bd2_log_stats_t s2; bd2_log_stats(&s2);
    CHECK(count_lines("log: more than 20000 lines this session; info lines are no longer written") == 1, "one valve note");
    CHECK(find_line("a warning after the valve") != NULL, "warnings still written after the valve");
    CHECK(s2.dropped_info > 0 && !find_line("v20499 filler"), "info lines dropped after the valve (%u)", s2.dropped_info);
    CHECK(bad_lines() == 0, "valve lines in the format");

    // ---- mid-session rotation past 8 MiB
    char wide[4001]; memset(wide, 'w', 4000); wide[4000] = 0;
    for (int i = 0; i < 2200; i++) { char m[4100]; snprintf(m, sizeof m, "r%d %s", i, wide); bd2ml_log_area(1, "tex", m); }
    char old[1400]; snprintf(old, sizeof old, "%s.1", lp);
    CHECK(stat(old, &st) == 0 && st.st_size > (8L << 20), "the full part moved to .1 (%lld bytes)", (long long)st.st_size);
    g_off = 0; read_new();
    CHECK(g_nl > 0 && strstr(g_lines[0], "boot:   log: continued; the earlier part of this session is in bd2modloader.log.1"), "the new part says where the rest is: %.100s", g_nl ? g_lines[0] : "");
    CHECK(bad_lines() == 0, "lines after the rotation in the format");

    lines_free(); regfree(&g_re);
    printf(fails ? "log_test: %d FAILURE(S)\n" : "log_test: ALL OK\n", fails);
    return fails ? 1 : 0;
}
