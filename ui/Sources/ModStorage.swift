// ModStorage.swift — what the mods and the caches made from them take on disk, as Settings › Manage Mods Storage shows
// it (core API 25: bd2ml_storage_scan, wrapped by Core.storageScan in Store.swift).
//
// A cache file (a baked page or a converted skeleton) belongs to the mods it was made from. Two mods with the same
// page share one file, so deleting a mod frees a cache file only when no other mod uses it. `freed(deleting:)` and
// `prunable(inUse:)` answer with that rule, for the page's bars and its confirmation dialogs. A cache file without a
// user (what a deleted mod left, or one the caches' records do not cover yet) counts in the total and nowhere else.
//
// Foundation only, so regtest/run.sh compiles it on the host (regtest/modstorage_test.swift). A value type: a
// snapshot never changes, a later scan makes a new one.
import Foundation

/// What a prune of the caches deleted (Core.pruneCache).
struct CachePruned: Equatable {
    let pages: Int
    let skeletons: Int
    let bytes: Int64
    var files: Int { pages + skeletons }
}

struct StorageSnapshot: Equatable {
    struct Mod: Equatable {
        /// The mod folder's files.
        let bytes: Int64
        let files: Int
        /// The cache files made from this mod. A file it shares with another mod counts in both.
        let cacheBytes: Int64
        /// Which ones: indices into StorageSnapshot.cache.
        let cache: [Int]
    }

    struct CacheFile: Equatable {
        let bytes: Int64
        /// How many mods it was made from (0: none in the folder).
        let users: Int
    }

    /// By ModEntry.rel.
    let mods: [String: Mod]
    let cache: [CacheFile]
    /// Every mod folder together.
    let modsBytes: Int64
    /// Every cache file together, also those without a user.
    let cacheBytes: Int64

    static let empty = StorageSnapshot(mods: [:], cache: [])

    init(mods: [String: Mod], cache: [CacheFile]) {
        self.mods = mods
        self.cache = cache
        modsBytes = mods.values.reduce(0) { $0 + $1.bytes }
        cacheBytes = cache.reduce(0) { $0 + $1.bytes }
    }

    /// A mod's folder and its cache files together (0 for a mod the snapshot does not know).
    func bytes(of rel: String) -> Int64 { mods[rel].map { $0.bytes + $0.cacheBytes } ?? 0 }

    /// What deleting the mods `rels` frees: their folders, and the cache files that only they use.
    func freed(deleting rels: Set<String>) -> (mods: Int64, cache: Int64) {
        var folders: Int64 = 0
        var taken: [Int: Int] = [:]   // cache file -> how many of its users are deleted
        for rel in rels {
            guard let m = mods[rel] else { continue }
            folders += m.bytes
            for i in m.cache { taken[i, default: 0] += 1 }
        }
        var freed: Int64 = 0
        for (i, n) in taken where i >= 0 && i < cache.count && n >= cache[i].users { freed += cache[i].bytes }
        return (folders, freed)
    }

    /// What pruning the caches frees while the mods `inUse` keep theirs: the cache files that have a user and none
    /// that is in use.
    func prunable(inUse: Set<String>) -> (files: Int, bytes: Int64) {
        var needed = Set<Int>()
        for rel in inUse { if let m = mods[rel] { needed.formUnion(m.cache) } }
        var files = 0
        var bytes: Int64 = 0
        for (i, f) in cache.enumerated() where f.users > 0 && !needed.contains(i) {
            files += 1
            bytes += f.bytes
        }
        return (files, bytes)
    }
}
