// ModHashes.swift — a content hash per mod folder, to find mods that were imported twice (Import page: "Skip importing
// duplicate mods", "Check for Duplicates").
//
// WHAT IS HASHED (ModHashes.hash)
// SHA-256 (CryptoKit) over the mod folder's regular files: the folder is walked like the core's change signature
// (bd2ml_mod_t.sig): entries starting with '.' skipped, links not followed, files directly in the folder and up to 4
// folder levels below it. The relative paths ('/'-separated, normalized to NFC so a decomposed and a precomposed
// spelling of the same name hash alike) are sorted byte-wise (UTF-8); for each file the hash is fed
// `relative path + "\0" + decimal size + "\0"` and then the file's bytes, streamed in 1 MiB chunks. Structure and
// content both count: a renamed or moved file changes the hash, file dates and the mod folder's own name do not.
//
// WHEN AND WHERE IT IS KEPT
// After every rescan (ModStore.rescan -> refresh) one pass runs on a serial utility-priority queue, one mod at a time.
// A mod is hashed only when its cached signature differs from the `sig` the core reported in this rescan (the core's
// own stat walk of the folder: names, sizes and modification times), or when it has no cache entry; entries of mods
// that are gone are dropped, except that a mod whose folder moved (a new path with the signature of an entry whose path
// is gone) takes that entry over instead of being read again. A newer rescan cancels the running pass (checked between mods and between chunks); what
// was hashed so far is kept, the rest is picked up by the new pass. Silent apart from one "hashes:" log line per
// pass. Cache: manager.db `ui.mod_hashes` (through Prefs), a JSON object rel -> "<sig hex> <sha-256 hex> <bytes>",
// written at the end of a pass and every 5 s during a long one. A mod whose hash is still pending is not compared.
// Imports hash each mod root in their staging folder (ModImporter.place) and hand the result to `record`, so an
// imported mod is never hashed a second time.
//
// Thread safety: the cache and the registry snapshot live behind one lock (the importer reads them from its
// background queue); writes to manager.db happen on the pass queue only; the progress values are main-thread state.
import Foundation
import CryptoKit

/// A mod folder's content hash (ModHashes.hash).
struct ModHash: Equatable {
    let hash: String     // SHA-256, lower-case hex
    let size: UInt64     // bytes of the hashed files
    let files: Int
}

final class ModHashes: @unchecked Sendable {
    static let shared = ModHashes()

    struct Entry: Equatable {
        var sig: UInt64
        var hash: String
        var size: UInt64
    }

    /// Folder levels below the mod folder that are hashed (the core's signature walk goes as deep).
    static let maxDepth = 4
    static let chunkSize = 1 << 20
    private static let saveInterval: TimeInterval = 5

    private struct Cancelled: Error {}

    private let lock = NSLock()
    private var cache: [String: Entry] = [:]          // rel -> entry (manager.db `ui.mod_hashes`)
    private var current: [String: UInt64] = [:]       // registry rel -> sig, as of the latest refresh
    private var generation = 0
    private let queue = DispatchQueue(label: "bd2ml.mod-hashes", qos: .utility)

    /// A pass is running (main-thread state, for the Import page's progress row).
    @MainActor private(set) var running = false
    @MainActor private(set) var done = 0
    @MainActor private(set) var total = 0
    /// Passes finished since launch (the Import page waits for the one its check started).
    @MainActor private(set) var finishedPasses = 0

    private init() {
        cache = Self.load()
    }

    // MARK: the hash

