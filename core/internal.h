// internal.h — shared between the core translation units (bd2modloader.c, registry.c, api.c). Not part of the
// public API (that is bd2ml.h). Every symbol here is hidden so nothing leaks into the dylib's export table: the
// IL2CPP API is looked up with dlsym(RTLD_DEFAULT, "il2cpp_*") and an exported symbol of ours must never shadow it.
#ifndef BD2ML_INTERNAL_H
#define BD2ML_INTERNAL_H
#include "bd2ml.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define BD2_HIDDEN __attribute__((visibility("hidden")))
#define BD2ML_LOADER_VERSION "0.10.0"

// ---------------------------------------------------------------- api.c: paths, log, lock, state ----
BD2_HIDDEN const char *bd2_disabled_path(void);     // <base>/disabled: the marker of the former Load Mods at Launch, deleted at launch (0.7.1)
BD2_HIDDEN const char *bd2_db_path(void);           // <base>/manager.db (the manager's state, SQLite)
BD2_HIDDEN const char *bd2_icon_cache_dir(void);    // <base>/cache/icons (created): the Characters tab's head icons as PNG
// The log (bd2modloader.log): one line per event,
//   `YYYY-MM-DD HH:MM:SS.mmm L [main] area:   message`   (columns: level 24, thread 26-31, area 33-40, message 41)
// L = I (an event the timeline needs) | W (the loader skipped something, could not do it or fell back, or the system
// warned: memory warning, system pressure; the game is unaffected) | E (a loader operation failed). The thread is
// [main] or [bg]. The area is one of a closed set (bd2_area_t); the message starts with its subject: a target name
// and its folder relative to mods/ in quotes, an entry point, a file, a setting, or an event word for dumps.
// Control characters inside a message are escaped (\n, \t, \xHH): one call is one line. LOG(AREA, fmt, ...) = info,
// LOGW / LOGE, LOGL(level, AREA, ...) for a level decided at run time. A call without an area does not compile.
typedef enum { BD2_A_BOOT, BD2_A_HOOK, BD2_A_MODS, BD2_A_LOAD, BD2_A_SPINE, BD2_A_SCENE, BD2_A_TEX, BD2_A_BAKE, BD2_A_MEM,
               BD2_A_COMPAT, BD2_A_CHARS, BD2_A_IMPORT, BD2_A_UI, BD2_A_EXT, BD2_A_COUNT } bd2_area_t;
