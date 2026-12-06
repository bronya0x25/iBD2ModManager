// The storage page's arithmetic (ui/Sources/ModStorage.swift) on the host: what deleting a set of mods frees, and what
// pruning the caches frees, when mods share cache files.
//   xcrun swiftc -parse-as-library regtest/modstorage_test.swift ui/Sources/ModStorage.swift -o modstorage_test
//   ./modstorage_test
import Foundation

@main
enum ModStorageTest {
    static var fails = 0

    static func check(_ ok: Bool, _ what: String, line: Int = #line) {
        if ok { print("ok   \(what)") } else { fails += 1; print("FAIL modstorage_test.swift:\(line): \(what)") }
    }

    static func main() {
        // Cache files: 0 A's own, 1 shared by A and B, 2 B's own, 3 shared by B and C, 4 C's own, 5 nobody's, 6 D's own.
        typealias F = StorageSnapshot.CacheFile
        typealias M = StorageSnapshot.Mod
        let cache = [F(bytes: 1000, users: 1), F(bytes: 4000, users: 2), F(bytes: 2000, users: 1), F(bytes: 800, users: 2),
                     F(bytes: 3000, users: 1), F(bytes: 77, users: 0), F(bytes: 10, users: 1)]
        let snap = StorageSnapshot(mods: [
            "A": M(bytes: 100, files: 3, cacheBytes: 5000, cache: [0, 1]),
            "grp/B": M(bytes: 200, files: 4, cacheBytes: 6800, cache: [1, 2, 3]),
            "C": M(bytes: 300, files: 2, cacheBytes: 3800, cache: [3, 4]),
            "D": M(bytes: 50, files: 1, cacheBytes: 10, cache: [6]),
            "E": M(bytes: 7, files: 1, cacheBytes: 0, cache: []),
        ], cache: cache)
        check(snap.modsBytes == 657 && snap.cacheBytes == 10887, "totals: \(snap.modsBytes) in mods, \(snap.cacheBytes) in caches (the file without a user counts)")
        check(snap.bytes(of: "grp/B") == 7000 && snap.bytes(of: "E") == 7 && snap.bytes(of: "nobody") == 0, "a mod with its cache files")

        var f = snap.freed(deleting: [])
        check(f.mods == 0 && f.cache == 0, "nothing deleted frees nothing")
        f = snap.freed(deleting: ["grp/B"])
        check(f.mods == 200 && f.cache == 2000, "B alone: its folder and its own page, not the two it shares (\(f.mods), \(f.cache))")
        f = snap.freed(deleting: ["grp/B", "C"])
        check(f.mods == 500 && f.cache == 2000 + 800 + 3000, "B and C: also the page they share with each other, not the one B shares with A (\(f.cache))")
        f = snap.freed(deleting: ["A", "grp/B", "C", "D", "E"])
        check(f.mods == 657 && f.cache == 10810, "every mod: every cache file that has a user (\(f.cache))")
        f = snap.freed(deleting: ["E", "nobody"])
        check(f.mods == 7 && f.cache == 0, "a mod without cache files, and one the snapshot does not know")

        var p = snap.prunable(inUse: ["A"])
        check(p.files == 4 && p.bytes == 2000 + 800 + 3000 + 10, "A in use: B's, C's and D's files go, the page A shares stays (\(p.files), \(p.bytes))")
        p = snap.prunable(inUse: ["A", "grp/B", "C", "D", "E"])
        check(p.files == 0 && p.bytes == 0, "every mod in use: nothing to prune")
        p = snap.prunable(inUse: [])
        check(p.files == 6 && p.bytes == 10810, "no mod in use: every file that has a user, never the one without (\(p.files), \(p.bytes))")
        p = snap.prunable(inUse: ["C", "nobody"])
        check(p.files == 4 && p.bytes == 1000 + 4000 + 2000 + 10, "C in use: the page B shares with C stays (\(p.bytes))")

        check(StorageSnapshot.empty.modsBytes == 0 && StorageSnapshot.empty.cacheBytes == 0 && StorageSnapshot.empty.prunable(inUse: []).files == 0, "the empty snapshot")
        check(CachePruned(pages: 2, skeletons: 3, bytes: 9).files == 5, "pruned files are pages and skeletons together")
        print(fails == 0 ? "modstorage_test: ALL OK" : "modstorage_test: \(fails) FAILED")
        exit(fails == 0 ? 0 : 1)
    }
}
