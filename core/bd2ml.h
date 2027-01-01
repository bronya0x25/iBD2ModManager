// bd2ml.h — public C API of the iBD2ModManager core (libbd2modloader), consumed by the Swift manager UI.
// All functions are safe to call from the Unity main thread; the ones marked [any thread] may be called from
// any thread. Strings returned as `char *` are heap-allocated with malloc and must be released with bd2ml_free().
#ifndef BD2ML_H
#define BD2ML_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define BD2ML_API_VERSION 26

// ---- paths (all inside the game's sandbox container; created on first use) -------------------------------
// <HOME>/Documents                        base folder (0.5.1: the app's Documents folder itself, no sub-folder)
//   mods/<Any Name>/<name>.modfile ...     the one mods folder (BrownDustX-compatible layout; since 0.9.0 a mod may
//                                          lie any number of folders deep): every mod in it is on unless switched
//                                          off in manager.db
//   manager.db                             the manager's state (SQLite): switched-off mods, preferences
//   bd2modloader.log                       log
//   disabled                               marker file: loader does nothing when present
const char *bd2ml_base_dir(void);      // [any thread] static string
const char *bd2ml_mods_dir(void);      // [any thread] static string
const char *bd2ml_log_path(void);      // [any thread] static string
const char *bd2ml_build_id(void);     // [any thread] the Mach-O UUID of this dylib (survives re-signing); "unknown" if unreadable

// ---- status ----------------------------------------------------------------------------------------------
typedef struct {
    int api_version;
    bool runtime_ready;      // the IL2CPP runtime is up and the classes resolved
    bool hooks_installed;    // all Spine hooks installed
    int mods_registered;     // active mods (enabled and not shadowed), one per target name
    int assets_replaced;     // distinct SkeletonDataAssets replaced so far this session
    const char *game_version;   // CFBundleShortVersionString, static
    const char *loader_version; // static
    int game_spine;          // API 24: the Spine the game runs, as major * 100 + minor (401 = 4.1, 402 = 4.2); 0 until
                             // runtime_ready
} bd2ml_status_t;
void bd2ml_get_status(bd2ml_status_t *out);   // [any thread]

// ---- mod registry ------------------------------------------------------------------------------------------
typedef struct {
    char name[128];        // target name = lower-cased modfile stem, e.g. "char000101", "cutscene_char000101"
    char folder[1024];     // absolute folder
    char rel[512];         // path relative to mods/ (the key used in manager.db); the scan leaves out a folder
                           // whose path does not fit
    bool enabled;          // not listed in manager.db's "disabled"
    bool loaded;           // Unity objects exist. They are also kept (cached) while an entry is only disabled or
                           // shadowed, so check enabled && !conflict for "in use"; bd2ml_release_unused drops them
    bool failed;           // last load failed (see log)
    bool conflict;         // another registered mod has the same target name (first wins)
    // core 0.4 (additive): what kind of mod the folder holds
    bool spine;            // has .skel/.json/.atlas files: replaces the Spine asset named `name`
    bool special;          // .modfile type "special" (or name containing "_atlas_"): keyed by a scene prefab name
                           // (SpecialIllustNN, dating illusts); applies textures/ + modify rules, no Spine files needed
    // core 0.5.5 (additive): change signature of the mod folder — names, sizes and modification times of every
    // regular file below it (dot entries skipped, depth <= 4), from the stat walk the rescan does anyway. Equal
    // signatures mean "nothing changed since"; the manager uses it to know when a content hash must be recomputed.
    unsigned long long sig;
    // API 24 (additive): the Spine version the mod's skeleton file names, as major * 100 + minor (401 = 4.1), 0 when the
    // mod has no skeleton or the file names none. `compat` says that it is older than the Spine the game runs: the mod
    // was made for an earlier version of the game, and the loader converts its skeleton to the game's format when it
    // loads (the bake does it ahead of time). Such a mod can look different from what its creator made, so the manager
    // marks it wherever it shows. False until runtime_ready.
    int skel_version;
    bool compat;
} bd2ml_mod_t;
// Scans mods/ (and re-reads manager.db), rebuilding the registry. Mods whose folder vanished are dropped;
// already-loaded Unity objects of mods that stay registered are kept. Returns the active count.
int bd2ml_rescan(void);
// Copies up to `cap` registry entries into `out`; returns the total count (may exceed cap). Includes disabled
// entries (enabled=false) so the UI can list everything.
int bd2ml_list_mods(bd2ml_mod_t *out, int cap);
// Enable/disable a mod (by `rel`), persists manager.db and rescans. Returns false if unknown.
bool bd2ml_set_enabled(const char *rel, bool enabled);
// Restores the original skeletonJSON/atlasAssets on every SkeletonDataAsset that was replaced by `name`
// (used when a mod is disabled/removed) so the next Initialize shows vanilla art. Returns assets restored.
int bd2ml_restore(const char *name);

// ---- spine asset names seen this session (helps users find target names) ---------------------------------
// Returns a malloc'd newline-separated list "name\tmod-or-empty\n..." of every SkeletonDataAsset name that went
// through the hooks. Free with bd2ml_free().
char *bd2ml_seen_assets(void);