BD2_HIDDEN void bd2_logf_at(int level, bd2_area_t area, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
#define LOG(a, ...)     bd2_logf_at(0, BD2_A_##a, __VA_ARGS__)
#define LOGW(a, ...)    bd2_logf_at(1, BD2_A_##a, __VA_ARGS__)
#define LOGE(a, ...)    bd2_logf_at(2, BD2_A_##a, __VA_ARGS__)
#define LOGL(l, a, ...) bd2_logf_at((l), BD2_A_##a, __VA_ARGS__)
// The log context: the area and subject of the work in progress on this thread (the mod being built, a scene job, an
// icon key). Lines written through LOGC take both from it ("<subject>: " + message); engine-call wrappers (invoke,
// new_object) and the .modfile reader use it, so their lines name the mod they happened for. LOG_CTX saves the
// current context and sets a new one for the rest of the scope; LOG_CTX_END restores it (before every return).
typedef struct { bd2_area_t area; const char *subject; } bd2_log_ctx_t;
BD2_HIDDEN extern _Thread_local bd2_log_ctx_t bd2_log_ctx;
#define LOG_CTX(a, subj) bd2_log_ctx_t log_ctx_saved_ = bd2_log_ctx; bd2_log_ctx = (bd2_log_ctx_t){ BD2_A_##a, (subj) }
#define LOG_CTX_END()    (bd2_log_ctx = log_ctx_saved_)
BD2_HIDDEN void bd2_logf_ctx(int level, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
#define LOGC(l, ...) bd2_logf_ctx((l), __VA_ARGS__)
BD2_HIDDEN const char *bd2_area_name(int area);
// What the writer counted this session (Status): lines per level, the first warning and the last error ("HH:MM:SS
// area: text", cut), lines suppressed by the per-call-site limit or the session valve, failed writes.
typedef struct { unsigned lines[3], suppressed, dropped_info, write_fail; char first_w[160], last_e[160]; } bd2_log_stats_t;
BD2_HIDDEN void bd2_log_stats(bd2_log_stats_t *out);
BD2_HIDDEN double bd2_uptime_s(void);               // seconds since the session header (the dylib's constructor)
BD2_HIDDEN void bd2_log_previous(char *last_line_ts, size_t cap, int *pid);   // before the header: the last line's time and the last header's pid of the previous session (pid 0 = none)
BD2_HIDDEN void bd2_utf8_trim(char *s);   // drops an incomplete UTF-8 sequence that a cut left at the end of s
BD2_HIDDEN void bd2_rel_of(const char *path, char *out, size_t cap);   // a path under Documents/mods/ as rel, else relative to Documents, else the path with $HOME as ~
BD2_HIDDEN void bd2_log_session_header(void);   // once at startup: loader, game, OS, device, pid
// Optional extension, not in this repository. Its seams are marked BD2_EXT.
#if __has_include("private/ext.h")
#define BD2_EXT 1
#endif
BD2_HIDDEN void bd2_log_rotate(long max_bytes);     // called once at startup

// The single registry lock (recursive). Guards the registry, the seen-asset list, the replacement records and
// bd2_state. Held only around data, never around Unity/il2cpp engine calls or dispatch_sync.
BD2_HIDDEN void bd2_lock(void);
BD2_HIDDEN void bd2_unlock(void);
BD2_HIDDEN bool bd2_on_main_thread(void);
BD2_HIDDEN const char *bd2_game_version(void);      // CFBundleShortVersionString (static)
BD2_HIDDEN const char *bd2_game_build(void);        // CFBundleVersion (static)

// Fire the UI-ready callback (once, on the main thread, asynchronously). Called when hook installation finished
// (successfully or not) or when the loader decided not to hook at all (API missing).
BD2_HIDDEN void bd2_ui_ready_reached(const char *why);
BD2_HIDDEN const char *bd2_hook_name(int id);   // api.c: the entry point of a bd2_hook_id, for log and Status lines

typedef enum { BD2_HOOK_SG, BD2_HOOK_SR, BD2_HOOK_SA, BD2_HOOK_SM, BD2_HOOK_CANVAS, BD2_HOOK_LOBBY, BD2_HOOK_AGEGATE, BD2_HOOK_IAP, BD2_HOOK_CHARPAGE,
               BD2_HOOK_LEVEL_ROW, BD2_HOOK_LEVEL_VOICE, BD2_HOOK_LEVEL_SCREEN,
#ifdef BD2_EXT
#include "private/ext_hooks.h"
#endif
               BD2_HOOK_COUNT } bd2_hook_id;
#define BD2_HOOK_LAST_PUBLIC BD2_HOOK_LEVEL_SCREEN   // the entries after it are the extension's
#define BD2_RC_NOT_TRIED (-100000)
#define BD2_RC_DATA (-100001)        // the method's vtable slot or MethodInfo entry was redirected (data mode)
#define BD2_RC_NOT_FOUND (-100002)   // attempted: the method (or its class) was not found
#define BD2_RC_NO_VTABLE (-100003)   // attempted: the vtable could not be located
#define BD2_RC_SLOT_MISMATCH (-100004)   // attempted: the vtable slot held another method
#define BD2_RC_NO_ENTRY (-100005)    // attempted: no vtable entry held the method
#define BD2_RC_LAYOUT (-100006)      // not attempted: the engine's records are not the ones this build reads
typedef struct {
    bool unity_seen;       // UnityFramework image loaded
    bool runtime_ready;    // the IL2CPP runtime is up and the classes resolved
    bool hooks_installed;  // every Spine entry point redirected
    bool scene_hooks;      // Canvas.SendWillRenderCanvases redirected: scene tweaks (textures/, modify, disable) active
    bool paused;           // Pause Mods: hooks do not replace anything (kept in manager.db across launches, 0.8.1)
    bool agreement_pending;   // the user agreement (API 20) is not accepted yet: hooks and tweaks hold as under Pause
    int hook_rc[BD2_HOOK_COUNT];        // BD2_RC_DATA when redirected, BD2_RC_NOT_TRIED if not attempted, else an error code
    int assets_replaced;   // distinct SkeletonDataAssets replaced this session
    char ui_reason[96];    // why the UI-ready callback fired
    bool resolve_failed;   // the required classes / methods / fields were not all found: mods off this session
    bool layout_failed;    // with resolve_failed: the engine's records are not the ones this build reads (another engine version)
    char resolve_miss[160];   // the first missing symbol ("class Spine.Unity.SkeletonGraphic", "method SkeletonGraphic.Initialize/1 (present: /2)")
    // Game Tweaks, read together by the settings page and diagnostics.
    bool level_hooks, level_pending, level_can_return;
    int level_saved, level_running, level_voice, level_actor, level_highest, level_reads, level_restated, level_alias;
    bool level_voice_sel, level_voice_rows, level_voice_set;
    int level_voice_lang, level_voice_chars, level_voice_chars_fall;
    int level_voice_named, level_voice_named_fall, level_voice_novel, level_voice_novel_fall;
    int level_voice_reads, level_voice_cleared, level_read_thread;
    bool level_dub, level_dub_off, level_dub_screen_hook, level_dub_screen, level_dub_held;
    int level_dub_lowered, level_dub_raised, level_voice_now;
    bool actor_show, actor_ok, actor_off, actor_held, level_names_variant;
    int actor_now, actor_cleared;
#ifdef BD2_EXT
#include "private/ext_state.h"
#endif
} bd2_state_t;
BD2_HIDDEN extern bd2_state_t bd2_state;   // guarded by bd2_lock()

// ---------------------------------------------------------------- state.c: SQLite state (manager.db) ----
BD2_HIDDEN bool bd2_db_available(void);
BD2_HIDDEN int  bd2_db_disabled(char ***out);                    // malloc'd list of switched-off rels; -1 when the DB is unusable
BD2_HIDDEN void bd2_db_free_list(char **v, int n);
BD2_HIDDEN bool bd2_db_replace_disabled(const char *const *rels, int n);   // one transaction
// The mods the last scan listed (0.9.0, table known_mods): the next scan tells a moved folder from a new one by them.
typedef struct { char *rel, *name; uint64_t sig; } bd2_known_t;
BD2_HIDDEN int  bd2_db_known(bd2_known_t **out);                 // malloc'd rows, sorted by rel (bytes); -1 when the DB is unusable
BD2_HIDDEN void bd2_db_known_free(bd2_known_t *v, int n);
BD2_HIDDEN bool bd2_db_replace_known(const bd2_known_t *rows, int n);      // one transaction; false (and no log) on a read-only DB
BD2_HIDDEN bool bd2_db_get(const char *key, char *out, size_t cap);        // settings; false when absent
BD2_HIDDEN bool bd2_db_set(const char *key, const char *value);            // NULL deletes
BD2_HIDDEN bool bd2_db_set_many(const char *const *keys, const char *const *values, int n);
BD2_HIDDEN bool bd2_db_meta_get(const char *key, char *out, size_t cap);
BD2_HIDDEN bool bd2_db_meta_set(const char *key, const char *value);
BD2_HIDDEN bool bd2_db_characters_replace(const bd2ml_costume_t *rows, int n, const bd2ml_dating_t *dating, int nd, const char *label, const char *source, const char *built, int language, int skipped);   // 0.6.14: one transaction
BD2_HIDDEN bd2ml_characters_t *bd2_db_characters_load(void);   // one malloc block (bd2ml_characters_free)
BD2_HIDDEN void bd2_db_health(char *out, size_t cap);    // Status: ok / read-only / unusable, the last failed write
BD2_HIDDEN const char *bd2_db_error(void);              // the last failure ("what: message (code)"), for log lines
// ---------------------------------------------------------------- registry.c ----
// A mod's path below mods/ (bd2ml_mod_t.rel, the key in manager.db) in bytes at most. The scan leaves out a folder
// whose path is longer: a cut path would name another folder.
#define BD2_REL_MAX 511
#define BD2_REL_MAX_TEXT "511"
_Static_assert(sizeof(((bd2ml_mod_t *)0)->rel) == BD2_REL_MAX + 1, "BD2_REL_MAX is the size of bd2ml_mod_t.rel");
// Unity objects built for one mod. `skel` (skeleton TextAsset) and `atlas` (SpineAtlasAsset) are what goes onto a
// SkeletonDataAsset; `h` holds a strong gchandle for EVERY object of the set (those two plus the atlas TextAsset and
// each page's Texture2D + Material), because the registry is malloc'd memory the GC does not scan. While a set is live
// its objects also carry HideFlags.DontUnloadUnusedAsset (when the runtime has Object.set_hideFlags), so neither the
// game's nor our Resources.UnloadUnusedAssets() can unload a cached set. A set that is no longer needed is retired to
// a graveyard (bd2_objs_retire) and only unloaded later, on the main thread (bd2ml_release_unused).
// ---------------------------------------------------------------- modfile.c: .modfile tweak rules ----
// A .modfile's rules, one per data entry of the file (an object = one entry, an array = several,
// matched by `type`). Components of a vector are optional ("x" only moves x). `tex` is filled by bd2modloader.c
// with the Texture2D built from textures/<asset> (rooted in the mod's object set).
typedef struct { bool hx, hy, hz; float x, y, z; } bd2_vec3_t;
typedef struct { bd2_vec3_t pos, rot, scale; bool has_pos, has_rot, has_scale; } bd2_rect_t;
typedef struct { char *name, *original, *asset, *type; bool rawimage; int index; bd2_rect_t rect; void *tex; } bd2_objrule_t;
typedef struct {
    int version; char type[48];                 // "loop" (default), "loop_2", "all", "special", "" (= "cutscene"), ...
    bool has_container, has_l2d; bd2_rect_t container, l2d;
    bd2_objrule_t *modify; int n_modify;        // RawImage texture swaps (+ optional index/position/rotation/scale)
    bd2_objrule_t *create; int n_create;        // parsed, not applied
    char **disable; int n_disable; char **destroy; int n_destroy;
    bool has_force, force_has_container; bd2_rect_t force_self, force_container;
    bd2_objrule_t *force_modify; int n_force_modify;   // keyed by object path (in ->original)
    bool has_defaultmix; float defaultmix;
    bool scene;                                 // any scene rule present (container/l2d/modify/create/disable/destroy/force)
} bd2_tweakdata_t;
typedef struct { bd2_tweakdata_t *d; int n; } bd2_tweaks_t;
BD2_HIDDEN bd2_tweaks_t *bd2_modfile_load(const char *path, const char *mname);   // NULL: unreadable/invalid (logged)
BD2_HIDDEN void bd2_tweaks_free(bd2_tweaks_t *t);
BD2_HIDDEN bool bd2_tweaks_scene(const bd2_tweaks_t *t);                           // any entry with scene rules
BD2_HIDDEN bool bd2_pose_is_later(const char *name, char (*have)[64], int n);      // numbered on from the highest of the same name in `have` (_face23_talk after _face19_talk)

// ---- level of expression, voice banks and credits ----
BD2_HIDDEN int  bd2_level_from_db(void);                                         // level.c: the `resource_level` settings row ("v2" | "v3"; no row = the game's own)
BD2_HIDDEN bool bd2_level_to_db(int level);
BD2_HIDDEN bool bd2_actor_names_from_db(void);
BD2_HIDDEN bool bd2_level_scan_catalog(const char *path, int *n2, int *n3);        // level.c: keys ending in "_v2.prefab" / "_v3.prefab"
// A voice bank the catalog has a bundle of (level.c): the common banks ("localvoice") and the Secret Event ones
// ("localvisualnovel"), per sound language ("" Korean, "jp"), names in lower case ("local_common_000201").
typedef struct { char dir[20], lang[4], name[40]; int64_t r18, store; } bd2_voice_bank_t;   // the sizes of the level's bundle and the store one, -1: no such bundle
#define BD2_VOICE_BANKS_MAX 640
BD2_HIDDEN bool bd2_voice_parse_id(const char *s, size_t n, bd2_voice_bank_t *b, bool *r18);   // one bundle address of the catalog
BD2_HIDDEN int  bd2_voice_scan_catalog(const char *path, bd2_voice_bank_t *out, int cap);      // -1: not read
BD2_HIDDEN bool bd2_voice_falls(const bd2_voice_bank_t *b);                                    // the level's bank is missing or mostly empty: the store bank is to be used
BD2_HIDDEN int  bd2_voice_version_now(int voice, bool held, bool screen);                      // what the manager's voice version is to hold: 0, 1, or -1 to leave it
BD2_HIDDEN int  bd2_actor_names_now(int hidden, bool held, bool show);                         // what the manager's "voice actor names hidden" flag is to hold: 0, 1, or -1 to leave it
BD2_HIDDEN const bd2_voice_bank_t *bd2_voice_find(const bd2_voice_bank_t *v, int n, const char *lang, const char *dir, const char *name);   // any case
BD2_HIDDEN int  bd2_voice_pattern(const char *orig, const bd2_voice_bank_t *v, int n, const char *lang, char *out, size_t cap);   // the selector's pattern; -1: the game's own stays
BD2_HIDDEN size_t bd2_voice_format(const bd2_voice_bank_t *v, int n, char *out, size_t cap);   // the list as text (manager.db)
BD2_HIDDEN int  bd2_voice_parse(const char *text, bd2_voice_bank_t *out, int cap);
BD2_HIDDEN void bd2_level_reload(void);                                          // level.inc; any thread: re-read the row
BD2_HIDDEN bool bd2_level_return(void);                                          // any thread: the game's own return to the title screen, at the next frame

#ifdef BD2_EXT
#include "private/ext_internal.h"
#endif
BD2_HIDDEN int  bd2_icon_request(const char *key);                            // bd2modloader.c: queue a portrait / head-icon load (bd2ml_icon_request)
BD2_HIDDEN void bd2_icon_cache_path(const char *key, char *out, size_t cap);   // api.c: <base>/cache/icons/<key> (".png" appended when missing)
BD2_HIDDEN void bd2_icon_set_callback(bd2ml_icon_fn fn, void *ctx);
BD2_HIDDEN int  bd2_characters_refresh(bool force);                           // bd2modloader.c: character data from the game (bd2ml_characters_refresh)
// bd2modloader.c "live preview" (API 18; playback API 19, bd2ml_preview_*): any thread; they queue work for the canvas tick and copy the
// published state (the stubs of the host-side tests answer "no engine").
BD2_HIDDEN int  bd2_preview_start(const char *rel, int width, int height);
BD2_HIDDEN void bd2_preview_resize(int handle, int width, int height);
BD2_HIDDEN void bd2_preview_view(int handle, float zoom, float center_x, float center_y);
BD2_HIDDEN void bd2_preview_stop(int handle);
BD2_HIDDEN bool bd2_preview_status(int handle, bd2ml_preview_status_t *out);
BD2_HIDDEN bool bd2_preview_texture(int handle, void **mtl_texture, int *width, int *height, unsigned *generation);
BD2_HIDDEN int  bd2_preview_pixels(int handle, void *rgba, size_t cap, int *width, int *height, unsigned *frame);
BD2_HIDDEN int  bd2_preview_animations(int handle, bd2ml_preview_anim_t *out, int cap);
BD2_HIDDEN void bd2_preview_animation(int handle, const char *name);
BD2_HIDDEN void bd2_preview_pause(int handle, bool paused);
BD2_HIDDEN void bd2_preview_seek(int handle, float seconds);
BD2_HIDDEN bool bd2_preview_time(int handle, float *time, float *duration, bool *paused);
BD2_HIDDEN double bd2_mem_footprint_mb(void);                                 // bd2modloader.c: phys_footprint now (-1 unknown), session peak, iOS memory warnings
BD2_HIDDEN double bd2_mem_peak_mb(void);
BD2_HIDDEN int    bd2_mem_warnings(void);
BD2_HIDDEN int bd2_mem_synthetic(void);   // 0.6.10: synthetic low-memory warnings sent to the game so far
BD2_HIDDEN int bd2_mem_trim_mb(void);     // 0 = off
BD2_HIDDEN void bd2_mem_trim_info(bool *overridden, int *base_mb, char *basis, size_t cap);   // trim_mb set by the user? what the automatic level is 82 % of, and what that is
// The headroom every memory figure on phones leaves the game for its own bursts (the automatic budget, the room test
// of the bake, the live preview and the orphaned sets, the bake's decode allowance). There is no reserve for the mods.
#define TEX_AUTO_RESERVE_MB 256
BD2_HIDDEN void bd2_mem_limit(double *limit, double *ceiling, double *ios, double *headroom, bool *lowered);   // API 21: the memory limit in force, the fixed one it grows back to (phones; -1 on PlayCover)
BD2_HIDDEN int bd2_mem_trim_now(void);   // the housekeeping level in force (lower than trim_mb's while the memory limit is lowered)
BD2_HIDDEN int bd2_mem_ram_half_mb(void);   // half of the device's memory at its nominal size
BD2_HIDDEN void   bd2_mem_device(double *free_mb, double *inactive_mb);          // host_statistics64 free / inactive pages (-1 unknown)
BD2_HIDDEN void   bd2_mem_sensors(double *avail, double *u_alloc, double *u_reserved, double *gfx, double *mono_used, double *mono_heap, double *metal, double *malloc_mb, int *entitled);   // any thread (Unity figures: last main-thread sample)
BD2_HIDDEN void   bd2_mem_census_request(void);                               // next tick: memory_census.txt
BD2_HIDDEN unsigned bd2_mem_census_count(void);                              // censuses completed (the export waits for one)
BD2_HIDDEN const char *bd2_game_language(void);                              // "en"|"kr"|"jp"|"cn"|"tw" or "" (bd2modloader.c, characters)
BD2_HIDDEN void bd2_characters_set_callback(bd2ml_characters_fn fn, void *ctx);
BD2_HIDDEN bool bd2_char_page_costume(char *id, size_t cap);                 // bd2modloader.c: the game's character page (API 23)
BD2_HIDDEN void bd2_char_page_set_callback(bd2ml_char_page_fn fn, void *ctx);

#define BD2_OBJS_MAX 72   // skeleton + atlas TextAsset + SpineAtlasAsset + 32 pages x (Texture2D, Material) = 67
// `tw` (the parsed .modfile, with the rule textures also rooted in `h`) travels with the set and is freed with it.
typedef struct { void *skel, *atlas; int n; uint32_t h[BD2_OBJS_MAX]; bd2_tweaks_t *tw; size_t bytes; uint64_t last_used; } bd2_objs_t;   // bytes: textures + text assets (texture policy); last_used: monotonic ms
#define BD2_OBJS_ANY(o) ((o)->n > 0 || (o)->tw != NULL)

// Snapshot of the active (winning) registry entry for a target name, copied out under the lock.
typedef struct {
    uint64_t id;
    char name[128];
    char folder[1024];
    char rel[512];
    bool loaded, failed, loading;
    bool has_default_mix; float default_mix;
    bool spine, special;   // see bd2ml_mod_t
    bd2_objs_t objs;
} bd2_active_t;
BD2_HIDDEN bool bd2_reg_find_active(const char *name, bd2_active_t *out);
// The entry registered for `rel` (the core's own spelling), in any state; *active: it is the one in use for its target.
BD2_HIDDEN bool bd2_reg_find_rel(const char *rel, bd2_active_t *out, bool *active);
// Marks entry `id` as loading. False if it vanished, is already loading (re-entrancy), loaded or failed.
BD2_HIDDEN bool bd2_reg_begin_load(uint64_t id);
// Finishes a load started by bd2_reg_begin_load. ok=false marks the entry failed. Returns false when the entry
// vanished or stopped being active meanwhile (the caller then releases `objs`).
BD2_HIDDEN bool bd2_reg_finish_load(uint64_t id, bool ok, const bd2_objs_t *objs, const char *why);   // why: the failure reason (Status)
BD2_HIDDEN bool bd2_reg_name_active(const char *name);
// Retires the cached object sets of entries that are not active (disabled or shadowed). Returns how many.
BD2_HIDDEN int  bd2_reg_retire_inactive(void);
// Texture memory policy (0.6.4, bd2modloader.c): cached sets are evicted by liveness and budget.
typedef struct { uint64_t id; char name[128]; size_t bytes; uint64_t last_used; } bd2_lru_t;
BD2_HIDDEN void bd2_reg_touch(uint64_t id, uint64_t now_ms);         // the entry's cached objects were used now
BD2_HIDDEN bool bd2_reg_unload(uint64_t id, bd2_objs_t *out);        // takes a loaded entry's objects out (it stays active, !loaded: the next hook rebuilds)
BD2_HIDDEN void bd2_reg_resident(size_t *bytes, int *sets);          // what the cached sets of all entries hold
BD2_HIDDEN int  bd2_reg_loaded_list(bd2_lru_t *out, int cap);        // every loaded entry
BD2_HIDDEN void bd2_tex_stats(double *mb, int *sets, int *budget_mb, int *budget_auto_mb, long *evicted);   // bd2modloader.c: for bd2ml_health / status
BD2_HIDDEN void bd2_tex_vanilla(int *pages, double *mb);                 // the game's own pages found under replaced assets (cumulative)
BD2_HIDDEN void bd2_tex_vanilla_freed(int *pages, double *mb, int *reloaded, int *missing);   // of those, unloaded after the swap / loaded again on restore
BD2_HIDDEN void bd2_tex_bake(int *state, int *total, int *done, int *skipped, int *failed, int *deferred);   // the ahead-of-time bake (state 0 idle, 1 running, 2 finished)
BD2_HIDDEN void bd2_skel_bake(int *total, int *done, int *skipped, int *unsupported, int *failed, int *deferred);   // 0.6.12: the skeleton phase of the last pass
BD2_HIDDEN int  bd2_game_spine(void);                                   // 0.8.1: the Spine the game runs (401, 402, ...), 0 until the classes resolved
BD2_HIDDEN int  bd2_mod_skel_version(const char *folder);               // 0.8.1: the Spine version the folder's skeleton file names (its JSON, else its .skel), 0 none
BD2_HIDDEN int  bd2_skel_compat_loads(void);                            // 0.8.1: skeleton loads this session that were converted from an older Spine
BD2_HIDDEN void bd2_skel_loads(int *binary, int *json);                 // skeleton loads this session: from the bake's binary / from the JSON
BD2_HIDDEN int  bd2_bake_progress(int *done, int *total, char *what, size_t cap);   // API 12: the whole pass (pages + skeletons); 1 while running
BD2_HIDDEN int  bd2_tex_astc(void);                                     // the ASTC block size in use (4 | 8), 0 when the device cannot or the engine's ETC2 is used
BD2_HIDDEN void bd2_tex_pages(int *from_cache, int *compressed, int *uncompressed, int *padded);   // page counters this session
BD2_HIDDEN int  bd2_reg_active_count(void);
typedef struct { char name[128]; char folder[1024]; } bd2_reg_brief_t;
BD2_HIDDEN uint64_t bd2_reg_generation(void);                        // bumped by every rescan
BD2_HIDDEN int  bd2_reg_active_list(bd2_reg_brief_t *out, int cap);  // name + folder of the active entries
BD2_HIDDEN int  bd2_reg_listed_count(void);
// fp: fingerprint of the active entries. compat (0.8.1): listed mods whose skeleton is older than the game's Spine, and
// how many of them are active.
typedef struct { int active, listed, off, failed, special; uint32_t fp; int compat, compat_active; } bd2_reg_summary_t;
BD2_HIDDEN void bd2_reg_summary(bd2_reg_summary_t *out);
BD2_HIDDEN int  bd2_reg_failed_text(char *out, size_t cap, int max);   // Status lines of the mods whose load failed; returns how many
BD2_HIDDEN void bd2_reg_folders_for(const char *name, int *total, int *enabled);   // registered folders for a target
BD2_HIDDEN bool bd2_seen_note(const char *name);   // true when the name was not seen before
BD2_HIDDEN int  bd2_seen_count(void);

// ---------------------------------------------------------------- bd2modloader.c (IL2CPP side) ----
BD2_HIDDEN void bd2_objs_retire(bd2_objs_t *o);        // any thread: moves the set to the graveyard and clears *o
BD2_HIDDEN int  bd2_graveyard_count(void);             // [any thread]
BD2_HIDDEN int  bd2_graveyard_drain(void);             // main thread: unprotect + free retired sets, UnloadUnusedAssets
BD2_HIDDEN int  bd2_restore_records(const char *name); // main thread; name NULL/"" = all. Returns assets restored
BD2_HIDDEN bool bd2_mods_held(void);       // api.c: paused or the user agreement pending (one lock)
BD2_HIDDEN void bd2_mods_released(void);   // bd2modloader.c [any thread]: mods changed outside a rescan (resume, the user agreement): live SkeletonGraphics look at their asset again
// main thread; restores every record whose owner is no longer the active entry for its name, or no longer has exactly
// the objects that sit on the asset (removed, disabled, shadowed, renamed, reloaded). Also drops dead records.
BD2_HIDDEN int  bd2_restore_orphans(void);
BD2_HIDDEN int  bd2_record_count(void);
BD2_HIDDEN void bd2_unity_version(char *out, size_t cap);   // "" until the first canvas tick read it
BD2_HIDDEN int  bd2_special_seen(void);                     // "special" (prefab) mods recognised this session
BD2_HIDDEN int  bd2_tex_refused(void);                      // mod pages the engine refused this session
BD2_HIDDEN bool bd2_bake_held(char *out, size_t cap);       // a due bake pass held back by the footprint gate: since when, why
BD2_HIDDEN int  bd2_scene_stats(int *missing);
BD2_HIDDEN void bd2_prev_session(char *out, size_t cap);    // how the previous session ended ("" on a first launch)              // scene-rule jobs applied this session (and objects not found)

#endif
