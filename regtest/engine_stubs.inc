// engine_stubs.inc -- the engine side (bd2modloader.c) as the host-side tests see it: no Unity, no IL2CPP, every
// accessor answers "nothing yet". Included by harness2.c and log_test.c after internal.h.
#include <stdlib.h>
#include <string.h>
static int retired_sets, retired_handles;
void bd2_objs_retire(bd2_objs_t *o) { if (o->n) { retired_sets++; retired_handles += o->n; } memset(o, 0, sizeof *o); }
int bd2_graveyard_count(void) { return 0; }
int bd2_graveyard_drain(void) { return 0; }
int bd2_restore_records(const char *n) { (void)n; return 0; }
int bd2_restore_orphans(void) { return 0; }
int bd2_record_count(void) { return 0; }
int bd2_icon_request(const char *key) { (void)key; return -1; }   // no engine in the harness
void bd2_icon_set_callback(bd2ml_icon_fn fn, void *ctx) { (void)fn; (void)ctx; }
int bd2_characters_refresh(bool force) { (void)force; return -1; }
void bd2_characters_set_callback(bd2ml_characters_fn fn, void *ctx) { (void)fn; (void)ctx; }
bool bd2_char_page_costume(char *id, size_t cap) { if (id && cap) id[0] = 0; return false; }
void bd2_char_page_set_callback(bd2ml_char_page_fn fn, void *ctx) { (void)fn; (void)ctx; }
double bd2_mem_footprint_mb(void) { return -1.0; }
double bd2_mem_peak_mb(void) { return 0.0; }
int bd2_mem_warnings(void) { return 0; }
int bd2_mem_synthetic(void) { return 0; }
int bd2_mem_trim_mb(void) { return 0; }
void bd2_mem_limit(double *a, double *b, double *c, double *d, bool *e) { double *p[] = { a, b, c, d }; for (int k = 0; k < 4; k++) if (p[k]) *p[k] = -1; if (e) *e = false; }
int bd2_mem_trim_now(void) { return 0; }
int bd2_mem_ram_half_mb(void) { return 0; }
void bd2_mem_device(double *a, double *b) { if (a) *a = -1; if (b) *b = -1; }
void bd2_mem_sensors(double *a, double *b, double *c, double *d, double *e, double *f, double *g, double *h, int *i) { double *p[] = { a, b, c, d, e, f, g, h }; for (int k = 0; k < 8; k++) if (p[k]) *p[k] = -1; if (i) *i = -1; }
void bd2_mem_census_request(void) {}
void bd2_tex_vanilla(int *pages, double *mb) { if (pages) *pages = 0; if (mb) *mb = 0; }
void bd2_tex_vanilla_freed(int *a, double *b, int *c, int *d) { if (a) *a = 0; if (b) *b = 0; if (c) *c = 0; if (d) *d = 0; }
int bd2_tex_astc(void) { return 0; }
void bd2_tex_bake(int *a, int *b, int *c, int *d, int *e, int *f) { int *p[] = { a, b, c, d, e, f }; for (int i = 0; i < 6; i++) if (p[i]) *p[i] = 0; }
void bd2_skel_bake(int *a, int *b, int *c, int *d, int *e, int *f) { int *p[] = { a, b, c, d, e, f }; for (int i = 0; i < 6; i++) if (p[i]) *p[i] = 0; }
void bd2_skel_loads(int *a, int *b) { if (a) *a = 0; if (b) *b = 0; }
static int stub_game_spine;   // a test sets it to see the compat marks
int bd2_game_spine(void) { return stub_game_spine; }
int bd2_mod_skel_version(const char *folder) {   // the test's convention: a file "spine41" or "spine42" in the folder says it
    char p[1400]; snprintf(p, sizeof p, "%s/spine41", folder); if (access(p, F_OK) == 0) return 401;
    snprintf(p, sizeof p, "%s/spine42", folder); return access(p, F_OK) == 0 ? 402 : 0;
}
int bd2_skel_compat_loads(void) { return 0; }
void bd2_level_reload(void) {
    bd2_state.level_saved = bd2_level_from_db();
    bd2_state.actor_show = bd2_actor_names_from_db();
}
bool bd2_level_return(void) { return false; }
#ifdef BD2_EXT
#include "private/regtest_stubs.inc"   // optional extension, not in this repository
#endif
int bd2_bake_progress(int *a, int *b, char *c, size_t d) { if (a) *a = 0; if (b) *b = 0; if (c && d) c[0] = 0; return 0; }
void bd2_tex_pages(int *a, int *b, int *c, int *d) { if (a) *a = 0; if (b) *b = 0; if (c) *c = 0; if (d) *d = 0; }
unsigned bd2_mem_census_count(void) { return 0; }
const char *bd2_game_language(void) { return ""; }
void bd2_tex_stats(double *mb, int *sets, int *budget_mb, int *auto_mb, long *evicted) { if (mb) *mb = 0; if (sets) *sets = 0; if (budget_mb) *budget_mb = 0; if (auto_mb) *auto_mb = 0; if (evicted) *evicted = 0; }
// stubs of the engine side's Status accessors (API 16)
bool bd2_bake_held(char *out, size_t cap) { if (out && cap) out[0] = 0; return false; }
void bd2_mem_trim_info(bool *o, int *base, char *basis, size_t cap) { if (o) *o = false; if (base) *base = 0; if (basis && cap) basis[0] = 0; }
void bd2_prev_session(char *out, size_t cap) { if (out && cap) out[0] = 0; }
int bd2_scene_stats(int *missing) { if (missing) *missing = 0; return 0; }
int bd2_special_seen(void) { return 0; }
int bd2_tex_refused(void) { return 0; }
void bd2_unity_version(char *out, size_t cap) { if (out && cap) out[0] = 0; }
// live preview (API 18): no engine in the harness -- a start is refused at once with "no engine", as in the preview host
static int stub_preview_last;
int bd2_preview_start(const char *rel, int width, int height) { (void)rel; (void)width; (void)height; return ++stub_preview_last; }
void bd2_preview_resize(int handle, int width, int height) { (void)handle; (void)width; (void)height; }
void bd2_preview_view(int handle, float zoom, float x, float y) { (void)handle; (void)zoom; (void)x; (void)y; }
void bd2_preview_stop(int handle) { (void)handle; }
bool bd2_preview_status(int handle, bd2ml_preview_status_t *out) {
    if (!out || handle <= 0 || handle > stub_preview_last) return false;
    memset(out, 0, sizeof *out); out->state = BD2ML_PREVIEW_FAILED; out->error = BD2ML_PREVIEW_ERR_NO_ENGINE;
    strncpy(out->reason, "no engine: the game's runtime is not in this process", sizeof out->reason - 1);
    return true;
}
bool bd2_preview_texture(int handle, void **tex, int *w, int *h, unsigned *gen) { (void)handle; if (tex) *tex = NULL; if (w) *w = 0; if (h) *h = 0; if (gen) *gen = 0; return false; }
int bd2_preview_pixels(int handle, void *rgba, size_t cap, int *w, int *h, unsigned *frame) { (void)handle; (void)rgba; (void)cap; (void)w; (void)h; (void)frame; return -1; }
// playback (API 19): nothing is ever live here -- no animations, no playhead; the requests are dropped
int bd2_preview_animations(int handle, bd2ml_preview_anim_t *out, int cap) { (void)handle; (void)out; (void)cap; return 0; }
void bd2_preview_animation(int handle, const char *name) { (void)handle; (void)name; }
void bd2_preview_pause(int handle, bool paused) { (void)handle; (void)paused; }
void bd2_preview_seek(int handle, float seconds) { (void)handle; (void)seconds; }
bool bd2_preview_time(int handle, float *t, float *d, bool *p) { (void)handle; if (t) *t = 0; if (d) *d = 0; if (p) *p = false; return false; }
void bd2_mods_released(void) {}   // main file: the agreement's re-check of live components (nothing here)