// ---- log ---------------------------------------------------------------------------------------------------
// One line per call: `YYYY-MM-DD HH:MM:SS.mmm L [main] area:   message`. Control characters inside a
// message are escaped (\n, \t, \xHH), lines are capped at 4 KiB, and one kind of line stops after 200 per session.
char *bd2ml_log_tail(size_t max_bytes);   // [any thread] malloc'd copy of the last max_bytes of the log
// API 16: level 0 info, 1 warning, 2 error; area one of boot hook mods load spine scene tex bake mem compat chars import
// ui ext (an unknown area is written as "ui" with the name in front of the message). The message starts with its subject.
void bd2ml_log_area(int level, const char *area, const char *message);   // [any thread]
void bd2ml_log(const char *message);      // [any thread] info, area "ui"
void bd2ml_log_at(int level, const char *message);   // [any thread] area "ui" (API 13; no "[ui] " prefix since API 16)
void bd2ml_free(void *p);

// ---- UI hook: the core calls this once, on the main thread, after the hooks are installed. The Swift side
// registers it from its own constructor (bd2ml_set_ui_ready_callback) so the overlay can be created lazily.
typedef void (*bd2ml_ui_ready_fn)(void);
void bd2ml_set_ui_ready_callback(bd2ml_ui_ready_fn fn);

// ---- additions (core 0.2; everything above is unchanged) -----------------------------------------------
// Clarifications of the functions above:
//  * UI-ready callback: fires once per process, asynchronously on the main queue, as soon as both a callback is
//    registered and hook installation has finished -- also when it failed or was skipped (resolve error, iOS
//    'disabled' marker), so the overlay can explain the state. Check bd2ml_get_status();
//    never call Unity from the callback, the engine may not be up yet.
//  * bd2ml_list_mods order: scan order = sorted by path, case-insensitively (stable when toggling). `conflict` is
//    set on an enabled entry that does NOT load because an earlier enabled mod owns the same name (first in scan
//    order wins; disable the winner to hand the name over), and on a disabled entry whose name is already owned
//    by an active mod. The winner itself has conflict=false. mods_registered / bd2ml_rescan() count the active
//    entries (one per target name).
//  * bd2ml_rescan / bd2ml_set_enabled: a mod that is removed, disabled or shadowed gets its replaced assets put
//    back to vanilla automatically; a mod whose files changed on disk is reloaded at its next Initialize. Ownership
//    is tracked per registry entry and per object set, not per target name: when another mod takes over a name, the
//    previous owner's art is reverted even though the name stays active. Dot-files (.DS_Store, ._*) never count as
//    a change.
//  * bd2ml_restore(NULL) or bd2ml_restore("") restores every replaced asset. Off the main thread it runs
//    synchronously on the main queue.
//  * bd2ml_seen_assets: the second column is the `rel` of the active mod for that name (empty when none).
//  * bd2ml_log_tail(0) returns the whole log (capped at 4 MiB); the first partial line is dropped.

bool bd2ml_is_paused(void);              // [any thread] Pause Mods: hooks leave every asset vanilla
int  bd2ml_set_paused(bool paused);      // pausing also restores every replaced asset (returns that count); resuming makes every live SkeletonGraphic look at its asset again (API 20). manager.db keeps the switch until it is turned off: a launch after a pause starts paused (0.8.1)
char *bd2ml_status_detail(void);         // [any thread] malloc'd multi-line diagnostics for the Settings tab

// ---- additions (core 0.2.1; API 2 since 0.3.0: one mods folder, no library/, no `source` field) ----------
// Enables/disables several mods with ONE manager.db write and ONE rescan (main thread only, like
// bd2ml_set_enabled). Unknown rels are skipped and logged. Returns the number of entries whose state changed, or -1
// if manager.db could not be written (nothing changed). bd2ml_set_enabled(rel, on) == (bd2ml_set_enabled_many(&rel, 1, on) >= 0)
// for a known rel. `rels` must be the core's own byte strings (bd2ml_mod_t.rel): APFS stores names decomposed (NFD).
int bd2ml_set_enabled_many(const char *const *rels, int n, bool enabled);
// API 25: folders that were just put into mods/ (an import) come in switched off. `rels` are their paths below mods/;
// they need not be registered yet, and may be spelled with another Unicode normalization than the file system has.
// They are written to the switched-off list before the scan sees them, so none is in use even for a moment (a new
// folder is otherwise on, and the first enabled folder in path order wins its target). One manager.db write and one
// rescan. Returns how many were added to the list, -1 if manager.db could not be written (they then come in as any
// new folder). Main thread.
int bd2ml_add_off(const char *const *rels, int n);
// Releases Unity objects the loader no longer needs: sets of mods that were reloaded, removed, disabled or shadowed.
// They are kept until now because on-screen art may still draw them. Restores orphaned assets first, then frees the
// handles and requests Resources.UnloadUnusedAssets() once (which keeps whatever is still referenced). Main thread
// (off it, it runs synchronously on the main queue); does nothing before the first Spine asset went through the
// hooks. Returns the number of object sets released. The UI calls it when the panel closes.
int bd2ml_release_unused(void);

