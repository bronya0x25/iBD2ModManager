// api.c — paths, log, lock, status, UI-ready callback and the small switches of the public API (bd2ml.h).
// Nothing in here touches IL2CPP; the Unity side lives in bd2modloader.c.
#include "internal.h"
#include "storage.h"
#include <stdio.h>
#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <stdatomic.h>
#include <time.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <TargetConditionals.h>
#include <dispatch/dispatch.h>
#include <CoreFoundation/CoreFoundation.h>

bd2_state_t bd2_state = {
    .level_running = -1, .level_voice = -1, .level_highest = -1, .level_actor = -1, .actor_now = -1, .level_voice_now = -1,
    .hook_rc = { [0 ... BD2_HOOK_COUNT - 1] = BD2_RC_NOT_TRIED },
};

// ---------------------------------------------------------------- paths ----
static char g_base[1024], g_mods[1100], g_logp[1100], g_dis[1100], g_dbp[1100], g_icons[1150];
static pthread_once_t g_paths_once = PTHREAD_ONCE_INIT;
static void paths_init(void) {
    const char *home = getenv("HOME"); if (!home || !*home) home = "/tmp";
    // 0.5.1: everything sits directly in the app's Documents folder (what the Files app shows for the game):
    // Documents/mods, Documents/manager.db, Documents/bd2modloader.log and the marker files.
    snprintf(g_base, sizeof g_base, "%s/Documents", home);
    snprintf(g_mods, sizeof g_mods, "%s/mods", g_base);
    snprintf(g_logp, sizeof g_logp, "%s/bd2modloader.log", g_base);
    snprintf(g_dis, sizeof g_dis, "%s/disabled", g_base);
    snprintf(g_dbp, sizeof g_dbp, "%s/manager.db", g_base);
    snprintf(g_icons, sizeof g_icons, "%s/cache/icons", g_base);
    mkdir(g_base, 0755); mkdir(g_mods, 0755);
    { char c[1100]; snprintf(c, sizeof c, "%s/cache", g_base); mkdir(c, 0755); mkdir(g_icons, 0755); }
}
#define PATHS() pthread_once(&g_paths_once, paths_init)
const char *bd2ml_base_dir(void)    { PATHS(); return g_base; }
const char *bd2ml_mods_dir(void)    { PATHS(); return g_mods; }
const char *bd2ml_log_path(void)    { PATHS(); return g_logp; }
const char *bd2_disabled_path(void) { PATHS(); return g_dis; }
const char *bd2_icon_cache_dir(void) { PATHS(); return g_icons; }
const char *bd2_db_path(void) { PATHS(); return g_dbp; }

// ---------------------------------------------------------------- lock ----
static pthread_mutex_t g_mu;
static pthread_once_t g_mu_once = PTHREAD_ONCE_INIT;
static void mu_init(void) {
    pthread_mutexattr_t a; pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&g_mu, &a); pthread_mutexattr_destroy(&a);
}
void bd2_lock(void)   { pthread_once(&g_mu_once, mu_init); pthread_mutex_lock(&g_mu); }
void bd2_unlock(void) { pthread_mutex_unlock(&g_mu); }
bool bd2_on_main_thread(void) { return pthread_main_np() != 0; }

// ---------------------------------------------------------------- log ----
// The writer (internal.h). A line is formatted and escaped on the caller's stack, then appended with
// one write under g_log_mu. Bounds: 4 KiB per line; 200 lines per call site (the format string, or area + first word
// of a UI message) per session, then one note; past 20,000 lines a session writes only warnings and errors; past
// 8 MiB the file moves to bd2modloader.log.1 mid-session and the new file says so in its first line.
#define LOG_LINE_MAX 4096
#define LOG_KIND_MAX 200
#define LOG_SESSION_MAX 20000
#define LOG_ROTATE_BYTES (8L << 20)
#define LOG_KIND_CAP 1024
static pthread_mutex_t g_log_mu = PTHREAD_MUTEX_INITIALIZER;
static const char *const g_area_names[BD2_A_COUNT] = { "boot", "hook", "mods", "load", "spine", "scene", "tex", "bake", "mem",
                                                       "compat", "chars", "import", "ui", "ext" };
