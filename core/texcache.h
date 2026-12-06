// texcache.h -- the bookkeeping of the baked-page cache, cache/tex (0.7.1). No engine calls and no globals beyond its
// own memo, so regtest/run.sh compiles it on its own (regtest/texcache_test.c).
//
// A baked page is named after its PNG's bytes (bd2_tc_key), so two mods with the same page share one file. The memo,
// cache/tex/pages.txt, remembers which PNG file (its path inside the base folder, size and mtime) has which name, so a
// pass does not read and hash every PNG again, and so the sweep knows which files some mod in the folder still uses.
// Paths are kept relative to the base folder: on a phone the app's data folder moves when the app is installed again,
// and the memo stays valid. A line: "<size> <mtime> <name> <relative path>".
//
// The sweep (after a bake pass) forgets the memo lines whose PNG is gone or changed, then deletes the .tex files no
// remaining line names: the pages of mods that were deleted. Pages of mods that are only switched off stay (their
// PNGs are still there). Files newer than `older_than` stay too: a load may have written one for a mod the pass did not
// list. The memo of 0.6.x, cache/tex/index.txt (absolute paths, no names), is read once: its PNGs that still exist are
// hashed into pages.txt, then it is deleted.
#ifndef BD2_TEXCACHE_H
#define BD2_TEXCACHE_H
#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>
#include <sys/stat.h>
#include <time.h>

#define TEXCACHE_API __attribute__((visibility("hidden")))

typedef struct {
    int removed; size_t removed_bytes;   // .tex files deleted (no mod in the folder uses them)
    int kept;                            // .tex files kept
    int forgotten;                       // memo lines dropped (the PNG is gone or changed)
    int migrated;                        // lines of the 0.6.x index whose PNG was hashed into the memo
} bd2_tc_sweep_t;

// The cache name of a page: SHA-256 of the PNG bytes and the former downscale factor 1 (kept so files stay valid), the
// first 16 bytes in hex.
TEXCACHE_API void bd2_tc_key(const unsigned char *png, size_t n, char name[33]);
// <base>/cache/tex/<name>.tex
TEXCACHE_API void bd2_tc_file(const char *base, const char *name, char *out, size_t cap);
// `path` relative to `base` when it is inside it, else unchanged.
TEXCACHE_API void bd2_tc_rel(const char *base, const char *path, char *out, size_t cap);
// The memo knows the PNG `png` (absolute path) with this size and mtime: its name in *name. Thread-safe.
TEXCACHE_API bool bd2_tc_known(const char *base, const char *png, const struct stat *st, char name[33]);
// Remembers that `png` (absolute path, this size and mtime) has `name`. Thread-safe.
TEXCACHE_API void bd2_tc_note(const char *base, const char *png, const struct stat *st, const char *name);
// The sweep described above. False when the cache folder cannot be read (nothing deleted). Thread-safe, but meant to run
// when no pass is writing (the end of a pass).
TEXCACHE_API bool bd2_tc_sweep(const char *base, time_t older_than, bd2_tc_sweep_t *out);
// Drops the in-memory memo (tests: the next call loads it from disk again).
TEXCACHE_API void bd2_tc_reset(void);

// ---- by mod (0.9.0, core/storage.c): which baked page belongs to which PNG, and pruning by it ----
// Calls `fn` for every memo line whose PNG is still the file the line was made for (same size and mtime): the PNG's
// path inside the base folder and its page's name. False when the memo cannot be read. Thread-safe. `fn` runs under
// the memo's lock and must not call into this file.
typedef void (*bd2_tc_each_fn)(const char *rel, const char *name, void *ctx);
TEXCACHE_API bool bd2_tc_each(const char *base, bd2_tc_each_fn fn, void *ctx);
// Forgets the memo lines `drop` names (it gets the PNG's path inside the base folder and whether the PNG is still the
// file the line was made for), then deletes the .tex files those lines named, unless a remaining line names the same
// file: two mods with the same page share one, and a line whose PNG is gone may be that of a mod that was only moved,
// whose page the next pass finds again under its new path. So nothing is forgotten here but what `drop` asks for, and
// a file the memo never knew is not touched either: the sweep decides about those. `out`: forgotten lines, removed
// files and their bytes, and in `kept` the files a remaining line still names. False when the mods folder or the memo
// cannot be read (nothing deleted). Thread-safe; `drop` runs under the memo's lock like `fn` above.
typedef bool (*bd2_tc_drop_fn)(const char *rel, bool current, void *ctx);
TEXCACHE_API bool bd2_tc_prune(const char *base, bd2_tc_drop_fn drop, void *ctx, bd2_tc_sweep_t *out);

// The header of an entry of the skeleton cache, cache/skel/<key>.skel: this struct, the skeleton file's path inside the
// base folder (path_len bytes), then the binary. core/bd2modloader.c writes, reads and sweeps the entries (see "the
// skeleton cache" there), core/storage.c lists and prunes them by the path.
typedef struct { char magic[8]; uint32_t hdr_len, path_len; int64_t json_size, json_mtime; uint32_t skel_size, rc, target, restated; } bd2_skelhdr_t;
#define BD2_SKEL_MAGIC "BD2SKEL3"   // 0.8.1 (BD2SKEL2: no target Spine; BD2SKEL1: absolute paths; the sweep drops those entries)
#endif