// ---- core 0.4: scene tweaks (API still 2, additive) -------------------------------------------------------
// The loader now applies the .modfile's BrownDustX scene rules: `modify` swaps a RawImage's texture with a PNG from
// the mod's textures/ folder, `disable`/`destroy` hide objects, `l2d`/`container`/`force` move or scale the Spine
// object and its container. Spine mods get them after their SkeletonGraphic initializes; "special" mods (texture-only
// dating/story scenes) when their prefab is instantiated. Both are put back on restore, like Spine replacements.
// bd2ml_mod_t.spine / .special tell the UI which kind an entry is; bd2ml_seen_assets also lists instantiated scene
// prefab names (SpecialIllustNN, …), the names a "special" mod must carry.
// Picks one variant for a target: enables `rel` and disables every other enabled mod with the same target name, in
// one manager.db write and one rescan (main thread). Returns the number of entries whose state changed, -1 when
// manager.db could not be written (nothing changed), -2 when `rel` is unknown.
int bd2ml_choose(const char *rel);

// Overall health for the manager's headline (0.5.1).
typedef enum { BD2ML_HEALTH_WAITING = 0, BD2ML_HEALTH_ACTIVE = 1, BD2ML_HEALTH_PARTIAL = 2,
               BD2ML_HEALTH_FAILED = 5 } bd2ml_health_state_t;   // 3 is unused since API 13, 4 (disabled by marker) since 0.7.1
typedef struct {
    int state;             // bd2ml_health_state_t: ACTIVE = every entry point redirected; PARTIAL = runtime up but some hook failed
    int hooks_failed;      // hooks whose installation returned an error
    bool paused;           // Pause Mods (kept across launches)
    char reason[96];       // the UI-ready reason string from the core (diagnostic, English)
    double footprint_mb;   // API 8: phys_footprint now, what the memory limit is judged on (-1 when unknown)
    double peak_mb;        // API 8: the highest footprint sampled this session
    int memory_warnings;   // API 8: iOS memory warnings received this session (memory.csv next to the log has the samples)
    double mod_tex_mb;     // API 10: the loader's own resident objects (compressed/RGBA32 pages + text assets), MiB
    int mod_sets;          // API 10: cached mod object sets
    int tex_budget_mb;     // API 10: the eviction budget in force (always automatic since API 21; on PlayCover halved after a memory warning)
    int tex_evicted;       // API 10: sets evicted this session
    char tex_mode[24];     // always "compressed" since API 15 (kept for layout; pages are always compressed)
    int tex_budget_auto_mb;      // API 15: what the automatic policy picks right now on this device / in this session
    bool tex_budget_overridden;  // always false since API 21 (kept for layout: the setting texture_budget_mb is gone)
    double avail_mb;       // API 11: headroom before the kernel's memory limit (os_proc_available_memory; -1 unknown)
    double unity_alloc_mb; // API 11: Unity's native allocators, allocated (-1 unknown; last main-thread sample)
    double unity_reserved_mb;   // API 11: Unity's native allocators, reserved
    double gfx_mb;         // API 11: Unity's graphics-driver estimate
    double mono_used_mb;   // API 11: managed heap in use
    double mono_heap_mb;   // API 11: managed heap size
    double metal_mb;       // API 11: Metal's current allocation for this process (textures + buffers, the game's and ours)
    double malloc_mb;      // API 11: malloc in use, all zones
    int mem_limit_entitled;     // API 11: com.apple.developer.kernel.increased-memory-limit in this process's signature: 1 yes, 0 no, -1 unknown
    double device_free_mb;      // API 17: the device's free memory (host_statistics64 free pages; -1 unknown). On a Mac, where no
    double device_inactive_mb;  //   per-process limit exists and avail_mb is -1, free + inactive is what the system can still give the game
    // API 21, phones (-1 / false on a Mac, which has no per-app limit): the memory limit the loader plans the game's
    // memory against now; the fixed limit it grows back to (always automatic: the lower of the limit iOS reports and
    // half of the device's memory); the limit iOS reports for the process (footprint_mb + avail_mb: the stock limit,
    // or the raised one with the entitlement); whether memory pressure lowered it (core/memlimit.c: 90 % of the
    // footprint at a WARN or an iOS memory warning, 70 % at a CRITICAL, back by 128 MiB a minute after 2 min without
    // pressure); and the headroom under it (never more than avail_mb).
    double mem_limit_mb;
    double mem_limit_ceiling_mb;
    double mem_limit_ios_mb;
    bool mem_limit_lowered;
    double headroom_mb;
    double game_margin_mb;     // API 21: what every memory check on phones keeps free for the game's own bursts (256 MiB);
                               // the manager's usable limit is mem_limit_mb minus this, and its Headroom is measured under that
} bd2ml_health_t;
void bd2ml_health(bd2ml_health_t *out);   // [any thread]
// Memory history (API 21) for the manager's timeline chart: a sample every 5 s for the last hour (the footprint, the
// part of it that is the loader's own mod objects, the memory limit in force, limit -1 where there is none, i.e. on a
// Mac, and the mod objects evicted since the sample before, so evictions add up in windows of 5 s), one on each side
// of every change of the limit (so a cut shows as a step), and the memory events: the system's pressure level changing
// (WARN, CRITICAL, back to NORMAL) and iOS memory warnings, the last 64. Oldest first; `t` is seconds since the core
// started (the same clock as *now). Returns the samples written (the newest max_samples); *n_events (optional) gets
// the events written. While the app is in the background no samples are taken, so a gap of more than 15 s is a
// pause. [any thread]
typedef struct { double t; float footprint_mb; float mods_mb; float limit_mb; float evicted_mb; } bd2ml_mem_sample_t;
typedef enum { BD2ML_MEM_EV_NORMAL = 0, BD2ML_MEM_EV_WARN = 1, BD2ML_MEM_EV_CRITICAL = 2, BD2ML_MEM_EV_IOS_WARNING = 3 } bd2ml_mem_event_kind_t;
typedef struct { double t; int kind; float footprint_mb; } bd2ml_mem_event_t;   // kind: bd2ml_mem_event_kind_t
int bd2ml_memory_history(bd2ml_mem_sample_t *samples, int max_samples, bd2ml_mem_event_t *events, int max_events,
                         int *n_events, double *now);