_Thread_local bd2_log_ctx_t bd2_log_ctx = { BD2_A_SPINE, NULL };
static struct { uintptr_t key; unsigned n; } g_kind[LOG_KIND_CAP];   // under g_log_mu
static bd2_log_stats_t g_ls;                                        // under g_log_mu
static unsigned g_log_total;
static uint64_t g_t0_ns;
static uint64_t mono_ns(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec; }
double bd2_uptime_s(void) { return g_t0_ns ? (double)(mono_ns() - g_t0_ns) / 1e9 : 0.0; }
const char *bd2_area_name(int area) { return area >= 0 && area < BD2_A_COUNT ? g_area_names[area] : "ui"; }
static unsigned kind_hit(uintptr_t key) {   // g_log_mu held: how many lines of this kind including this one (0 = table full: no limit)
    size_t i = (size_t)((key >> 3) * 2654435761u) % LOG_KIND_CAP;
    for (int probe = 0; probe < LOG_KIND_CAP; probe++, i = (i + 1) % LOG_KIND_CAP) {
        if (g_kind[i].key == key) return ++g_kind[i].n;
        if (!g_kind[i].key) { g_kind[i].key = key; g_kind[i].n = 1; return 1; }
    }
    return 0;
}
void bd2_utf8_trim(char *s) {
    size_t n = strlen(s), k = n; while (k > 0 && ((unsigned char)s[k - 1] & 0xC0) == 0x80) k--;
    if (k > 0 && ((unsigned char)s[k - 1] & 0xC0) == 0xC0) {
        unsigned char lead = (unsigned char)s[k - 1]; size_t need = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : 2;
        if (n - (k - 1) < need) s[k - 1] = 0;
    } else if (k == 0 && n) s[0] = 0;   // only continuation bytes
}
// Escapes control characters and cuts at `cap` bytes on a UTF-8 boundary with a "… (+N bytes)" mark. Returns the length.
static size_t log_escape(const char *in, size_t n, char *out, size_t cap) {
    size_t o = 0, i = 0;
    for (; i < n; i++) {
        unsigned char c = (unsigned char)in[i];
        char e[5]; size_t el = 1; e[0] = (char)c;
        if (c == '\n') { e[0] = '\\'; e[1] = 'n'; el = 2; }
        else if (c == '\r') { e[0] = '\\'; e[1] = 'r'; el = 2; }
        else if (c == '\t') { e[0] = '\\'; e[1] = 't'; el = 2; }
        else if (c < 0x20 || c == 0x7f) { snprintf(e, sizeof e, "\\x%02x", c); el = 4; }
        if (o + el + 24 > cap) break;
        memcpy(out + o, e, el); o += el;
    }
    if (i < n) {   // cut: never inside a UTF-8 sequence
        size_t k = o; while (k > 0 && ((unsigned char)out[k - 1] & 0xC0) == 0x80) k--;
        if (k > 0 && ((unsigned char)out[k - 1] & 0xC0) == 0xC0) {
            unsigned char lead = (unsigned char)out[k - 1]; size_t need = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : 2;
            if (o - (k - 1) < need) { i -= o - (k - 1); o = k - 1; }
        }
        int m = snprintf(out + o, cap - o, " \xE2\x80\xA6 (+%zu bytes)", n - i);
        if (m > 0) o += (size_t)m < cap - o ? (size_t)m : cap - o - 1;
    }
    out[o] = 0;
    return o;
}
static void log_emit(int level, int area, uintptr_t kind, const char *subject, const char *msg, size_t mlen) {
    PATHS();
    if (level < 0) level = 0; if (level > 2) level = 2;
    if (area < 0 || area >= BD2_A_COUNT) area = BD2_A_UI;
    struct timeval tv; gettimeofday(&tv, NULL); struct tm tmv; localtime_r(&tv.tv_sec, &tmv);
    char ts[24]; strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%S", &tmv);
    char af[12]; snprintf(af, sizeof af, "%s:", g_area_names[area]);
    char line[LOG_LINE_MAX + 96];
    int pre = snprintf(line, sizeof line, "%s.%03d %c %s %-7s ", ts, (int)(tv.tv_usec / 1000), "IWE"[level], pthread_main_np() ? "[main]" : "[bg]  ", af);
    size_t o = (size_t)pre;
    if (subject && *subject) { char sb[200]; int sl = snprintf(sb, sizeof sb, "%s: ", subject); o += log_escape(sb, sl > 0 && (size_t)sl < sizeof sb ? (size_t)sl : strlen(sb), line + o, 220); }
    o += log_escape(msg, mlen, line + o, LOG_LINE_MAX - (o - (size_t)pre));
    line[o++] = '\n'; line[o] = 0;
    pthread_mutex_lock(&g_log_mu);
    bool note_kind = false, note_valve = false;
    if (++g_log_total > LOG_SESSION_MAX && level == 0) {
        if (++g_ls.dropped_info > 1) { pthread_mutex_unlock(&g_log_mu); return; }
        note_valve = true;
    }
    unsigned k = kind ? kind_hit(kind) : 0;
    if (k > LOG_KIND_MAX) { g_ls.suppressed++; pthread_mutex_unlock(&g_log_mu); return; }
    if (k == LOG_KIND_MAX) note_kind = true;
    FILE *f = fopen(g_logp, "a");
    if (f) {
        if (!note_valve) fwrite(line, 1, o, f);
        if (note_kind || note_valve) {
            char nl[LOG_LINE_MAX + 96]; size_t q = (size_t)snprintf(nl, sizeof nl, "%s.%03d W %s %-7s ", ts, (int)(tv.tv_usec / 1000), pthread_main_np() ? "[main]" : "[bg]  ", note_valve ? "boot:" : af);
            if (note_valve) q += (size_t)snprintf(nl + q, sizeof nl - q, "log: more than %d lines this session; info lines are no longer written (warnings and errors are)\n", LOG_SESSION_MAX);
            else { char head[64]; size_t hl = 0; for (size_t i = (size_t)pre; i < o - 1 && hl < 48; i++) head[hl++] = line[i]; head[hl] = 0;
                   bd2_utf8_trim(head);
                   q += (size_t)snprintf(nl + q, sizeof nl - q, "log: further lines like \"%s\xE2\x80\xA6\" are not written this session (%d written)\n", head, LOG_KIND_MAX); }
            fwrite(nl, 1, q, f);
        }
        long size = ftell(f);
        if (ferror(f)) g_ls.write_fail++;
        fclose(f);
        if (!note_valve) {
            g_ls.lines[level]++;
            if (level == 1 && !g_ls.first_w[0]) snprintf(g_ls.first_w, sizeof g_ls.first_w, "%.8s %s", ts + 11, line + 33);
            if (level == 2) snprintf(g_ls.last_e, sizeof g_ls.last_e, "%.8s %s", ts + 11, line + 33);
            char *rec = level == 1 ? g_ls.first_w : level == 2 ? g_ls.last_e : NULL;
            if (rec) { char *nlp = strchr(rec, '\n'); if (nlp) *nlp = 0; bd2_utf8_trim(rec); }
        }
        if (size > LOG_ROTATE_BYTES) {   // mid-session rotation: the current part becomes .1
            char old[1200]; snprintf(old, sizeof old, "%s.1", g_logp); rename(g_logp, old);
            FILE *g = fopen(g_logp, "a");
            if (g) { fprintf(g, "%s.%03d I %s %-7s log: continued; the earlier part of this session is in bd2modloader.log.1\n", ts, (int)(tv.tv_usec / 1000), pthread_main_np() ? "[main]" : "[bg]  ", "boot:"); fclose(g); }
        }
    } else g_ls.write_fail++;
    pthread_mutex_unlock(&g_log_mu);
}
static void log_vwrite(int level, int area, uintptr_t kind, const char *subject, const char *fmt, va_list ap) {
    char msg[LOG_LINE_MAX];
    va_list ap2; va_copy(ap2, ap);
    int n = vsnprintf(msg, sizeof msg, fmt, ap);
    if (n < 0) { va_end(ap2); return; }
    if ((size_t)n < sizeof msg) { va_end(ap2); log_emit(level, area, kind, subject, msg, (size_t)n); return; }
    // longer than a line: format it whole so that the one cut (log_escape: UTF-8 boundary, "+N bytes") counts right
    char *big = malloc((size_t)n + 1);
    if (big) { vsnprintf(big, (size_t)n + 1, fmt, ap2); log_emit(level, area, kind, subject, big, (size_t)n); free(big); }
    else log_emit(level, area, kind, subject, msg, sizeof msg - 1);   // log_escape cuts it on a UTF-8 boundary
    va_end(ap2);
}
void bd2_logf_at(int level, bd2_area_t area, const char *fmt, ...) { va_list ap; va_start(ap, fmt); log_vwrite(level, (int)area, (uintptr_t)fmt, NULL, fmt, ap); va_end(ap); }
void bd2_logf_ctx(int level, const char *fmt, ...) { va_list ap; va_start(ap, fmt); log_vwrite(level, (int)bd2_log_ctx.area, (uintptr_t)fmt, bd2_log_ctx.subject, fmt, ap); va_end(ap); }
void bd2_log_stats(bd2_log_stats_t *out) { pthread_mutex_lock(&g_log_mu); *out = g_ls; pthread_mutex_unlock(&g_log_mu); }
static void sysctl_str(const char *name, char *out, size_t cap) { size_t n = cap; if (sysctlbyname(name, out, &n, NULL, 0) != 0 || !n) snprintf(out, cap, "?"); out[cap - 1] = 0; }
// The previous session, read before this one's header is written: the time of its last line and its pid.
static char g_prev_ts[32]; static int g_prev_pid; static bool g_prev_done;
static void log_capture_previous(void) {   // once, before the startup rotation and the header
    if (g_prev_done) return;
    g_prev_done = true;
    FILE *f = fopen(g_logp, "rb"); if (!f) return;
    fseek(f, 0, SEEK_END); long size = ftell(f); long want = size > 65536 ? 65536 : size;
    char *buf = malloc((size_t)want + 1); if (!buf) { fclose(f); return; }
    fseek(f, size - want, SEEK_SET); size_t got = fread(buf, 1, (size_t)want, f); buf[got] = 0; fclose(f);
    char *last = NULL, *p = buf;
    while (p && *p) {   // every complete line: the last one with a timestamp, the last header's pid
        char *nl = strchr(p, '\n'); if (nl) *nl = 0;
        if (strlen(p) > 23 && p[4] == '-' && p[10] == ' ' && p[19] == '.') last = p;
        else if (p[0] == '[' && strlen(p) > 10 && p[9] == ']') last = p;
        char *h = strstr(p, "==== session start: "), *pp = h ? strstr(h, ", pid ") : NULL;
        if (pp) g_prev_pid = atoi(pp + 6);
        p = nl ? nl + 1 : NULL;
    }
    if (last) { if (last[0] == '[') snprintf(g_prev_ts, sizeof g_prev_ts, "%.8s", last + 1); else snprintf(g_prev_ts, sizeof g_prev_ts, "%.23s", last); }
    free(buf);
}
void bd2_log_previous(char *ts, size_t cap, int *pid) { if (ts && cap) snprintf(ts, cap, "%s", g_prev_ts); if (pid) *pid = g_prev_pid; }
void bd2_log_session_header(void) {
    PATHS();
    if (!g_t0_ns) g_t0_ns = mono_ns();
    log_capture_previous();
    char machine[64], model[64], osv[64], osb[64];
    sysctl_str("hw.machine", machine, sizeof machine); sysctl_str("hw.model", model, sizeof model);
    sysctl_str("kern.osproductversion", osv, sizeof osv); sysctl_str("kern.osversion", osb, sizeof osb);
    time_t now = time(NULL); struct tm tmv; localtime_r(&now, &tmv); long off = tmv.tm_gmtoff;
    char tz[16]; snprintf(tz, sizeof tz, "%c%02ld:%02ld", off < 0 ? '-' : '+', labs(off) / 3600, (labs(off) % 3600) / 60);
    char msg[600];
    int n = snprintf(msg, sizeof msg, "==== session start: iBD2ModManager %s (api %d, build %s), game %s (%s), %s %s (%s), device %s / %s, pid %d, tz %s, data mode%s ====",
                     BD2ML_LOADER_VERSION, BD2ML_API_VERSION, bd2ml_build_id(), bd2_game_version(), bd2_game_build(),
#if TARGET_OS_MACCATALYST
                     "macOS",
#else
                     "iOS",
#endif
                     osv, osb, machine, model, getpid(), tz,
#ifdef BD2ML_DEV_BUILD
                     ", development build"
#endif
#ifdef BD2_EXT
                     ", extension present"
#else
                     ""
#endif
    );
    log_emit(0, BD2_A_BOOT, 0, NULL, msg, n > 0 && (size_t)n < sizeof msg ? (size_t)n : strlen(msg));
}

