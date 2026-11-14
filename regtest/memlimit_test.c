// memlimit_test.c — the adaptive memory limit (core/memlimit.c) on the host: the tiered cuts, the floor, no compounding,
// one cut per spike, the cooldown from the return to normal, foreground-only calm time, linear growth back to the ceiling.
#include "memlimit.h"
#include <math.h>
#include <stdio.h>

static int fails;
#define CHECK(c, what) do { if (c) printf("ok   %s\n", what); else { printf("FAIL %s (line %d)\n", what, __LINE__); fails++; } } while (0)
static bool near(double a, double b) { return fabs(a - b) < 0.01; }
// ticks once a second for `secs` seconds
static int run(bd2_mlim_t *m, double ceil, bool fg, uint64_t *t, int secs) {
    int last = BD2_ML_NONE;
    for (int i = 0; i < secs; i++) { *t += 1000; int e = bd2_mlim_tick(m, ceil, fg, *t); if (e) last = e; }
    return last;
}

int main(void) {
    const double C = 4096;
    bd2_mlim_t m; uint64_t t = 1000000; bd2_mlim_init(&m, t);
    CHECK(near(bd2_mlim_limit(&m, C), C), "starts at the fixed limit");

    CHECK(bd2_mlim_level(&m, 1, 3600, C, t) == BD2_ML_CUT && near(bd2_mlim_limit(&m, C), 3240), "WARN at 3600 MiB: 90 % = 3240");
    t += 10000;
    CHECK(bd2_mlim_level(&m, 1, 3600, C, t) == BD2_ML_NONE && near(bd2_mlim_limit(&m, C), 3240), "the same WARN again (a later spike) does not compound");
    t += 10000;
    CHECK(bd2_mlim_level(&m, 2, 3500, C, t) == BD2_ML_CUT && near(bd2_mlim_limit(&m, C), 2450), "CRITICAL at 3500 MiB: 70 % = 2450");
    t += 10000;
    CHECK(bd2_mlim_level(&m, 1, 3000, C, t) == BD2_ML_NONE && near(bd2_mlim_limit(&m, C), 2450), "a WARN never raises the limit");
    t += 10000;
    CHECK(bd2_mlim_warning(&m, 2600, C, t) == BD2_ML_CUT && near(bd2_mlim_limit(&m, C), 2340), "an iOS memory warning cuts as a WARN");

    CHECK(run(&m, C, true, &t, 600) == BD2_ML_NONE && near(bd2_mlim_limit(&m, C), 2340), "no growth while the level stays at WARN");
    bd2_mlim_level(&m, 0, 2200, C, t);
    CHECK(run(&m, C, true, &t, 119) == BD2_ML_NONE && near(bd2_mlim_limit(&m, C), 2340), "cooldown: nothing for 119 s after normal");
    CHECK(run(&m, C, true, &t, 1) == BD2_ML_GROWING, "growth starts after 2 minutes at normal");
    run(&m, C, true, &t, 60);
    double l = bd2_mlim_limit(&m, C);
    CHECK(l > 2340 + 127 && l < 2340 + 132, "128 MiB a minute");

    double before = bd2_mlim_limit(&m, C);
    run(&m, C, false, &t, 600);
    CHECK(near(bd2_mlim_limit(&m, C), before), "no growth in the background");
    CHECK(run(&m, C, true, &t, 60) == BD2_ML_NONE && near(bd2_mlim_limit(&m, C), before), "back in the foreground: the cooldown starts again");
    run(&m, C, true, &t, 61);   // the cooldown is over again: growing
    double g0 = bd2_mlim_limit(&m, C);
    CHECK(m.growing && g0 > before, "growing again after 2 minutes back in the foreground");
    t += 3600 * 1000; bd2_mlim_tick(&m, C, true, t);
    double g1 = bd2_mlim_limit(&m, C) - g0;
    CHECK(g1 > 10.0 && g1 < 11.0, "a one-hour gap between ticks counts for at most 5 s (10.7 MiB)");

    bd2_mlim_warning(&m, 2600, C, t);
    CHECK(run(&m, C, true, &t, 100) == BD2_ML_NONE, "an iOS warning restarts the cooldown");
    CHECK(run(&m, C, true, &t, 60 * 20) == BD2_ML_RESTORED && near(bd2_mlim_limit(&m, C), C) && m.cut_mb == 0, "grows back to the fixed limit, then stops");

    bd2_mlim_level(&m, 2, 2400, C, t);
    CHECK(near(bd2_mlim_limit(&m, C), 2048), "never below 2 GiB (70 % of 2400 would be 1680)");
    bd2_mlim_level(&m, 0, 1200, C, t);
    CHECK(bd2_mlim_tick(&m, 900, true, t + 1000) == BD2_ML_RESTORED && near(bd2_mlim_limit(&m, 900), 900), "a ceiling lowered below the cut ends the cut");
    bd2_mlim_init(&m, t);
    CHECK(bd2_mlim_level(&m, 1, 0, C, t) == BD2_ML_NONE && near(bd2_mlim_limit(&m, C), C), "no footprint: no cut");
    bd2_mlim_init(&m, t);
    CHECK(bd2_mlim_level(&m, 2, 1900, 2048, t) == BD2_ML_NONE && near(bd2_mlim_limit(&m, 2048), 2048), "a ceiling at the floor is never cut");

    // one spike, one cut: an iOS warning, then a pressure WARN 31 ms later
    t += 60000; bd2_mlim_init(&m, t);
    CHECK(bd2_mlim_warning(&m, 3143, C, t) == BD2_ML_CUT && near(bd2_mlim_limit(&m, C), 2828.7), "iOS warning at 3143 MiB: 90 % = 2828.7");
    CHECK(bd2_mlim_level(&m, 1, 3110, C, t + 31) == BD2_ML_SAME && near(bd2_mlim_limit(&m, C), 2828.7), "the pressure WARN 31 ms later is the same spike: no second cut (it would be 2799)");
    CHECK(bd2_mlim_warning(&m, 3000, C, t + 4999) == BD2_ML_SAME && near(bd2_mlim_limit(&m, C), 2828.7), "still the same spike 4999 ms after its first signal");
    CHECK(bd2_mlim_level(&m, 2, 3000, C, t + 2000) == BD2_ML_CUT && near(bd2_mlim_limit(&m, C), 2100), "a CRITICAL in the same spike still cuts: 70 % of 3000");
    t += 60000; bd2_mlim_init(&m, t);
    bd2_mlim_level(&m, 1, 3232, C, t);   // pressure first this time, 90 % = 2908.8
    CHECK(bd2_mlim_warning(&m, 2600, C, t + 71) == BD2_ML_SAME && near(bd2_mlim_limit(&m, C), 2908.8), "either order: the iOS warning after the pressure WARN does not cut");
    CHECK(bd2_mlim_warning(&m, 3110, C, t + 5000) == BD2_ML_CUT && near(bd2_mlim_limit(&m, C), 2799), "5 s after the spike's first signal it is a new spike: 90 % of 3110 = 2799");

    if (fails) { printf("memlimit_test: %d FAILED\n", fails); return 1; }
    printf("memlimit_test: ALL OK\n");
    return 0;
}