// Background work in the core (API 12, 0.6.13): the bake pass that compresses pages and converts JSON skeletons ahead
// of use (from the title screen on; a pass runs when the mods or the settings changed, 0.6.13). Returns 1 while a pass runs,
// else 0. *done and *total count the items of the current (or last) pass: the pages and skeletons to check, and those
// finished (baked, converted, already cached, failed or deferred); total is 0 for the moment the pass is still listing
// them. `what` (may be NULL) gets a short English label of the phase: "baking pages", "converting skeletons", "listing",
// "" when idle. For the manager's progress ring on the floating button. [any thread]
int bd2ml_background(int *done, int *total, char *what, size_t cap);
// Memory census (API 11): on the next frame the core lists the loaded Unity objects by type (textures by name group and
// the 30 largest, render targets, meshes, audio, ...) with their runtime sizes into <base>/memory_census.txt and logs a
// one-line summary. The core also runs one in the lobby, one at 2300 MiB and one at the first memory warning. [any thread]
void bd2ml_memory_census(void);
unsigned bd2ml_memory_census_count(void);   // [any thread] API 15: censuses completed so far; call census, then wait for this to grow
// The game's own language (API 15): "en" | "kr" | "jp" | "cn" | "tw", read from the game once per launch as soon as its
// tables are up (the title screen) and remembered in manager.db, so it is known at once from the second launch on; ""
// until then. [any thread]
const char *bd2ml_game_language(void);
// Manager preferences (0.5.1): small string values in the manager's SQLite state (<base>/manager.db, table settings),
// e.g. "ui.language" = "en" | "kr" | "jp" | "cn" | "tw", "ui.hide_button" = "1". Keys the core uses itself:
// the memory, texture and bake settings listed below (vanilla_pages, bake_pages, bake_parallel, astc_block, trim_mb,
// convert_skel), read within a minute of a change. [any thread]
// The memory limit and the cache budget have no setting (API 21: both are always automatic, and the former
// "memory_limit_mb" and "texture_budget_mb" are deleted). The memory limit (phones) is what the game's memory is
// planned against: the budget, the bake and the live preview leave room under it, and while it is lowered the
// low-memory level follows it. It is the lower of the limit iOS reports for the process and half of the device's
// memory (4096 MiB on an 8 GB iPhone), the ceiling of the adaptive limit (core/memlimit.c): memory pressure lowers the
// limit in force for a while (bd2ml_health_t.mem_limit_lowered). The cache budget is the resident budget of cached mod
// objects (bd2ml_health_t.tex_budget_mb): on phones what is held plus all of the headroom under the memory limit beyond
// a 256 MiB margin for the game's own bursts (the memory limit minus the game's own size minus the margin), 0..1024
// MiB, 2048 with the increased-memory-limit entitlement; on PlayCover what is held plus a quarter of the device's free
// + inactive memory, 1024..4096 MiB; recomputed every 2 s. Idle cached sets also give way to the live preview and the
// bake: before either is refused for memory, they are evicted until there is room (they load again from the cache).
// Texture memory policy (0.6.4; one path since 0.6.14): mod pages are always GPU-compressed (ASTC through the system
// encoder, ETC2 through Texture2D.Compress where ASTC is missing) and never downscaled; the former "texture_mode" and
// "texture_max_px" are ignored and deleted. "vanilla_pages" (0.6.7) = "unload" (the game's own pages
// under a replaced asset are released right after the swap and loaded again from the bundles when vanilla is restored;
// the default on phones) | "keep" (the default on PlayCover). "bake_pages" (0.6.7) = "on" (every enabled mod's pages are
// decoded and compressed into the cache ahead of use while the game is quiet: from the title screen on, after an import
// or rescan; the default) | "off"; "bake_parallel" (0.6.8) = pages decoding at once (default 4 on phones, 6 on PlayCover,
// at most the core count); "astc_block" (0.6.8) = "4x4" (the default: 8 bits per texel, the game's own class) | "8x8"
// ...; "trim_mb" (0.6.10, phones with the increased-memory-limit entitlement only) = footprint in MiB above which the
// game's own low-memory housekeeping is run as iOS would at the stock limit (a MiB value >= 1500 replaces the default,
// which since 0.6.14 is derived from the device: 82 % of its stock limit as estimated from the RAM, or of the memory
// limit where that is lower, rounded to 50 and
// kept within 1200..6000; Status and the log say which applies) | "off"; "convert_skel" (0.6.12) =
// "on" (a mod's JSON skeleton is converted to Spine binary by the bake, kept under cache/skel and loaded as that from then
// on: the game parses it 5-10x faster and never holds the JSON's 2x managed string; the default) | "off". A skeleton made
// for an older Spine than the game runs (bd2ml_mod_t.compat, 0.8.1) is converted whatever this says: the game's reader
// cannot take it as it is
// (2 bits per texel, visibly softer). Compressed pages are ASTC made by the system encoder (ImageIO) since 0.6.8;
// Texture2D.Compress (ETC2) is only the fallback where the device cannot sample ASTC.
bool bd2ml_pref_get(const char *key, char *out, size_t cap);   // false (and "") when absent
bool bd2ml_pref_set(const char *key, const char *value);       // NULL value deletes the key
// 7z archives (0.5.5): the LZMA SDK is compiled into the loader so the manager can import .7z mod packs the way it
// imports .zip. Paths are reported '/'-separated and relative; unsafe names ("..", absolute, control characters) make
// the call fail with BD2ML_7Z_UNSAFE_PATH before anything is written. Password-protected archives (AES) are refused
// with BD2ML_7Z_ENCRYPTED; `err` receives a short English diagnostic on any failure. [any thread, not reentrant on
// the same archive]
typedef void (*bd2ml_7z_entry_fn)(const char *path, unsigned long long size, bool is_dir, void *ctx);
enum { BD2ML_7Z_OK = 0, BD2ML_7Z_OPEN = -1, BD2ML_7Z_NOT_7Z = -2, BD2ML_7Z_ENCRYPTED = -3, BD2ML_7Z_UNSUPPORTED = -4,
       BD2ML_7Z_TOO_LARGE = -5, BD2ML_7Z_UNSAFE_PATH = -6, BD2ML_7Z_IO = -7, BD2ML_7Z_CRC = -8, BD2ML_7Z_MEMORY = -9 };