void bd2_log_rotate(long max_bytes) {
    PATHS();
    log_capture_previous();
    pthread_mutex_lock(&g_log_mu);
    struct stat st;
    if (stat(g_logp, &st) == 0 && st.st_size > max_bytes) {
        char old[1200]; snprintf(old, sizeof old, "%s.1", g_logp);
        rename(g_logp, old);
    }
    pthread_mutex_unlock(&g_log_mu);
}

// UI lines: the area by name (closed set), one line per call; the kind for the limiter is the area + the message's
// first word (a UI call site has no format pointer).
void bd2ml_log_area(int level, const char *area, const char *message) {
    if (!message) return;
    int a = -1;
    for (int i = 0; area && i < BD2_A_COUNT; i++) if (!strcmp(area, g_area_names[i])) { a = i; break; }
    char tmp[LOG_LINE_MAX];
    const char *m = message; size_t mlen = strlen(message);
    if (a < 0) { int n = snprintf(tmp, sizeof tmp, "%s? %s", area ? area : "(null)", message); m = tmp; mlen = n > 0 && (size_t)n < sizeof tmp ? (size_t)n : strlen(tmp); a = BD2_A_UI; }
    uint64_t h = 1469598103934665603ull ^ (uint64_t)(a + 1);
    for (const char *c = m; *c && *c != ':' && *c != ' ' && c - m < 32; c++) { h ^= (unsigned char)*c; h *= 1099511628211ull; }
    log_emit(level, a, (uintptr_t)(h | 1u), NULL, m, mlen);
}
void bd2ml_log_at(int level, const char *message) { bd2ml_log_area(level, "ui", message); }
void bd2ml_log(const char *message) { bd2ml_log_area(0, "ui", message); }

// Paths for the log and Status: never the container path (it carries the Mac user name / the app's container UUID).
void bd2_rel_of(const char *path, char *out, size_t cap) {
    if (!out || !cap) return;
    out[0] = 0; if (!path) return;
    const char *mods = bd2ml_mods_dir(), *base = bd2ml_base_dir(); size_t ml = strlen(mods), bl = strlen(base);
    if (!strncmp(path, mods, ml) && path[ml] == '/') { snprintf(out, cap, "%s", path + ml + 1); return; }
    if (!strncmp(path, base, bl) && path[bl] == '/') { snprintf(out, cap, "%s", path + bl + 1); return; }
    const char *home = getenv("HOME"); size_t hl = home ? strlen(home) : 0;
    if (hl && !strncmp(path, home, hl) && (path[hl] == '/' || !path[hl])) { snprintf(out, cap, "~%s", path + hl); return; }
    snprintf(out, cap, "%s", path);
}

char *bd2ml_log_tail(size_t max_bytes) {
    // 0 means "the whole log" (capped at 4 MiB)
    size_t cap = max_bytes ? max_bytes : (size_t)4 << 20;
    PATHS();
    char *out = NULL;
    pthread_mutex_lock(&g_log_mu);
    FILE *f = fopen(g_logp, "rb");
    if (f) {
        fseek(f, 0, SEEK_END); long size = ftell(f);
        if (size < 0) size = 0;
        long start = (size_t)size > cap ? size - (long)cap : 0;
        size_t want = (size_t)(size - start);
        out = malloc(want + 1);
        if (out) {
            fseek(f, start, SEEK_SET);
            size_t got = fread(out, 1, want, f);
            out[got] = 0;
            if (start > 0) {   // drop the partial first line (also never starts mid UTF-8 sequence)
                char *nl = memchr(out, '\n', got);
                if (nl && nl + 1 < out + got) memmove(out, nl + 1, (size_t)(out + got - (nl + 1)) + 1);
            }
        }
        fclose(f);
    }
    pthread_mutex_unlock(&g_log_mu);
    if (!out) { out = malloc(1); if (out) out[0] = 0; }
    return out;
}

void bd2ml_free(void *p) { free(p); }

// ---------------------------------------------------------------- game version (main bundle Info.plist) ----
static char g_gv[64] = "unknown", g_gb[64] = "unknown";
static pthread_once_t g_gv_once = PTHREAD_ONCE_INIT;
static void copy_info_string(CFBundleRef b, CFStringRef key, char *out, size_t cap) {
    CFTypeRef v = CFBundleGetValueForInfoDictionaryKey(b, key);
    if (v && CFGetTypeID(v) == CFStringGetTypeID()) {
        char tmp[64];
        if (CFStringGetCString((CFStringRef)v, tmp, sizeof tmp, kCFStringEncodingUTF8) && tmp[0]) snprintf(out, cap, "%s", tmp);
    }
}
static void gv_init(void) {
    CFBundleRef b = CFBundleGetMainBundle();
    if (!b) return;
    copy_info_string(b, CFSTR("CFBundleShortVersionString"), g_gv, sizeof g_gv);
    copy_info_string(b, kCFBundleVersionKey, g_gb, sizeof g_gb);
}
const char *bd2_game_version(void) { pthread_once(&g_gv_once, gv_init); return g_gv; }
const char *bd2_game_build(void)   { pthread_once(&g_gv_once, gv_init); return g_gb; }