    /// Hashes one mod folder (definition in the file header). `cancelled` is polled between files and chunks.
    /// [any thread]
    static func hash(folder: URL, cancelled: () -> Bool = { false }) throws -> ModHash {
        let fm = FileManager.default
        var files: [(rel: String, key: [UInt8], path: String, size: UInt64)] = []
        func walk(_ dir: String, _ prefix: String, _ depth: Int) {
            guard let names = try? fm.contentsOfDirectory(atPath: dir) else { return }
            for n in names where !n.hasPrefix(".") {
                let full = (dir as NSString).appendingPathComponent(n)
                guard let a = try? fm.attributesOfItem(atPath: full), let t = a[.type] as? FileAttributeType else { continue }
                let rel = prefix.isEmpty ? n : prefix + "/" + n
                if t == .typeDirectory {
                    if depth < maxDepth { walk(full, rel, depth + 1) }
                } else if t == .typeRegular {
                    let canonical = rel.precomposedStringWithCanonicalMapping
                    files.append((canonical, Array(canonical.utf8), full, (a[.size] as? NSNumber)?.uint64Value ?? 0))
                }
            }
        }
        walk(folder.path, "", 0)
        files.sort { $0.key.lexicographicallyPrecedes($1.key) }
        var sha = SHA256()
        var bytes: UInt64 = 0
        for f in files {
            if cancelled() { throw Cancelled() }
            sha.update(data: Data((f.rel + "\0" + String(f.size) + "\0").utf8))
            guard let h = FileHandle(forReadingAtPath: f.path) else { throw CocoaError(.fileReadNoPermission) }
            defer { try? h.close() }
            while true {
                let chunk: Data? = try autoreleasepool { try h.read(upToCount: chunkSize) }
                guard let d = chunk, !d.isEmpty else { break }
                sha.update(data: d)
                if cancelled() { throw Cancelled() }
            }
            bytes &+= f.size
        }
        let hex = sha.finalize().map { String(format: "%02x", $0) }.joined()
        return ModHash(hash: hex, size: bytes, files: files.count)
    }

    // MARK: queries [any thread]

    /// hash -> rels of the installed mods whose hash is current (signature unchanged since it was computed).
    func installedIndex() -> [String: [String]] {
        lock.lock()
        defer { lock.unlock() }
        var index: [String: [String]] = [:]
        for (rel, sig) in current {
            if let e = cache[rel], e.sig == sig { index[e.hash, default: []].append(rel) }
        }
        return index.mapValues { $0.sorted { $0.localizedStandardCompare($1) == .orderedAscending } }
    }

    /// Groups of two or more installed mods with the same current hash, each sorted by path; groups by first path.
    func duplicateGroups() -> [[String]] {
        installedIndex().values.filter { $0.count >= 2 }
            .sorted { $0[0].localizedStandardCompare($1[0]) == .orderedAscending }
    }

    func entry(_ rel: String) -> Entry? {
        lock.lock()
        defer { lock.unlock() }
        return cache[rel]
    }

    // MARK: updates

    /// Starts a pass for the registry the store just read (ModStore.rescan). Cancels a running one. [main]
    @MainActor func refresh(_ mods: [ModEntry]) {
        let list = mods.map { (rel: $0.rel, folder: $0.folder, sig: $0.sig) }
        lock.lock()
        generation += 1
        let gen = generation
        current = Dictionary(list.map { ($0.rel, $0.sig) }, uniquingKeysWith: { a, _ in a })
        lock.unlock()
        running = true
        done = 0
        total = 0
        ModStore.shared.hashesChanged()
        queue.async { self.pass(list, gen) }
    }

    /// Hashes computed by an import (ModStore.didImport), with the signature the core reported for each folder. [main]
    @MainActor func record(_ items: [(rel: String, sig: UInt64, hash: ModHash)]) {
        guard !items.isEmpty else { return }
        lock.lock()
        for i in items {
            cache[i.rel] = Entry(sig: i.sig, hash: i.hash.hash, size: i.hash.size)
            current[i.rel] = i.sig
        }
        lock.unlock()
        queue.async { self.save() }
    }

    // MARK: the pass (serial queue)

    private func isCancelled(_ gen: Int) -> Bool {
        lock.lock()
        defer { lock.unlock() }
        return gen != generation
    }