int bd2ml_7z_list(const char *archive, bd2ml_7z_entry_fn fn, void *ctx, char *err, size_t errcap);
// Extracts every regular file (and empty directory) below dest_dir, creating folders as needed; refuses when the
// unpacked total would exceed max_total bytes (0 = no limit). `progress` (optional) is called per entry written.
int bd2ml_7z_extract(const char *archive, const char *dest_dir, unsigned long long max_total, bd2ml_7z_entry_fn progress, void *ctx, char *err, size_t errcap);
// RAR archives (0.5.5, RARLAB's UnRAR source inside the loader, core/unrar — free for extraction, see its licence):
// the same contract and the same error codes as the 7z calls (BD2ML_7Z_ENCRYPTED for a password-protected archive,
// including encrypted file names, which RAR reports cleanly). RAR4 and RAR5, solid archives, multi-volume sets are
// NOT followed (only the given file). Data is streamed, so there is no block-size limit.
int bd2ml_rar_list(const char *archive, bd2ml_7z_entry_fn fn, void *ctx, char *err, size_t errcap);
int bd2ml_rar_extract(const char *archive, const char *dest_dir, unsigned long long max_total, bd2ml_7z_entry_fn progress, void *ctx, char *err, size_t errcap);

// ---- character portraits and head icons (0.6.0 / API 6; keyed by asset name since 0.6.3 / API 9) ----
// The Characters tab shows the game's own character art. Nothing is embedded in the loader: the UI asks for a texture
// by its Addressables file name -- the character row's "portrait" (illust_inven_char<id>_<n>.png, the 256x256 upper-body
// art of the character cards, group IllustInventory_1) or "icon" (icon_char<id>_<n>.png, the 128x128 round chibi head,
// group CharIcon_1) -- the loader adds the group folder, loads it on the Unity main thread (Addressables
// .LoadAssetAsync<Texture2D>, a render-texture readback, PNG via ImageConversion), writes <Documents>/cache/icons/<key>
// and calls back with the key. Later requests hit the file; a new revision is a new file.
// key: [A-Za-z0-9_.-], at most 80 chars, one of the two file-name shapes above (anything else is refused with -1).
typedef void (*bd2ml_icon_fn)(const char *key, const char *png_path, void *ctx);   // main thread; png_path NULL = no such texture / failed
bool bd2ml_icon_cached(const char *key, char *path, size_t cap);   // [any thread] true + the PNG path when it is on disk (no game call)
int  bd2ml_icon_request(const char *key);                          // [any thread] 1 cached (no callback), 0 queued (callback follows),
                                                                   //   -1 refused: no engine (preview host), not ready, queue full
                                                                   //   (ask again when the row shows), bad key, failed before
void bd2ml_icon_set_callback(bd2ml_icon_fn fn, void *ctx);        // [any thread] one callback for every request; NULL clears