// ---------------------------------------------------------------- build id (the Mach-O UUID of this dylib) ----
// The linker writes an LC_UUID computed from the output, and code signing leaves it alone, so a release's dylib keeps
// its id after a sideloading tool re-signs it. `dwarfdump --uuid libbd2modloader.dylib` prints the same value for a
// file; a release lists it next to the SHA-256 sums.
#include <dlfcn.h>
#include <mach-o/loader.h>
static char g_build_id[40] = "unknown";
static pthread_once_t g_bid_once = PTHREAD_ONCE_INIT;
static void bid_init(void) {
    Dl_info info;
    if (!dladdr((const void *)bid_init, &info) || !info.dli_fbase) return;
    const struct mach_header_64 *mh = info.dli_fbase;
    if (mh->magic != MH_MAGIC_64) return;
    const struct load_command *lc = (const struct load_command *)(mh + 1);
    for (uint32_t i = 0; i < mh->ncmds; i++) {
        if (lc->cmd == LC_UUID) {
            const uint8_t *u = ((const struct uuid_command *)lc)->uuid;
            snprintf(g_build_id, sizeof g_build_id, "%02X%02X%02X%02X-%02X%02X-%02X%02X-%02X%02X-%02X%02X%02X%02X%02X%02X",
                     u[0], u[1], u[2], u[3], u[4], u[5], u[6], u[7], u[8], u[9], u[10], u[11], u[12], u[13], u[14], u[15]);
            return;
        }
        lc = (const struct load_command *)((const char *)lc + lc->cmdsize);
    }
}
const char *bd2ml_build_id(void) { pthread_once(&g_bid_once, bid_init); return g_build_id; }

// ---------------------------------------------------------------- status ----
void bd2ml_get_status(bd2ml_status_t *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    out->api_version = BD2ML_API_VERSION;
    bd2_lock();
    out->runtime_ready = bd2_state.runtime_ready;
    out->hooks_installed = bd2_state.hooks_installed;
    out->assets_replaced = bd2_state.assets_replaced;
    bd2_unlock();
    out->mods_registered = bd2_reg_active_count();
    out->game_version = bd2_game_version();
    out->loader_version = BD2ML_LOADER_VERSION;
    out->game_spine = bd2_game_spine();
}

