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
#endif