    private func pass(_ list: [(rel: String, folder: String, sig: UInt64)], _ gen: Int) {
        let start = Date()
        lock.lock()
        guard gen == generation else { lock.unlock(); return }   // superseded before it started
        let live = Set(list.map { $0.rel })
        let count = cache.count
        // a folder that was moved or renamed brings its hash along: its signature (the names, sizes and dates of its
        // files) is the one the hash was made for, which is all an entry at an unchanged path is trusted on as well
        var gone: [UInt64: Entry] = [:]
        for (rel, e) in cache where !live.contains(rel) { gone[e.sig] = e }
        cache = cache.filter { live.contains($0.key) }
        var dirty = cache.count != count
        var carried = 0
        for m in list where cache[m.rel]?.sig != m.sig {
            guard let e = gone[m.sig] else { continue }
            cache[m.rel] = e
            carried += 1
            dirty = true
        }
        let stale = list.filter { cache[$0.rel]?.sig != $0.sig }
        lock.unlock()
        publish(done: 0, total: stale.count, gen)
        var hashed = 0, failed = 0, cancelled = false
        var lastSave = Date()
        var lastPublish = Date()
        for (i, m) in stale.enumerated() {
            if isCancelled(gen) { cancelled = true; break }
            do {
                let h = try Self.hash(folder: URL(fileURLWithPath: m.folder, isDirectory: true)) { self.isCancelled(gen) }
                lock.lock()
                cache[m.rel] = Entry(sig: m.sig, hash: h.hash, size: h.size)
                lock.unlock()
                hashed += 1
                dirty = true
            } catch is Cancelled {
                cancelled = true
                break
            } catch {
                failed += 1
                Core.log(.mods, "hashes: '\(m.rel)': unreadable: \(Core.describe(error))", level: .warning)
            }
            if Date().timeIntervalSince(lastPublish) > 0.1 || i == stale.count - 1 {
                publish(done: i + 1, total: stale.count, gen)
                lastPublish = Date()
            }
            if dirty && Date().timeIntervalSince(lastSave) > Self.saveInterval {
                save()
                dirty = false
                lastSave = Date()
            }
        }
        if dirty { save() }
        let ms = Int(Date().timeIntervalSince(start) * 1000)
        let left = stale.count - hashed - failed
        if hashed + failed + carried > 0 || cancelled {   // a pass that found nothing to do (every panel open) stays quiet
            Core.log(.mods, "hashes: \(hashed) rehashed, \(list.count - stale.count - carried) unchanged"
                     + (carried > 0 ? ", \(carried) moved (hash kept)" : "")
                     + (failed > 0 ? ", \(failed) unreadable" : "")
                     + (cancelled ? ", \(left) left for the next pass (superseded)" : "") + " (\(ms) ms)")
        }
        DispatchQueue.main.async {
            MainActor.assumeIsolated {
                let s = ModHashes.shared
                guard !s.isCancelled(gen) else { return }
                s.running = false
                s.finishedPasses += 1
                ModStore.shared.hashesChanged()
            }
        }
    }

    private func publish(done d: Int, total t: Int, _ gen: Int) {
        DispatchQueue.main.async {
            MainActor.assumeIsolated {
                let s = ModHashes.shared
                guard !s.isCancelled(gen) else { return }
                s.done = d
                s.total = t
                ModStore.shared.hashesChanged()
            }
        }
    }

    // MARK: manager.db `ui.mod_hashes`

    private static func load() -> [String: Entry] {
        guard let s = Prefs.string(UIPrefs.modHashes), let d = s.data(using: .utf8),
              let obj = try? JSONSerialization.jsonObject(with: d) as? [String: String] else { return [:] }
        var out: [String: Entry] = [:]
        for (rel, v) in obj {
            let p = v.split(separator: " ")
            guard p.count == 3, let sig = UInt64(p[0], radix: 16), p[1].count == 64, let size = UInt64(p[2]) else { continue }
            out[rel] = Entry(sig: sig, hash: String(p[1]), size: size)
        }
        return out
    }

    /// On the pass queue only, so writes never overtake each other.
    private func save() {
        lock.lock()
        let snapshot = cache
        lock.unlock()
        var obj: [String: String] = [:]
        obj.reserveCapacity(snapshot.count)
        for (rel, e) in snapshot { obj[rel] = String(e.sig, radix: 16) + " " + e.hash + " " + String(e.size) }
        guard let d = try? JSONSerialization.data(withJSONObject: obj, options: [.sortedKeys]),
              let s = String(data: d, encoding: .utf8) else { return }
        Prefs.set(UIPrefs.modHashes, obj.isEmpty ? nil : s)
    }
}