#ifdef BD2_EXT
static void ext_status_detail(const bd2_state_t *s, char *b, size_t cap, size_t *np);   // private/ext_api.inc
#endif
static const char *const g_hook_names[BD2_HOOK_COUNT] = { "SkeletonGraphic.Rebuild / Update", "SkeletonRenderer.Initialize", "SkeletonAnimation.Initialize",
                                                          "SkeletonMecanim.Initialize", "Canvas.SendWillRenderCanvases", "MenuUI.Init (lobby signal)",
                                                          "NeoAgeServicePlatform_iOS.IsAvailable", "NeoIap.OnInitAsync", "CharUI.SetActive (character page)",
                                                          "ResourceVersionPolicyTable row read", "VoiceVariantTable row read",
                                                          "SpineInteractionUI.OnEnable / OnDisable",
#ifdef BD2_EXT
                                                          BD2_EXT_HOOK_NAMES
#endif
};
const char *bd2_hook_name(int id) { return id >= 0 && id < BD2_HOOK_COUNT ? g_hook_names[id] : "?"; }
static const char *rc_str(int rc, char *buf, size_t cap) {
    switch (rc) {
        case BD2_RC_NOT_TRIED: return "not attempted";
        case BD2_RC_DATA: return "redirected";
        case BD2_RC_NOT_FOUND: return "FAILED: method not found";
        case BD2_RC_NO_VTABLE: return "FAILED: vtable not located";
        case BD2_RC_SLOT_MISMATCH: return "FAILED: the vtable slot holds another method";
        case BD2_RC_NO_ENTRY: return "FAILED: no vtable entry holds the method";
        case BD2_RC_LAYOUT: return "FAILED: the engine's records are not the ones this build reads";
        case 0: return "ok";
    }
    snprintf(buf, cap, "FAILED rc=%d", rc); return buf;
}
// The Diagnostics text (Settings > Status): the state a remote reader needs first, and pointers into the log. The
// buffer grows as needed.
typedef struct { char *b; size_t n, cap; } sbuild_t;
static void sb_add(sbuild_t *t, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void sb_add(sbuild_t *t, const char *fmt, ...) {
    if (!t->b) return;
    for (;;) {
        va_list ap; va_start(ap, fmt); int k = vsnprintf(t->b + t->n, t->cap - t->n, fmt, ap); va_end(ap);
        if (k < 0) return;
        if (t->n + (size_t)k < t->cap) { t->n += (size_t)k; return; }
        size_t nc = t->cap * 2 + (size_t)k; char *nb = realloc(t->b, nc); if (!nb) { t->b[t->n] = 0; return; }
        t->b = nb; t->cap = nc;
    }
}
char *bd2ml_status_detail(void) {
    bd2_lock();
    bd2_state_t s = bd2_state;
    bd2_unlock();
    int seen = bd2_seen_count(), recs = bd2_record_count();
    int grave = bd2_graveyard_count();
    sbuild_t t = { malloc(8192), 0, 8192 }; if (!t.b) return NULL; t.b[0] = 0;
#define ADD(...) sb_add(&t, __VA_ARGS__)
    {   // who, when
        char uv[48] = ""; bd2_unity_version(uv, sizeof uv);
        double up = bd2_uptime_s(); time_t st = time(NULL) - (time_t)up; struct tm tmv; localtime_r(&st, &tmv);
        char started[32]; strftime(started, sizeof started, "%Y-%m-%d %H:%M:%S", &tmv);
        long off = tmv.tm_gmtoff;
        ADD("loader %s (api %d), build %s"
#ifdef BD2ML_DEV_BUILD
            " (development build)"
#endif
            ", game %s (%s)%s%s\n", BD2ML_LOADER_VERSION, BD2ML_API_VERSION, bd2ml_build_id(), bd2_game_version(), bd2_game_build(), uv[0] ? ", Unity " : "", uv);
        ADD("session: started %s (UTC%c%02ld:%02ld), up %.0f min, pid %d\n", started, off < 0 ? '-' : '+', labs(off) / 3600, (labs(off) % 3600) / 60, up / 60.0, getpid());
        char prev[400]; bd2_prev_session(prev, sizeof prev); if (prev[0]) ADD("previous session: %s\n", prev);
        char rel[1100]; bd2_rel_of(bd2ml_base_dir(), rel, sizeof rel); ADD("folder: %s\n", rel);
    }
    if (s.layout_failed) ADD("state: FAILED: the game runs on an engine this build was not written for (%s); nothing is redirected, mods are off this session\n", s.resolve_miss[0] ? s.resolve_miss : "see the log");
    else if (s.resolve_failed) ADD("state: FAILED: the engine's classes did not resolve (at %s); mods are off this session\n", s.resolve_miss[0] ? s.resolve_miss : "see the log");
    else if (s.hooks_installed) ADD("state: active%s (data mode: no code patched; the Spine entry points are redirected through class vtables, the canvas tick through its MethodInfo entry)\n", s.paused ? ", paused: mods are not applied" : "");
    else if (s.runtime_ready) ADD("state: runtime up but hooks incomplete (see hooks below and the log)\n");
    else if (s.ui_reason[0] && (strstr(s.ui_reason, "missing") || strstr(s.ui_reason, "failed") || strstr(s.ui_reason, "no timer"))) ADD("state: FAILED: %s\n", s.ui_reason);
    else if (s.unity_seen) ADD("state: waiting for the IL2CPP runtime\n");
    else ADD("state: waiting for UnityFramework\n");
    ADD("resolve: %s%s\n", s.resolve_failed ? "FAILED at " : s.runtime_ready ? "ok" : "not yet", s.resolve_failed ? (s.resolve_miss[0] ? s.resolve_miss : "?") : "");
    ADD("user agreement: %s\n", s.agreement_pending ? "pending (mods are held until it is accepted)" : "accepted");
    {   // the log itself: where to look
        bd2_log_stats_t ls; bd2_log_stats(&ls);
        ADD("log: %u lines this session: %u warning(s), %u error(s)", ls.lines[0] + ls.lines[1] + ls.lines[2], ls.lines[1], ls.lines[2]);
        if (ls.suppressed || ls.dropped_info) ADD("; %u line(s) not written by the limits", ls.suppressed + ls.dropped_info);
        if (ls.write_fail) ADD("; %u write(s) FAILED", ls.write_fail);
        ADD("\n");
        if (ls.first_w[0]) ADD("log: first warning: %s\n", ls.first_w);
        if (ls.last_e[0]) ADD("log: last error: %s\n", ls.last_e);
    }
    { char db[400]; bd2_db_health(db, sizeof db); ADD("manager.db: %s\n", db); }
    {   // hooks: a summary, then one line per hook that is not redirected and was attempted
        int att = 0, red = 0; char nt[600] = ""; size_t nl = 0;
        for (int i = 0; i < BD2_HOOK_COUNT; i++) {
            if (s.hook_rc[i] == BD2_RC_NOT_TRIED) { if (nl + 4 < sizeof nt) nl += (size_t)snprintf(nt + nl, sizeof nt - nl, "%s%s", nl ? ", " : "", g_hook_names[i]); continue; }
            att++; if (s.hook_rc[i] == BD2_RC_DATA) red++;
        }
        ADD("hooks: %d of %d attempted redirected%s%s\n", red, att, nt[0] ? "; not attempted: " : "", nt);
        for (int i = 0; i < BD2_HOOK_COUNT; i++) if (s.hook_rc[i] != BD2_RC_NOT_TRIED && s.hook_rc[i] != BD2_RC_DATA) { char tb[32]; ADD("hook %s: %s\n", g_hook_names[i], rc_str(s.hook_rc[i], tb, sizeof tb)); }
    }
    { int miss = 0, jobs = bd2_scene_stats(&miss); ADD("scene rules (textures/, modify, disable): %s; %d applied this session, %d object(s) not found\n", s.scene_hooks ? "active" : "off", jobs, miss); }
    {   // mods
        bd2_reg_summary_t rs; bd2_reg_summary(&rs);
        ADD("mods: %d in use, %d folder(s), %d off; registry %08x; assets replaced %d (%d tracked for restore); spine assets seen %d; special mods %d, %d recognised this session\n",
            rs.active, rs.listed, rs.off, rs.fp, s.assets_replaced, recs, seen, rs.special, bd2_special_seen());
        char fl[2400]; int nf = bd2_reg_failed_text(fl, sizeof fl, 10);
        if (nf) ADD("mods that failed to load this session: %d\n%s", nf, fl); else ADD("mods that failed to load this session: none\n");
    }
    ADD("memory: footprint %.0f MiB now, peak %.0f MiB, %d memory warning(s) this session (phys_footprint; a row every 10 s in memory.csv next to the log)\n", bd2_mem_footprint_mb(), bd2_mem_peak_mb(), bd2_mem_warnings());
    { double av, ua, ur, gf, mu, mh, mt, ml; int ent; bd2_mem_sensors(&av, &ua, &ur, &gf, &mu, &mh, &mt, &ml, &ent);
      { double lim, lceil, lios, hr; bool low; bd2_mem_limit(&lim, &lceil, &lios, &hr, &low);
        const char *e = ent == 1 ? "yes" : ent == 0 ? "no" : "unknown";
        if (lim < 0) ADD("memory limit: none for this process (os_proc_available_memory %.0f MiB); increased-memory-limit entitlement in this signature: %s\n", av, e);
        else {
          char now[96] = ""; if (low) snprintf(now, sizeof now, "%.0f MiB now, lowered after memory pressure (it grows back to ", lim);
          ADD("memory limit: %s%.0f MiB%s, headroom %.0f MiB under it; the lower of what iOS allows, %.0f MiB (os_proc_available_memory %.0f), and half of the device's memory, %d MiB; %d MiB kept for the game's own bursts; idle mod textures give way to the live preview and the bake, and the preview opens even when that is not enough; increased-memory-limit entitlement in this signature: %s\n",
              now, lceil, low ? ")" : "", hr, lios, av, bd2_mem_ram_half_mb(), TEX_AUTO_RESERVE_MB, e);
        } }
      { int tmb = bd2_mem_trim_mb(); bool tov = false; int base = 0; char basis[96] = ""; bd2_mem_trim_info(&tov, &base, basis, sizeof basis);
        int tnow = bd2_mem_trim_now();
        if (tnow && tnow != tmb) { char other[32]; if (tmb) snprintf(other, sizeof other, "%d MiB", tmb); else snprintf(other, sizeof other, "only when iOS asks");
          ADD("low-memory housekeeping: the game's own runs above %d MiB now, 82 %% of the lowered memory limit (otherwise %s)\n", tnow, other); }
        if (tmb && tov) ADD("low-memory housekeeping: the game's own runs above %d MiB (setting trim_mb), %d synthetic warning(s) so far\n", tmb, bd2_mem_synthetic());
        else if (tmb) ADD("low-memory housekeeping: the game's own runs above %d MiB (automatic: 82 %% of ~%d MiB, %s; setting trim_mb), %d synthetic warning(s) so far\n", tmb, base, basis, bd2_mem_synthetic()); }
      ADD("memory split: unity allocated %.0f MiB (reserved %.0f), graphics driver %.0f, managed heap %.0f used / %.0f, Metal %.0f, malloc %.0f (sensors in memory.csv; object census in memory_census.txt)\n", ua, ur, gf, mu, mh, mt, ml); }
    { double tmb = 0; int sets = 0, budget = 0, autob = 0; long ev = 0; bd2_tex_stats(&tmb, &sets, &budget, &autob, &ev);
      int fc = 0, cp = 0, uc = 0, pd = 0; bd2_tex_pages(&fc, &cp, &uc, &pd);
      if (budget < autob) ADD("mod textures: %.0f MiB in %d cached set(s), budget %d MiB (halved after a memory warning, %d otherwise), %ld set(s) evicted this session\n", tmb, sets, budget, autob, ev);
      else ADD("mod textures: %.0f MiB in %d cached set(s), budget %d MiB, %ld set(s) evicted this session\n", tmb, sets, budget, ev);
      ADD("mod pages: %d from the cache, %d compressed, %d uncompressed, %d padded, %d refused by the engine; always compressed, never downscaled\n", fc, cp, uc, pd, bd2_tex_refused());
      int vpg = 0; double vmb = 0; bd2_tex_vanilla(&vpg, &vmb);
      int fpg = 0, rl = 0, ms = 0; double fmb = 0; bd2_tex_vanilla_freed(&fpg, &fmb, &rl, &ms);
      ADD("the game's own pages under replaced assets: %d page(s), %.0f MiB seen; %d page(s), %.0f MiB unloaded after the swap; %d loaded again on restore, %d not found (setting vanilla_pages: unload | keep)\n", vpg, vmb, fpg, fmb, rl, ms);
      int bs = 0, bt = 0, bdn = 0, bsk = 0, bfl = 0, bdf = 0; bd2_tex_bake(&bs, &bt, &bdn, &bsk, &bfl, &bdf);
      int ab = bd2_tex_astc();
      if (ab) ADD("texture format: ASTC %dx%d through the system encoder (setting astc_block: 4x4 | 8x8)\n", ab, ab); else ADD("texture format: ETC2 through Texture2D.Compress (ASTC not available or not probed yet)\n");
      char held[160] = ""; bool h = bd2_bake_held(held, sizeof held);
      ADD("texture bake: %s%s%s; this pass %d of %d page(s) baked, %d already cached, %d deferred (memory), %d failed (settings bake_pages: on | off, bake_parallel: decoders at once; runs from the title screen on while there is memory to spare: on phones the headroom under the memory limit beyond %d MiB, idle mod textures giving way, on the Mac 1 GiB free)\n",
          bs == 1 ? "running" : bs == 2 ? "finished" : bs == 3 ? "checking the cache" : "idle", h ? "; a pass is due, " : "", h ? held : "", bdn, bt, bsk, bdf, bfl, TEX_AUTO_RESERVE_MB);
      int kt = 0, kd = 0, ks = 0, ku = 0, kf = 0, kdf = 0; bd2_skel_bake(&kt, &kd, &ks, &ku, &kf, &kdf); int lb = 0, lj = 0; bd2_skel_loads(&lb, &lj);
      ADD("skeleton bake: this pass %d of %d skeleton(s) converted to Spine binary, %d already cached, %d the binary cannot carry, %d failed, %d deferred (memory); skeletons loaded this session: %d from the binary, %d from JSON (setting convert_skel: on | off)\n", kd, kt, ks, ku, kf, kdf, lb, lj);
      int gs = bd2_game_spine(); bd2_reg_summary_t rs; bd2_reg_summary(&rs);
      if (gs) ADD("spine: the game runs Spine %d.%d; %d of %d listed mod(s) are made for an older Spine (%d of them active) and load converted to it; %d such load(s) this session\n", gs / 100, gs % 100, rs.compat, rs.listed, rs.compat_active, bd2_skel_compat_loads());
      else ADD("spine: the game's Spine version is not known yet\n"); }
    ADD("level of expression: saved %s", s.level_saved == BD2ML_LEVEL_V3 ? "R18" : s.level_saved == BD2ML_LEVEL_V2 ? "V2" : "Default");
    if (!s.level_hooks) {
        ADD(", unavailable in this game version\n");
    } else {
        ADD(", art %d, voice %d, highest %d%s\n", s.level_running, s.level_voice, s.level_highest,
            s.level_pending ? ", pending return to title" : "");
        ADD("level: %d of %d policy rows changed, read on %s, return to title %s, %d animation aliases\n",
            s.level_restated, s.level_reads, s.level_read_thread == 1 ? "main" : s.level_read_thread == 2 ? "worker" : "no thread yet",
            s.level_can_return ? "available" : "unavailable", s.level_alias);
        static const char *const languages[] = { "unknown", "Korean", "English", "Japanese", "Taiwanese", "Chinese" };
        int lang = s.level_voice_lang;
        ADD("voice banks: %s, selector %s, using store audio for %d/%d characters, %d/%d named banks, %d/%d scenes\n",
            languages[lang >= 1 && lang <= 5 ? lang : 0], !s.level_voice_sel ? "unavailable" : s.level_voice_set ? "applied" : "default",
            s.level_voice_chars_fall, s.level_voice_chars, s.level_voice_named_fall, s.level_voice_named,
            s.level_voice_novel_fall, s.level_voice_novel);
        ADD("voice variants: %s, %d rows read, %d flags cleared\n", s.level_voice_rows ? "active" : "unavailable",
            s.level_voice_reads, s.level_voice_cleared);
        ADD("dialogue: %s, voice %d%s, scene %s, restored %d times, lowered %d times\n",
            s.level_dub && !s.level_dub_off ? "available" : "unavailable", s.level_voice_now, s.level_dub_held ? " (store)" : "",
            !s.level_dub_screen_hook ? "unknown" : s.level_dub_screen ? "open" : "closed", s.level_dub_raised, s.level_dub_lowered);
    }
    ADD("voice actor names: %s, %s, game flag %d (%s), current %d%s, cleared %d times\n",
        s.actor_show ? "always show" : "game default", s.actor_ok && !s.actor_off ? "available" : "unavailable",
        s.level_actor, s.level_names_variant ? "variant credits" : "hide credits", s.actor_now,
        s.actor_held ? " (changed)" : "", s.actor_cleared);
#ifdef BD2_EXT
    {   // the extension writes into a plain buffer; give it room
        size_t need = t.n + 8192; if (need > t.cap) { char *nb = realloc(t.b, need); if (nb) { t.b = nb; t.cap = need; } }
        ext_status_detail(&s, t.b, t.cap, &t.n); if (t.n >= t.cap) t.n = t.cap - 1; t.b[t.n] = 0;
    }
#endif
    if (grave) ADD("retired mod object sets waiting to be released: %d (freed when the panel closes)\n", grave);
    if (s.ui_reason[0]) ADD("ui-ready: %s\n", s.ui_reason);
#undef ADD
    return t.b;
}

// ---------------------------------------------------------------- switches ----

bool bd2ml_pref_get(const char *key, char *out, size_t cap) { if (out && cap) out[0] = 0; return key && *key && bd2_db_get(key, out, cap); }
bool bd2ml_pref_set(const char *key, const char *value) { return key && *key && bd2_db_set(key, value); }
void bd2ml_memory_census(void) { bd2_mem_census_request(); }
unsigned bd2ml_memory_census_count(void) { return bd2_mem_census_count(); }
const char *bd2ml_game_language(void) { return bd2_game_language(); }
void bd2ml_health(bd2ml_health_t *out) {
    bd2_lock(); bd2_state_t s = bd2_state; bd2_unlock();
    memset(out, 0, sizeof *out);
    for (int i = 0; i < BD2_HOOK_COUNT; i++) if (s.hook_rc[i] != 0 && s.hook_rc[i] != BD2_RC_NOT_TRIED && s.hook_rc[i] != BD2_RC_DATA) out->hooks_failed++;
    out->paused = s.paused;
    snprintf(out->reason, sizeof out->reason, "%s", s.ui_reason);
    out->footprint_mb = bd2_mem_footprint_mb(); out->peak_mb = bd2_mem_peak_mb(); out->memory_warnings = bd2_mem_warnings();
    long ev = 0; bd2_tex_stats(&out->mod_tex_mb, &out->mod_sets, &out->tex_budget_mb, &out->tex_budget_auto_mb, &ev); out->tex_evicted = (int)ev;
    out->tex_budget_overridden = false;   // API 21: the budget is always automatic
    snprintf(out->tex_mode, sizeof out->tex_mode, "compressed");
    bd2_mem_device(&out->device_free_mb, &out->device_inactive_mb);
    bd2_mem_limit(&out->mem_limit_mb, &out->mem_limit_ceiling_mb, &out->mem_limit_ios_mb, &out->headroom_mb, &out->mem_limit_lowered);
    out->game_margin_mb = TEX_AUTO_RESERVE_MB;
    bd2_mem_sensors(&out->avail_mb, &out->unity_alloc_mb, &out->unity_reserved_mb, &out->gfx_mb, &out->mono_used_mb, &out->mono_heap_mb, &out->metal_mb, &out->malloc_mb, &out->mem_limit_entitled);
    if (s.hooks_installed) out->state = out->hooks_failed ? BD2ML_HEALTH_PARTIAL : BD2ML_HEALTH_ACTIVE;
    else if (s.runtime_ready) out->state = out->hooks_failed ? BD2ML_HEALTH_PARTIAL : BD2ML_HEALTH_FAILED;
    else if (s.ui_reason[0] && (strstr(s.ui_reason, "missing") || strstr(s.ui_reason, "failed"))) out->state = BD2ML_HEALTH_FAILED;
    else out->state = BD2ML_HEALTH_WAITING;
}
int bd2ml_background(int *done, int *total, char *what, size_t cap) { return bd2_bake_progress(done, total, what, cap); }
bool bd2ml_is_paused(void) { bd2_lock(); bool r = bd2_state.paused; bd2_unlock(); return r; }
bool bd2_mods_held(void) { bd2_lock(); bool r = bd2_state.paused || bd2_state.agreement_pending; bd2_unlock(); return r; }
bool bd2ml_agreement_pending(void) { bd2_lock(); bool r = bd2_state.agreement_pending; bd2_unlock(); return r; }
bool bd2ml_agreement_accept(void) {
    char v[16]; snprintf(v, sizeof v, "%d", BD2ML_AGREEMENT_VERSION);
    if (!bd2_db_set("agreement", v)) { LOGE(BOOT, "user agreement: accepted, but manager.db did not keep it; mods stay held (see the manager.db line of Status)"); return false; }
    bd2_lock(); bool was = bd2_state.agreement_pending; bd2_state.agreement_pending = false; bd2_unlock();
    if (was) { LOG(BOOT, "user agreement: accepted (version %d); mods load from now on", BD2ML_AGREEMENT_VERSION); bd2_mods_released(); }
    return true;
}
int bd2ml_set_paused(bool paused) {
    // 0.8.1: Pause Mods is a setting, not a session switch. manager.db keeps it until it is turned off, and the next
    // launch reads it before the first asset loads (bd2modloader_init), so a restart always shows the game's own art.
    if (!bd2_db_set("paused", paused ? "1" : NULL))
        LOGE(SPINE, "Pause Mods: manager.db did not keep the switch (%s); it lasts until the game restarts", bd2_db_error());
    bd2_lock(); bool was = bd2_state.paused; bd2_state.paused = paused; bd2_unlock();
    if (paused != was) LOG(SPINE, "%s", paused ? "mods paused until resumed, across launches (every replaced asset goes back to vanilla)" : "mods resumed (live assets are looked at again on their next frame)");
    if (was && !paused) bd2_mods_released();
    return paused ? bd2ml_restore(NULL) : 0;
}

// ---------------------------------------------------------------- restore (main-thread trampoline) ----
typedef struct { const char *name; int result; } restore_ctx;
static void restore_on_main(void *p) { restore_ctx *c = p; c->result = bd2_restore_records(c->name); }
int bd2ml_restore(const char *name) {
    restore_ctx c = { name, 0 };
    if (bd2_on_main_thread()) restore_on_main(&c);
    else dispatch_sync_f(dispatch_get_main_queue(), &c, restore_on_main);   // Unity objects: main thread only
    return c.result;
}

// ---------------------------------------------------------------- releasing retired object sets ----
static void release_on_main(void *p) {
    int *out = p;
    int retired = bd2_reg_retire_inactive();   // cached sets of disabled / shadowed entries
    if (retired) LOG(SPINE, "retired sets: %d inactive mod(s) retired", retired);
    *out = bd2_graveyard_drain();
}
int bd2ml_release_unused(void) {
    if (bd2_graveyard_count() == 0) {
        bd2_lock(); bool up = bd2_state.runtime_ready; bd2_unlock();
        if (!up) return 0;
    }
    int n = 0;
    if (bd2_on_main_thread()) release_on_main(&n);
    else dispatch_sync_f(dispatch_get_main_queue(), &n, release_on_main);   // Unity objects: main thread only
    return n;
}

// ---------------------------------------------------------------- UI-ready callback ----
static _Atomic(bd2ml_ui_ready_fn) g_ui_fn;
static atomic_bool g_ui_reached, g_ui_fired;
static void ui_fire_main(void *unused) {
    (void)unused;
    bd2ml_ui_ready_fn fn = atomic_load(&g_ui_fn);
    if (fn) fn();
}
static void ui_maybe_fire(void) {
    if (!atomic_load(&g_ui_reached) || !atomic_load(&g_ui_fn)) return;
    if (atomic_exchange(&g_ui_fired, true)) return;   // exactly once per process
    dispatch_async_f(dispatch_get_main_queue(), NULL, ui_fire_main);
}
void bd2ml_set_ui_ready_callback(bd2ml_ui_ready_fn fn) {
    atomic_store(&g_ui_fn, fn);
    ui_maybe_fire();   // late registration still gets its call
}
void bd2_ui_ready_reached(const char *why) {
    bd2_lock();
    if (!bd2_state.ui_reason[0]) snprintf(bd2_state.ui_reason, sizeof bd2_state.ui_reason, "%s", why ? why : "");
    bd2_unlock();
    if (atomic_exchange(&g_ui_reached, true)) return;
    // the normal path is reported by "boot: ready"; the others (disabled, API missing, resolve failed) say it here
    if (why && strncmp(why, "hooks installed", 15) != 0 && strncmp(why, "some hooks failed", 17) != 0) LOG(BOOT, "ui-ready: %s", why);
    ui_maybe_fire();
}

// ---------------------------------------------------------------- character head icons ----
// Thin wrappers: the Unity side (queue, Addressables load, readback) is bd2modloader.c "character icons".
static bool icon_token_ok(const char *s, size_t max, const char *extra) {
    if (!s || !*s) return false;
    size_t n = strlen(s); if (n > max) return false;
    for (size_t i = 0; i < n; i++) { unsigned char c = (unsigned char)s[i]; if (!isalnum(c) && !strchr(extra, c)) return false; }
    return true;
}
void bd2_icon_cache_path(const char *key, char *out, size_t cap) {   // <base>/cache/icons/<key>, ".png" appended when the key lacks it
    size_t n = strlen(key); bool png = n >= 4 && !strcasecmp(key + n - 4, ".png");
    snprintf(out, cap, "%s/%s%s", bd2_icon_cache_dir(), key, png ? "" : ".png");
}
bool bd2ml_icon_cached(const char *key, char *path, size_t cap) {
    if (path && cap) path[0] = 0;
    if (!icon_token_ok(key, 80, "_.-") || strstr(key, "..")) return false;
    char p[1300]; bd2_icon_cache_path(key, p, sizeof p);
    if (access(p, R_OK) != 0) return false;
    if (path && cap) snprintf(path, cap, "%s", p);
    return true;
}
int bd2ml_icon_request(const char *key) {
    if (!icon_token_ok(key, 80, "_.-") || strstr(key, "..")) return -1;
    if (bd2ml_icon_cached(key, NULL, 0)) return 1;
    return bd2_icon_request(key);
}
void bd2ml_icon_set_callback(bd2ml_icon_fn fn, void *ctx) { bd2_icon_set_callback(fn, ctx); }

// ---------------------------------------------------------------- live preview (API 18; playback API 19) ----
// Thin wrappers: the engine side (requests, canvas-tick work, published state) is bd2modloader.c "live preview".
int  bd2ml_preview_start(const char *rel, int width, int height) { return bd2_preview_start(rel, width, height); }
void bd2ml_preview_resize(int handle, int width, int height) { bd2_preview_resize(handle, width, height); }
void bd2ml_preview_view(int handle, float zoom, float center_x, float center_y) { bd2_preview_view(handle, zoom, center_x, center_y); }
void bd2ml_preview_stop(int handle) { bd2_preview_stop(handle); }
bool bd2ml_preview_status(int handle, bd2ml_preview_status_t *out) { return bd2_preview_status(handle, out); }
bool bd2ml_preview_texture(int handle, void **mtl_texture, int *width, int *height, unsigned *generation) { return bd2_preview_texture(handle, mtl_texture, width, height, generation); }
int  bd2ml_preview_pixels(int handle, void *rgba, size_t cap, int *width, int *height, unsigned *frame) { return bd2_preview_pixels(handle, rgba, cap, width, height, frame); }
int  bd2ml_preview_animations(int handle, bd2ml_preview_anim_t *out, int cap) { return bd2_preview_animations(handle, out, cap); }
void bd2ml_preview_animation(int handle, const char *name) { bd2_preview_animation(handle, name); }
void bd2ml_preview_pause(int handle, bool paused) { bd2_preview_pause(handle, paused); }
void bd2ml_preview_seek(int handle, float seconds) { bd2_preview_seek(handle, seconds); }
bool bd2ml_preview_time(int handle, float *time, float *duration, bool *paused) { return bd2_preview_time(handle, time, duration, paused); }

// ---------------------------------------------------------------- character data from the game ----
bd2ml_characters_t *bd2ml_characters_list(void) { return bd2_db_characters_load(); }
void bd2ml_characters_free(bd2ml_characters_t *p) { free(p); }
int bd2ml_characters_refresh(bool force) { return bd2_characters_refresh(force); }
void bd2ml_characters_set_callback(bd2ml_characters_fn fn, void *ctx) { bd2_characters_set_callback(fn, ctx); }

// ---------------------------------------------------------------- the game's character page (API 23) ----
bool bd2ml_char_page_costume(char *id, size_t cap) { return bd2_char_page_costume(id, cap); }
void bd2ml_char_page_set_callback(bd2ml_char_page_fn fn, void *ctx) { bd2_char_page_set_callback(fn, ctx); }

// ---- storage (API 25): the registry's mods handed to core/storage.c ----
// The mods as storage.c takes them. *list_out holds the strings and is freed by the caller. -1 when memory runs out.
static int storage_mods(bd2ml_mod_t **list_out, bd2_stor_mod_t **mods_out) {
    *list_out = NULL; *mods_out = NULL;
    int n = bd2ml_list_mods(NULL, 0); if (n <= 0) return 0;
    bd2ml_mod_t *list = calloc((size_t)n, sizeof *list); bd2_stor_mod_t *mods = calloc((size_t)n, sizeof *mods);
    if (!list || !mods) { free(list); free(mods); return -1; }
    int got = bd2ml_list_mods(list, n); if (got < n) n = got;   // the registry shrank in between
    for (int i = 0; i < n; i++) { mods[i].rel = list[i].rel; mods[i].folder = list[i].folder; mods[i].in_use = list[i].enabled && !list[i].conflict; }
    *list_out = list; *mods_out = mods;
    return n;
}
bd2ml_storage_t *bd2ml_storage_scan(void) {
    bd2ml_mod_t *list; bd2_stor_mod_t *mods; int n = storage_mods(&list, &mods);
    bd2ml_storage_t *s = n < 0 ? NULL : bd2_storage_scan(bd2ml_base_dir(), mods, n);
    free(list); free(mods);
    return s;
}
bool bd2ml_cache_prune_unused(bd2ml_cache_pruned_t *out) {
    bd2ml_cache_pruned_t r = {0}; if (out) *out = r;
    bd2ml_mod_t *list; bd2_stor_mod_t *mods; int n = storage_mods(&list, &mods);
    bool ok = n >= 0 && bd2_storage_prune_unused(bd2ml_base_dir(), mods, n, &r);
    free(list); free(mods);
    if (!ok) LOGW(TEX, "cache: nothing removed for the mods that are not in use (the mods folder or the list of baked pages cannot be read)");
    else if (r.pages || r.skels) LOG(TEX, "cache: removed %d baked page(s) and %d converted skeleton(s) of mods that are not in use, %.1f MiB", r.pages, r.skels, (double)r.bytes / 1048576.0);
    else LOG(TEX, "cache: the mods that are not in use have no cache files to remove");
    if (out) *out = r;
    return ok;
}
bool bd2ml_cache_drop_deleted(const char *const *rels, int n, bd2ml_cache_pruned_t *out) {
    bd2ml_cache_pruned_t r = {0}; if (out) *out = r;
    if (n <= 0 || !rels) return true;
    bool ok = bd2_storage_drop_deleted(bd2ml_base_dir(), rels, n, &r);
    if (!ok) LOGW(TEX, "cache: nothing removed for %d deleted mod(s) (the mods folder or the list of baked pages cannot be read)", n);
    else if (r.pages || r.skels) LOG(TEX, "cache: removed %d baked page(s) and %d converted skeleton(s) of %d deleted mod(s), %.1f MiB", r.pages, r.skels, n, (double)r.bytes / 1048576.0);
    if (out) *out = r;
    return ok;
}

void bd2ml_level_state(bd2ml_level_state_t *out) {
    if (!out) return;
    bd2_lock();
    *out = (bd2ml_level_state_t){
        .saved = bd2_state.level_saved, .running = bd2_state.level_running, .voice = bd2_state.level_voice,
        .highest = bd2_state.level_highest, .available = bd2_state.level_hooks, .pending = bd2_state.level_pending,
        .can_return = bd2_state.level_can_return, .voice_actor_names = bd2_state.actor_show,
    };
    bd2_unlock();
}
bool bd2ml_level_set(int level) {
    if (level < BD2ML_LEVEL_STORE || level > BD2ML_LEVEL_V3) return false;
    if (!bd2_level_to_db(level)) return false;
    bd2_level_reload();
    return true;
}
bool bd2ml_return_to_title(void) { return bd2_level_return(); }
bool bd2ml_voice_actor_names_set(bool show) {
    if (!bd2_db_set("voice_actor_names", show ? "1" : "0")) return false;
    bd2_level_reload();
    return true;
}

#ifdef BD2_EXT
#include "private/ext_api.inc"
#endif
