// storage.h -- what the mods and the caches made from them take on disk, and the pruning of those caches by mod (API
// 25, 0.9.0). The public side is in bd2ml.h ("storage"), the wrappers that list the registry are in api.c. No engine
// calls and no globals, so regtest/run.sh compiles storage.c with texcache.c on its own (regtest/storage_test.c).
#ifndef BD2_STORAGE_H
#define BD2_STORAGE_H
#include "bd2ml.h"
#include <stdbool.h>

#define STORAGE_API __attribute__((visibility("hidden")))

// A registered mod: its key, its folder (absolute, inside <base>/mods) and whether the game shows it (enabled and
// not behind another mod of the same target).
typedef struct { const char *rel, *folder; bool in_use; } bd2_stor_mod_t;

// The scan behind bd2ml_storage_scan: one entry per mod of `mods`, in that order. NULL when memory runs out.
STORAGE_API bd2ml_storage_t *bd2_storage_scan(const char *base, const bd2_stor_mod_t *mods, int n);
// The pruning behind bd2ml_cache_prune_unused: the cache files of the mods of `mods` that are not in use. False when
// the mods folder or the list of baked pages cannot be read (nothing is deleted then).
STORAGE_API bool bd2_storage_prune_unused(const char *base, const bd2_stor_mod_t *mods, int n, bd2ml_cache_pruned_t *out);
// The pruning behind bd2ml_cache_drop_deleted: the cache files of the mods whose folders (paths below <base>/mods)
// were just deleted. A folder that is still there is left out. False as above.
STORAGE_API bool bd2_storage_drop_deleted(const char *base, const char *const *rels, int n, bd2ml_cache_pruned_t *out);
#endif