// ---- character data from the game (0.6.1 / API 7; in manager.db since 0.6.14 / API 15) ----
// The Characters tab's database, built from the running game instead of a shipped file: the Addressables catalog on
// disk gives the costumes that have Spine art (standing illust / cutscene) and their head-icon and portrait files; the
// game's tables (read on the Unity main thread from the title screen on, once they are loaded) give names in the five
// languages, the character grouping, grade, element and the dating map.
// The rows live in manager.db (tables characters + character_dating, meta characters_*); a build runs when there are
// none or their source (game version, build, catalog hash, loader version) differs from the running game, takes a few
// seconds in the background of the game's frames, then the callback fires on the main thread (ok = the tables were
// replaced; false = the game could not serve it). A raw-row dump (cache/game_rows.json) is written for checking the
// mapping when a game update changes the tables.
typedef struct { const char *en, *kr, *jp, *cn, *tw; } bd2ml_text5_t;   // NULL = the game has no text in that language
typedef struct {
    const char *id;                  // 6-digit costume id ("000101")
    int character_id, grade;         // CharTable id (the character grouping) and grade; 0 = unknown
    const char *element;             // "water" | "fire" | "wind" | "light" | "dark" | NULL
    bool standing, cutscene;         // char<id> / cutscene_char<id> Spine art exists in the catalog
    const char *icon, *portrait;     // Addressables file names for bd2ml_icon_request; NULL = none
    bd2ml_text5_t name, character;   // costume name, character name
    const char *skin_of;             // API 22: a skin (an alternate look of a costume, listed under its own id) names
                                     //   the costume it belongs to ("000201"); NULL for a costume
    int skin_type;                   // API 22, with skin_of: the game's kind of skin (PrestigeSkinTable.skinType_:
                                     //   0 a prestige skin, 1 a special skin); -1 for a costume or when unknown
    const char *art_of;              // API 23: the game names some costumes' art by another id than the costume's own
                                     //   (most 3 and 4 star characters). Such a row is listed under the art's id, the
                                     //   one mods and the character page use, carries its costume's names, and names
                                     //   the costume here ("060401"). NULL when the id is the costume's own
} bd2ml_costume_t;
typedef struct { int dating_id; const char *costume_id; } bd2ml_dating_t;   // illust_dating<dating_id> is this costume's
typedef struct {
    bd2ml_costume_t *costumes; int n_costumes;
    bd2ml_dating_t *dating; int n_dating;
    const char *label, *built;       // "game 2.38.11 · catalog 82ad6bcb" and the build time (ISO-8601 UTC); NULL when never built
    int skipped;                     // catalog costumes without a CostumeTable row, left out
} bd2ml_characters_t;
bd2ml_characters_t *bd2ml_characters_list(void);   // [any thread] a snapshot of the tables (empty lists when never built; NULL = out of memory)
void bd2ml_characters_free(bd2ml_characters_t *);  // one block: nothing inside it is freed separately
typedef void (*bd2ml_characters_fn)(bool ok, void *ctx);
int  bd2ml_characters_refresh(bool force);           // [any thread] 1 current (nothing to do), 0 build started or running
                                                     //   (callback follows), -1 unavailable (no engine / not ready yet)
void bd2ml_characters_set_callback(bd2ml_characters_fn fn, void *ctx);   // [any thread] NULL clears

// ---- live preview of a mod, rendered by the game (API 18; playback API 19) ----
// The mod detail page shows the mod's character animated by the game's own Spine runtime with the mod's own files. On
// the Unity main thread (canvas tick) the core builds the folder's engine objects -- the target's loaded set when this
// folder is the one in use, else a separate set, so a target in use with another folder is previewed with this one --
// and a SkeletonDataAsset of its own over them, then a hidden GameObject "bd2ml preview" (far from the game's scene)
// with a SkeletonAnimation in world space for every target type, and draws it into a render texture of the requested
// size with a command buffer of its own every frame (no camera; a camera of its own is the fallback when that draws
// nothing). The default animation loops: standing / NPC / dating / scene = the first of idle, Idle, idle_1, wait,
// stand, else the first; cutscene = the longest; the page can pick another one, pause, and move the playhead. Nothing
// appears on the game's screen, and the loader's swap never touches the preview's component or asset. Up to five
// previews at once (0.7.1; before, one): a sixth start stops the oldest. Every call is [any thread] and only queues work for the next frame or copies
// the state the core published. Refused at once without the engine (the preview host) and before the game's first
// frame. On phones, when memory is short, idle mod textures give way first, and the preview opens and stays all the
// same (API 21: the user asked for it).
typedef enum { BD2ML_PREVIEW_BUILDING = 1, BD2ML_PREVIEW_LIVE = 2, BD2ML_PREVIEW_FAILED = 3, BD2ML_PREVIEW_STOPPED = 4 } bd2ml_preview_state_t;
typedef enum { BD2ML_PREVIEW_ERR_NONE = 0,
               BD2ML_PREVIEW_ERR_NO_ENGINE = 1,   // no game runtime in this process (the manager's preview host)
               BD2ML_PREVIEW_ERR_NOT_READY = 2,   // the runtime is not up or has not drawn a frame yet: try again shortly
               // 3 was BD2ML_PREVIEW_ERR_MEMORY until API 21: the preview opens even when memory is short
               BD2ML_PREVIEW_ERR_NOTHING = 4,     // nothing to animate (texture-only / rules-only mod, missing part)
               BD2ML_PREVIEW_ERR_ENGINE = 5 } bd2ml_preview_error_t;   // an engine call failed: `reason` names it
