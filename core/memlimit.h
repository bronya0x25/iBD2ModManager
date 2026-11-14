// core/memlimit.h — the adaptive memory limit on iPhone / iPad (API 21). The rule lives in memlimit.c; bd2modloader.c
// feeds it and regtest/memlimit_test.c checks it on the host.
#ifndef BD2_MEMLIMIT_H
#define BD2_MEMLIMIT_H
#include <stdbool.h>
#include <stdint.h>

#define BD2_ML_WARN_SHARE 0.90          // a system pressure WARN, or a memory warning from iOS: limit to 90 % of the footprint
#define BD2_ML_CRIT_SHARE 0.70          // a system pressure CRITICAL: 70 %
#define BD2_ML_FLOOR_MB 2048.0          // never lower: the game itself takes 2-something GB
#define BD2_ML_COOLDOWN_MS 120000u      // foreground time at normal pressure before the limit grows back
#define BD2_ML_GROW_MB_PER_MIN 128.0    // then this much a minute, up to the fixed limit
#define BD2_ML_MAX_STEP_MS 5000u        // one tick never counts for more (a stalled or suspended main thread)
#define BD2_ML_SPIKE_MS 5000u           // warning-level signals this close to a spike's first one are that spike again: no new cut

typedef struct {
    double cut_mb;      // the lowered limit; 0 = not lowered (the fixed limit applies)
    int level;          // the system's memory-pressure level now: 0 normal, 1 warn, 2 critical
    uint64_t calm_ms;   // foreground time at level 0 since the last pressure, warning or return to the foreground
    uint64_t last_ms;   // the previous tick
    bool fg;            // the app was in the foreground at the previous tick
    bool growing;       // the cooldown is over and the limit is growing back
    bool spike;         // a signal (pressure WARN / CRITICAL, iOS memory warning) has been seen ...
    uint64_t spike_ms;  // ... and this is when the current spike's first one came
} bd2_mlim_t;

// BD2_ML_SAME: a warning-level signal of the spike already answered (within BD2_ML_SPIKE_MS of its first signal): no cut.
enum { BD2_ML_NONE = 0, BD2_ML_CUT = 1, BD2_ML_GROWING = 2, BD2_ML_RESTORED = 3, BD2_ML_SAME = 4 };

#define BD2_ML_HIDDEN __attribute__((visibility("hidden")))
BD2_ML_HIDDEN void bd2_mlim_init(bd2_mlim_t *m, uint64_t now_ms);
// The limit in force under `ceiling` (the fixed limit: the lower of what iOS allows and half of the device's memory).
BD2_ML_HIDDEN double bd2_mlim_limit(const bd2_mlim_t *m, double ceiling);
// The system's pressure level changed (0 normal, 1 warn, 2 critical) at footprint `fp`, time `now_ms`: BD2_ML_CUT when
// it lowered the limit, BD2_ML_SAME for a WARN in a spike already answered.
BD2_ML_HIDDEN int bd2_mlim_level(bd2_mlim_t *m, int level, double fp, double ceiling, uint64_t now_ms);
// A memory warning from iOS at footprint `fp`: cut as a WARN (the pressure level is not changed).
BD2_ML_HIDDEN int bd2_mlim_warning(bd2_mlim_t *m, double fp, double ceiling, uint64_t now_ms);
// About once a second: counts the calm time and grows the limit back. BD2_ML_GROWING when growth starts,
// BD2_ML_RESTORED when the limit is back at the ceiling.
BD2_ML_HIDDEN int bd2_mlim_tick(bd2_mlim_t *m, double ceiling, bool foreground, uint64_t now_ms);
#endif
