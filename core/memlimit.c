// core/memlimit.c — the adaptive memory limit on iPhone / iPad (API 21). Plain
// arithmetic, no system calls: bd2modloader.c passes in the system's memory-pressure level, iOS's memory warnings, the
// footprint, the time and whether the app is in the foreground, and reads back the limit the loader plans against.
//
// The fixed limit (the lower of what iOS allows the process and half of the device's memory) is the ceiling. A system pressure WARN, or a memory warning from iOS, lowers the limit to 90 % of the footprint at that
// moment, and a CRITICAL to 70 %: always the lower of that and the limit in force, so a warning never raises it and
// repeated warnings at the same footprint do not compound. It never goes below 2 GiB (the game itself takes 2-something
// GB, so a lower limit only starves the mods; a ceiling at or under 2 GiB, a device with 4 GB of memory or less, is
// never cut). The system reports a pressure
// level (it sends one event per change, none while the level stays), so the limit grows back only once the level has
// been normal for 2 minutes of foreground time since the last pressure, warning or return to the foreground (the
// phone's load changes while the game is suspended), and then linearly, 128 MiB a minute, until it reaches the
// ceiling.
//
// One spike, one cut: an iOS memory warning and a pressure WARN are the same spike seen twice (they come together,
// within a couple of seconds, in either order), so a warning-level signal within
// 5 s of the spike's first signal does not cut again; it still restarts the cooldown. A CRITICAL always cuts. Without
// this, the second signal cut again by whatever the game had freed in between. That window is the only other state:
// no counts, and a kill is not a signal (it cannot be told from a crash).
#include "memlimit.h"
#include <string.h>

void bd2_mlim_init(bd2_mlim_t *m, uint64_t now_ms) {
    memset(m, 0, sizeof *m);
    m->last_ms = now_ms;
    m->fg = true;
}

double bd2_mlim_limit(const bd2_mlim_t *m, double ceiling) {
    return m->cut_mb > 0 && m->cut_mb < ceiling ? m->cut_mb : ceiling;
}

static int cut(bd2_mlim_t *m, double share, double fp, double ceiling) {
    m->calm_ms = 0;
    m->growing = false;
    if (fp <= 0 || ceiling <= 0) return BD2_ML_NONE;
    double target = share * fp;
    if (target < BD2_ML_FLOOR_MB) target = BD2_ML_FLOOR_MB;
    if (target >= bd2_mlim_limit(m, ceiling)) return BD2_ML_NONE;
    m->cut_mb = target;
    return BD2_ML_CUT;
}

// A pressure WARN / CRITICAL or an iOS memory warning: the cooldown restarts; the first signal of a spike cuts, later
// warning-level ones within BD2_ML_SPIKE_MS do not (a CRITICAL always does).
static int signal_at(bd2_mlim_t *m, bool critical, double fp, double ceiling, uint64_t now_ms) {
    bool same = m->spike && now_ms >= m->spike_ms && now_ms - m->spike_ms < BD2_ML_SPIKE_MS;
    if (!same) { m->spike = true; m->spike_ms = now_ms; }
    if (same && !critical) { m->calm_ms = 0; m->growing = false; return BD2_ML_SAME; }
    return cut(m, critical ? BD2_ML_CRIT_SHARE : BD2_ML_WARN_SHARE, fp, ceiling);
}

int bd2_mlim_level(bd2_mlim_t *m, int level, double fp, double ceiling, uint64_t now_ms) {
    m->level = level < 0 ? 0 : level > 2 ? 2 : level;
    if (m->level == 0) { m->calm_ms = 0; return BD2_ML_NONE; }   // the cooldown starts now
    return signal_at(m, m->level == 2, fp, ceiling, now_ms);
}

int bd2_mlim_warning(bd2_mlim_t *m, double fp, double ceiling, uint64_t now_ms) {
    return signal_at(m, false, fp, ceiling, now_ms);
}

int bd2_mlim_tick(bd2_mlim_t *m, double ceiling, bool foreground, uint64_t now_ms) {
    uint64_t dt = now_ms > m->last_ms ? now_ms - m->last_ms : 0;
    m->last_ms = now_ms;
    if (dt > BD2_ML_MAX_STEP_MS) dt = BD2_ML_MAX_STEP_MS;
    if (foreground && !m->fg) { m->calm_ms = 0; m->growing = false; }   // back from the background: the cooldown starts again
    m->fg = foreground;
    if (m->cut_mb <= 0) return BD2_ML_NONE;
    if (m->cut_mb >= ceiling) { m->cut_mb = 0; m->growing = false; return BD2_ML_RESTORED; }   // the ceiling came down to it
    if (!foreground || m->level != 0) return BD2_ML_NONE;
    m->calm_ms += dt;
    if (m->calm_ms < BD2_ML_COOLDOWN_MS) return BD2_ML_NONE;
    int ev = BD2_ML_NONE;
    if (!m->growing) { m->growing = true; ev = BD2_ML_GROWING; }
    m->cut_mb += BD2_ML_GROW_MB_PER_MIN * (double)dt / 60000.0;
    if (m->cut_mb >= ceiling) { m->cut_mb = 0; m->growing = false; return BD2_ML_RESTORED; }
    return ev;
}