typedef struct {
    int state;               // bd2ml_preview_state_t
    int error;               // bd2ml_preview_error_t when FAILED
    char reason[256];        // FAILED: English; the step, the engine method and its exception text
    char target[128];        // the mod's target name
    char animation[128];     // the looping animation ("" = the setup pose)
    int animations;          // animations in the skeleton
    int component;           // 2 SkeletonAnimation (every target; 1 was SkeletonGraphic), 0 not created yet
    int width, height;       // the render texture in pixels
    unsigned generation;     // bumped whenever the render texture is replaced (resize, recreated by the engine)
    bool metal;              // LIVE: the render texture's native texture is an id<MTLTexture> (bd2ml_preview_texture)
    int census;              // frame censuses done (the core reads the render texture back ~1 s after LIVE, then every 5 s)
    float content_pct;       // the last census: % of pixels with content (alpha >= 2/255); -1 before the first
    float cleared_pct;       // the last census: % of pixels only cleared (alpha exactly 1/255, the clear colour) --
                             // 0 with content 0 = nothing ever rendered into the texture
    float duration;          // the animation's length in seconds (0: the setup pose)            (API 19)
    bool paused;             // the animation is paused (bd2ml_preview_pause)                       (API 19)
    bool timeline;           // pause, seek and the playhead work in this game build (else it only plays) (API 19)
} bd2ml_preview_status_t;
// A handle (> 0) for the preview of mod `rel` (bd2ml_mod_t.rel) into a width x height pixel texture (16..2048 on phones,
// ..4096 elsewhere); bd2ml_preview_status tells how it goes (FAILED at once without the engine). Up to 5 previews run at
// once (0.7.1; before, one); a sixth start stops the oldest, whose status then reads STOPPED.
int  bd2ml_preview_start(const char *rel, int width, int height);
void bd2ml_preview_resize(int handle, int width, int height);   // a new render texture (full screen and back)
// Zoom (1..8) around a centre in the fitted frame's normalized coordinates (0..1, top-left origin): the game renders
// that part at the texture's full resolution. (1, 0.5, 0.5) is the whole frame.
void bd2ml_preview_view(int handle, float zoom, float center_x, float center_y);
void bd2ml_preview_stop(int handle);   // everything the preview created is destroyed on the next frame
bool bd2ml_preview_status(int handle, bd2ml_preview_status_t *out);   // false: unknown handle; an older one reads STOPPED
// LIVE + Metal: the render texture's id<MTLTexture> (not retained: retain it at once, on the main thread, and fetch it
// again when `generation` changes); its rows run bottom-up (Unity's render-texture convention), its pixel format is an
// 8-bit RGBA / BGRA one (sRGB or not), alpha 1/255 where nothing is drawn (the camera's clear colour: invisible, but it
// tells "cleared" from "never rendered"). Unity's render thread writes it while it is read. Called on the main thread,
// this and bd2ml_preview_status ask the engine for the texture's native pointer again (at most every 250 ms); a new
// pointer bumps `generation`.
bool bd2ml_preview_texture(int handle, void **mtl_texture, int *width, int *height, unsigned *generation);
// The fallback: the last frame read back from the render texture (RGBA8, rows top-down, about 20 a second while asked
// for within the last second). *frame in = the frame the caller has; 1 = a newer one was copied into rgba (*frame,
// *width, *height updated), 0 = nothing newer yet, -2 = rgba smaller than width * height * 4 (both set), -1 = not live.
int  bd2ml_preview_pixels(int handle, void *rgba, size_t cap, int *width, int *height, unsigned *frame);
// Playback (API 19). The skeleton's animations (at most 64), known once BUILDING has read the list: copies min(n, cap)
// into out and returns n (0 before, and for an older handle).
typedef struct { char name[96]; float duration; } bd2ml_preview_anim_t;
int  bd2ml_preview_animations(int handle, bd2ml_preview_anim_t *out, int cap);
// Loop `name` from its start ("" / NULL = the setup pose); the fit follows the new animation, the paused state stays.
// Asked before LIVE (a restarted page), it is used when the scene is built. An unknown name is logged and ignored.
void bd2ml_preview_animation(int handle, const char *name);
void bd2ml_preview_pause(int handle, bool paused);
// The playhead within the animation (clamped to 0..duration); works paused or playing (paused: that frame is shown).
// Requests are coalesced: the latest one of each kind is applied on the next frame.
void bd2ml_preview_seek(int handle, float seconds);
// The playhead as of the last frame, the animation's length and the paused state; one mutex read. false unless LIVE
// with a working timeline (status.timeline).
bool bd2ml_preview_time(int handle, float *time, float *duration, bool *paused);

// ---- user agreement (API 20) ----------------------------------------------------------------------------
// The manager shows the user agreement (its text lives in the UI) once, before anything is modded: until it is
// accepted the hooks leave every asset vanilla and the scene tweaks stay off, as under Pause (independently of it),
// and the UI offers to accept or to quit the game. Accepting stores "agreement" = BD2ML_AGREEMENT_VERSION in
// manager.db; every later launch finds it there and asks no more. Raise the version when the text changes in
// substance: the next launch asks again. After the acceptance every live SkeletonGraphic re-checks its asset on its
// next frame (the title screen's illustration shows its mod at once); SkeletonAnimations wait for their next Initialize.
#define BD2ML_AGREEMENT_VERSION 1
bool bd2ml_agreement_pending(void);   // [any thread] this version is not accepted yet: mods are held
bool bd2ml_agreement_accept(void);    // [any thread] keep the acceptance and release the hold; false when manager.db refused the write (the hold stays)

// ---- the game's character page (API 23) ----
// The manager offers the mods of the costume the player is looking at. While the game shows its character page (the
// page of one character with its standing art, opened from the character list, the party screen or the collection),
// the core knows the costume whose art is on that page: the 6-digit id inside the art's name, the same id the
// characters list uses ("000101"; a skin's own id while a skin is shown). It is read from the page a few times a
// second on the Unity main thread and costs nothing while no character page exists.
// The callback fires on the main thread when the answer changes: an id when the page opens or shows another costume,
// NULL when the page closes, is covered by another full page, or shows art without a costume id.
typedef void (*bd2ml_char_page_fn)(const char *costume_id, void *ctx);
bool bd2ml_char_page_costume(char *id, size_t cap);                  // [any thread] true + the id while the page is on screen (cap >= 7)
void bd2ml_char_page_set_callback(bd2ml_char_page_fn fn, void *ctx);   // [any thread] NULL clears

// ---- storage (API 25, 0.9.0) ----
// What the mods take on disk, and the caches the loader made from them: the baked pages (cache/tex) and the converted
// skeletons (cache/skel). The caches' own records say which mod a cache file was made from. Two mods with the same
// page share one baked file, so a file can have several users, and deleting a mod frees only the files no other mod
// uses. A cache file without a user is what a deleted mod left, or one the records do not cover yet.
typedef struct {
    char rel[512];           // the mod (bd2ml_mod_t.rel)
    long long bytes;         // the regular files below its folder (links are not followed)
    int files;
    long long cache_bytes;   // the cache files made from its files. A file it shares with another mod counts in both.
    int cache_first, cache_n;   // which ones: bd2ml_storage_t.uses[cache_first .. cache_first + cache_n) are indices into .cache
} bd2ml_mod_storage_t;
typedef struct { long long bytes; int kind, users; } bd2ml_cache_file_t;   // kind 0 a baked page, 1 a converted skeleton; users: the mods it was made from
typedef struct {
    bd2ml_mod_storage_t *mods; int n_mods;   // every registered mod, in the order of bd2ml_list_mods at that moment
    bd2ml_cache_file_t *cache; int n_cache;  // every file of the two caches
    int *uses; int n_uses;
} bd2ml_storage_t;
// [any thread; slow: lists every mod folder and both caches] NULL when memory runs out. Free with bd2ml_storage_free.
// Nothing is kept: a later scan reads the disk again.
bd2ml_storage_t *bd2ml_storage_scan(void);
void bd2ml_storage_free(bd2ml_storage_t *s);
// Deleting cache files by whose they are. Only files the records attribute to the mods in question are deleted, and a
// baked page another mod still has stays. So a mod in use never loses a file, and neither does a mod that was moved
// by hand and is not listed under its new path yet. What is left over in the caches for other reasons goes with the
// bake's own sweep, as before. `out` may be NULL. False when the mods folder or the records cannot be read (nothing
// is deleted then).
typedef struct { int pages, skels; long long bytes; } bd2ml_cache_pruned_t;   // baked pages and converted skeletons deleted, and their bytes
// [any thread] the cache files of every mod that is not in use (switched off, or behind another mod of the same
// target). Such a mod is baked again when it is next used.
bool bd2ml_cache_prune_unused(bd2ml_cache_pruned_t *out);
// [any thread] the cache files of mods whose folders were just deleted: `rels` are their keys (bd2ml_mod_t.rel, the
// folder's path below mods/). A rel whose folder is still there is left out.
bool bd2ml_cache_drop_deleted(const char *const *rels, int n, bd2ml_cache_pruned_t *out);

// ---- Game Tweaks (API 26) ----
// The game's level of expression: which of the art variants it ships the game shows, and its voice version. The game's
// store versions run the first level, its own PC client (the "Original Client") the third. The game reads the level once,
// while it loads at the title screen, so a saved change applies at the next start or the next return to the title screen.
enum { BD2ML_LEVEL_STORE = 0,   // the game's own choice for this store version
       BD2ML_LEVEL_V2 = 1,      // the step between the two
       BD2ML_LEVEL_V3 = 2 };    // what the Original Client shows, with its voice version
typedef struct {
    int saved;        // the level in manager.db (BD2ML_LEVEL_*)
    int running;      // the level the game runs with now, -1 while the game has not made its level manager yet
    int voice;        // the voice version the game runs with now (0 the store versions', 1 the Original Client's), -1 unknown
    int highest;      // the highest level this game content has, -1 while that is not known yet
    bool available;   // this game version has levels and the loader can set them
    bool pending;     // the game runs with another level than the saved one: it applies at the title screen
    bool can_return;  // bd2ml_return_to_title would work now
    bool voice_actor_names;   // show the usual voice credits at every level
} bd2ml_level_state_t;
void bd2ml_level_state(bd2ml_level_state_t *out);   // [any thread]
bool bd2ml_level_set(int level);                    // [any thread] saves the level (manager.db). False when the write failed
bool bd2ml_return_to_title(void);                   // [any thread] asks the game for its own return to the title screen, at the next frame. False when unavailable
bool bd2ml_voice_actor_names_set(bool show);        // [any thread] saved independently of the level, applied during play

#if __has_include("private/ext.h")   // optional extension, not in this repository
#include "private/ext.h"
#endif

#ifdef __cplusplus
}
#endif
#endif
