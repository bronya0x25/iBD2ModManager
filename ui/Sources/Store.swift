// Store.swift — the only place that talks to the core's C API (core/bd2ml.h), plus the store the UIKit pages observe
// (ModStore.observe: one coalesced StoreChange per main-loop turn, so a page rebuilds once after a core call).
//
// Threading: bd2ml_rescan/list_mods/set_enabled/restore/seen_assets/set_paused must run on the Unity main thread, which
// on iOS and Mac Catalyst is the UIKit main thread. ModStore is @MainActor, so every call below happens there (between
// Unity frames). Functions marked [any thread] in the header (paths, status, health, log, disabled marker, prefs) are
// also used from the importer's background queue. Nothing here calls Unity or IL2CPP directly.
//
// Manager state lives in the core's SQLite file (<Documents>/manager.db): switched-off mods and the UI's own
// preferences (Prefs, bd2ml_pref_get/set; values of any length, e.g. ModWatch's remembered mod list). The UI keeps
// nothing in UserDefaults except reading the preview hosts' route key (PanelRoute).
//
// Toasts: ModStore.show() draws inside the panel while it is open and hands the text to the overlay's bottom toast
// (OverlayManager.showToast) while it is closed, so results of background work (Open-in imports, the automatic
// rescan, an import that finishes after the panel was closed) are seen either way.
//
// After every rescan two background passes run on the utility queue, each publishing only its newest result: the
// per-mod file checks (`issues`, reads atlas files) and the "Unable to Load" list of the mods folder (`unusable`,
// ModsFolderScan: listings and stats only). After every rescan the content hashes of changed mods are
// recomputed (ModHashes, its own utility queue) and the import history drops entries of removed mods (ImportHistory).
// When the last running import ends, ModWatch checks mods/ for archives to unpack (ArchiveSweep, ModsFolder.swift).
//
// Imports end in didImport: one core rescan, then the imported mods become the variants in use for their targets (the
// targets' other variants off in one call, the new ones on in one more: a constant number of manager.db writes and
// rescans per import, however many mods it brought), their hashes are recorded and the history gets one entry each.
import Foundation
import UIKit
import CBD2ML

// MARK: - C API wrapper

/// An error with an English text for the log (the user sees the localized errorDescription).
protocol LogDescribable { var logDescription: String { get } }

enum Core {
    static var baseDir: String { path(bd2ml_base_dir()) }
    static var modsDir: String { path(bd2ml_mods_dir()) }
    static var logPath: String { path(bd2ml_log_path()) }

    private static func path(_ p: UnsafePointer<CChar>?) -> String {
        guard let p = p else { return NSHomeDirectory() + "/Documents" }
        return String(cString: p)
    }

    /// [any thread]
    static func status() -> LoaderStatus {
        var s = bd2ml_status_t()
        bd2ml_get_status(&s)
        return LoaderStatus(s)
    }

    /// [any thread] appends one line to bd2modloader.log in `area` (bd2ml_log_area, API 16): English,
    /// subject first (a mod as `<target> '<rel>'`, a file or archive in quotes, a setting, or an event word), one event
    /// per line. `.warning`: something was skipped, could not be done or fell back; `.error`: something the user asked
    /// for or expects did not happen. The Logs page marks both and can show only them.
    static func log(_ area: LogArea, _ message: String, level: LogLevel = .info) {
        area.rawValue.withCString { a in message.withCString { bd2ml_log_area(level.rawValue, a, $0) } }
    }

    /// An error as the log wants it: English (`LogDescribable`, or the POSIX text where the system has one) and the
    /// error's domain and code, never a path of the container.
    static func describe(_ error: Error) -> String {
        if let e = error as? LogDescribable { return e.logDescription }
        let ns = error as NSError
        var text: String
        if ns.domain == NSPOSIXErrorDomain, let c = strerror(Int32(ns.code)) {
            text = String(cString: c)
        } else if let u = ns.userInfo[NSUnderlyingErrorKey] as? NSError, u.domain == NSPOSIXErrorDomain, let c = strerror(Int32(u.code)) {
            text = String(cString: c)
        } else if ns.domain == NSCocoaErrorDomain, let t = cocoaText[ns.code] {
            text = t
        } else {
            text = ns.localizedDescription
        }
        if let home = ProcessInfo.processInfo.environment["HOME"], !home.isEmpty { text = text.replacingOccurrences(of: home, with: "~") }
        return "\(text) (\(ns.domain) \(ns.code))"
    }

    /// A path as the log writes it (as the core's bd2_rel_of does): relative to Documents ("mods/Pack/char000101"),
    /// else with the home folder as "~" — never the container path (it carries the user name or the container id).
    static func logPath(_ path: String) -> String {
        let base = URL(fileURLWithPath: baseDir).standardizedFileURL.path
        let p = URL(fileURLWithPath: path).standardizedFileURL.path
        if p.hasPrefix(base + "/") { return String(p.dropFirst(base.count + 1)) }
        if p == base { return "Documents" }
        if let home = ProcessInfo.processInfo.environment["HOME"], !home.isEmpty, p.hasPrefix(home) { return "~" + p.dropFirst(home.count) }
        return p
    }

    /// English texts for the Cocoa file errors the manager meets (the system's own text is in the system language).
    private static let cocoaText: [Int: String] = [
        NSFileNoSuchFileError: "no such file", NSFileReadNoSuchFileError: "no such file",
        NSFileReadNoPermissionError: "no permission to read", NSFileWriteNoPermissionError: "no permission to write",
        NSFileWriteOutOfSpaceError: "the disk is full", NSFileWriteFileExistsError: "a file of that name exists",
        NSFileReadCorruptFileError: "the file is damaged", NSFileReadTooLargeError: "the file is too large",
        NSFileWriteVolumeReadOnlyError: "the volume is read-only", NSFileLockingError: "the file is locked",
        NSFileReadUnknownError: "cannot read", NSFileWriteUnknownError: "cannot write",
    ]

    /// [any thread] last `maxBytes` of the log (0 = all, capped at 4 MiB by the core)
    static func logTail(maxBytes: Int) -> String {
        CText.take(bd2ml_log_tail(maxBytes))
    }

    /// [any thread] multi-line diagnostics from the core
    static func statusDetail() -> String { CText.take(bd2ml_status_detail()) }
    static var buildId: String { String(cString: bd2ml_build_id()) }

    /// [any thread] headline state and memory figures (one bd2ml_health call; the preview hosts' sample figures when
    /// BD2UI_PREVIEW_MEMORY asks for them)
    static func health() -> (LoaderHealth, MemoryInfo) {
        var h = bd2ml_health_t()
        bd2ml_health(&h)
        if let p = MemoryInfo.preview { return (LoaderHealth(h), p) }
        var m = MemoryInfo(h)
        m.history = memoryHistory()
        m.history.margin = Float(m.marginMB)
        return (LoaderHealth(h), m)
    }

    /// [any thread] the footprint and memory limit over the last hour and the memory events (bd2ml_memory_history, API 21)
    static func memoryHistory() -> MemoryHistory {
        var samples = [bd2ml_mem_sample_t](repeating: bd2ml_mem_sample_t(), count: MemoryHistory.maxSamples)
        var events = [bd2ml_mem_event_t](repeating: bd2ml_mem_event_t(), count: MemoryHistory.maxEvents)
        var ne: Int32 = 0
        var now: Double = 0
        let n = Int(bd2ml_memory_history(&samples, Int32(MemoryHistory.maxSamples), &events, Int32(MemoryHistory.maxEvents), &ne, &now))
        var h = MemoryHistory()
        h.now = now
        h.samples = samples.prefix(max(0, n)).map {
            MemoryHistory.Sample(t: $0.t, footprint: $0.footprint_mb, mods: $0.mods_mb, limit: $0.limit_mb, evicted: $0.evicted_mb)
        }
        h.events = events.prefix(max(0, Int(ne))).compactMap { e in
            MemoryHistory.Kind(rawValue: Int(e.kind)).map { MemoryHistory.Event(t: e.t, kind: $0, footprint: e.footprint_mb) }
        }
        return h
    }

    /// [any thread] the bake pass running in the core, if any: a few atomic loads (API 12)
    static func background() -> BackgroundWork {
        var done: Int32 = 0, total: Int32 = 0
        let running = bd2ml_background(&done, &total, nil, 0) != 0   // the phase label is not needed
        return BackgroundWork(running: running, done: Int(done), total: Int(total))
    }

    /// [any thread] asks the core for an object census (<base>/memory_census.txt) on the next frame (API 11)
    static func memoryCensus() { bd2ml_memory_census() }

    /// [any thread] censuses completed so far; it grows once memory_census.txt has been written (API 15)
    static var memoryCensusCount: UInt32 { bd2ml_memory_census_count() }

    /// [any thread] the game's own language, once the core has learned it at a lobby (remembered between launches,
    /// API 15); nil before that and in the preview hosts
    static var gameLanguage: NameLanguage? {
        guard let p = bd2ml_game_language() else { return nil }
        return NameLanguage(rawValue: String(cString: p))
    }

    /// [any thread]
    static var isPaused: Bool { bd2ml_is_paused() }
    /// [any thread] the user agreement (API 20) is not accepted yet: the core holds every mod, as under Pause
    static var agreementPending: Bool { bd2ml_agreement_pending() }
    /// [any thread] stores the acceptance in manager.db and releases the hold; false when the write failed (the hold
    /// stays)
    static func acceptAgreement() -> Bool { bd2ml_agreement_accept() }

    /// [any thread; slow: lists every mod folder and both caches] what the mods and the cache files made from them
    /// take on disk (API 25). nil when the core could not make the list. The preview hosts' made-up cache files when
    /// BD2UI_PREVIEW_STORAGE asks for them (StorageSnapshot.previewCache).
    static func storageScan() -> StorageSnapshot? {
        guard let p = bd2ml_storage_scan() else { return nil }
        defer { bd2ml_storage_free(p) }
        let s = p.pointee
        var cache: [StorageSnapshot.CacheFile] = []
        if let files = s.cache, s.n_cache > 0 {
            cache.reserveCapacity(Int(s.n_cache))
            for i in 0..<Int(s.n_cache) { cache.append(StorageSnapshot.CacheFile(bytes: files[i].bytes, users: Int(files[i].users))) }
        }
        var mods: [String: StorageSnapshot.Mod] = [:]
        if let list = s.mods, s.n_mods > 0 {
            for i in 0..<Int(s.n_mods) {
                var m = list[i]
                let first = Int(m.cache_first), n = Int(m.cache_n)
                var mine: [Int] = []
                if let uses = s.uses, n > 0, first >= 0, first + n <= Int(s.n_uses) { mine = (first..<first + n).map { Int(uses[$0]) } }
                mods[CText.string(&m.rel)] = StorageSnapshot.Mod(bytes: m.bytes, files: Int(m.files), cacheBytes: m.cache_bytes, cache: mine)
            }
        }
        return StorageSnapshot.previewCache(StorageSnapshot(mods: mods, cache: cache))
    }

    /// [any thread] deletes the cache files of every mod that is not in use (API 25). A file a mod in use has too
    /// stays. nil when the core could not read the mods folder or its list of baked pages (nothing is deleted then).
    static func pruneUnusedCache() -> CachePruned? {
        var r = bd2ml_cache_pruned_t()
        guard bd2ml_cache_prune_unused(&r) else { return nil }
        return CachePruned(pages: Int(r.pages), skeletons: Int(r.skels), bytes: r.bytes)
    }

    /// [any thread] deletes the cache files of mods whose folders were just deleted (API 25): `rels` are their
    /// ModEntry.rel. A folder that is still there loses nothing, and a file another mod has too stays. nil as above.
    static func dropCache(ofDeleted rels: [String]) -> CachePruned? {
        guard !rels.isEmpty else { return CachePruned(pages: 0, skeletons: 0, bytes: 0) }
        let cs = rels.map { strdup($0) }
        defer { cs.forEach { free($0) } }
        let ptrs: [UnsafePointer<CChar>?] = cs.map { $0.map { UnsafePointer($0) } }
        var r = bd2ml_cache_pruned_t()
        guard ptrs.withUnsafeBufferPointer({ bd2ml_cache_drop_deleted($0.baseAddress, Int32($0.count), &r) }) else { return nil }
        return CachePruned(pages: Int(r.pages), skeletons: Int(r.skels), bytes: r.bytes)
    }

    // ---- main thread only ----

    @MainActor static func rescan() -> Int { Int(bd2ml_rescan()) }

    @MainActor static func listMods() -> [ModEntry] {
        var cap = 128
        while true {
            var buf = [bd2ml_mod_t](repeating: bd2ml_mod_t(), count: cap)
            let total = Int(buf.withUnsafeMutableBufferPointer { bd2ml_list_mods($0.baseAddress, Int32(cap)) })
            if total <= cap { return buf.prefix(max(0, total)).map(ModEntry.init) }
            cap = total + 16   // registry grew past the buffer; retry with room to spare
        }
    }

    /// `rel` must be the core's own string (ModEntry.rel), never one built in Swift: see ModStore.coreRel.
    @MainActor @discardableResult static func setEnabled(rel: String, _ on: Bool) -> Bool {
        rel.withCString { bd2ml_set_enabled($0, on) }
    }

    /// Several mods with one manager.db write and one rescan. Returns how many changed, -1 when the state could not be
    /// written (nothing changed).
    @MainActor @discardableResult static func setEnabled(rels: [String], _ on: Bool) -> Int {
        guard !rels.isEmpty else { return 0 }
        let cs = rels.map { strdup($0) }
        defer { cs.forEach { free($0) } }
        let ptrs: [UnsafePointer<CChar>?] = cs.map { $0.map { UnsafePointer($0) } }
        return Int(ptrs.withUnsafeBufferPointer { bd2ml_set_enabled_many($0.baseAddress, Int32($0.count), on) })
    }

    /// Folders that were just put into mods/ come in switched off (API 25): they are written to the switched-off list
    /// before the scan sees them, so none is in use even for a moment. `rels` may be names built in Swift (the core
    /// finds the stored name itself) and need not be registered yet. One rescan. Returns how many were added, -1 when
    /// manager.db could not be written.
    @MainActor @discardableResult static func addOff(rels: [String]) -> Int {
        guard !rels.isEmpty else { return 0 }
        let cs = rels.map { strdup($0) }
        defer { cs.forEach { free($0) } }
        let ptrs: [UnsafePointer<CChar>?] = cs.map { $0.map { UnsafePointer($0) } }
        return Int(ptrs.withUnsafeBufferPointer { bd2ml_add_off($0.baseAddress, Int32($0.count)) })
    }

    /// Frees Unity objects of mods that were reloaded, removed, disabled or shadowed (UnloadUnusedAssets).
    @MainActor @discardableResult static func releaseUnused() -> Int { Int(bd2ml_release_unused()) }

    /// Restores the vanilla data of every asset replaced by `name` (used right before the active owner of a name is
    /// switched off or deleted, so the toast can say how many came back; the core's rescan would do it as well).
    @MainActor @discardableResult static func restore(name: String) -> Int {
        Int(name.withCString { bd2ml_restore($0) })
    }

    /// Pausing also restores every replaced asset; returns that count.
    @MainActor @discardableResult static func setPaused(_ on: Bool) -> Int { Int(bd2ml_set_paused(on)) }

    /// Picks one variant of a target: enables `rel`, disables every other enabled mod with the same target name (one
    /// manager.db write, one rescan). Returns how many entries changed, -1 when the state could not be written, -2 when
    /// `rel` is unknown. `rel` must be the core's own string (ModEntry.rel).
    @MainActor @discardableResult static func choose(rel: String) -> Int {
        Int(rel.withCString { bd2ml_choose($0) })
    }

    @MainActor static func seenAssets() -> [SeenAsset] {
        let text = CText.take(bd2ml_seen_assets())
        return text.split(separator: "\n").compactMap { line in
            let parts = line.split(separator: "\t", maxSplits: 1, omittingEmptySubsequences: false)
            guard let n = parts.first, !n.isEmpty else { return nil }
            return SeenAsset(name: String(n), mod: parts.count > 1 ? String(parts[1]) : "")
        }
    }

    // ---- live preview (API 18, playback 19; LivePreview.swift, UI/LivePreviewView.swift) [any thread: they queue or copy] ----

    /// A preview of `rel` (the core's own string) rendered by the game into a `width` x `height` pixel texture; the
    /// handle names it in the calls below.
    static func previewStart(rel: String, width: Int, height: Int) -> Int32 {
        rel.withCString { bd2ml_preview_start($0, Int32(clamping: width), Int32(clamping: height)) }
    }
    static func previewResize(_ handle: Int32, width: Int, height: Int) {
        bd2ml_preview_resize(handle, Int32(clamping: width), Int32(clamping: height))
    }
    /// Zoom (1…8) around a centre in the fitted frame (0…1, top-left origin); the game renders that part.
    static func previewView(_ handle: Int32, zoom: CGFloat, center: CGPoint) {
        bd2ml_preview_view(handle, Float(zoom), Float(center.x), Float(center.y))
    }
    static func previewStop(_ handle: Int32) { bd2ml_preview_stop(handle) }
    static func previewStatus(_ handle: Int32) -> PreviewStatus? {
        var s = bd2ml_preview_status_t()
        guard handle > 0, bd2ml_preview_status(handle, &s) else { return nil }
        return PreviewStatus(s)
    }
    /// LIVE + Metal: the render texture's id<MTLTexture> (not retained: wrap it at once) and its generation.
    static func previewTexture(_ handle: Int32) -> (pointer: UnsafeMutableRawPointer, width: Int, height: Int, generation: UInt32)? {
        var p: UnsafeMutableRawPointer?
        var w: Int32 = 0, h: Int32 = 0
        var g: UInt32 = 0
        guard bd2ml_preview_texture(handle, &p, &w, &h, &g), let ptr = p else { return nil }
        return (ptr, Int(w), Int(h), g)
    }
    /// The fallback's last read-back frame (RGBA8, rows top-down) into `buffer`: 1 copied (frame, width, height set),
    /// 0 nothing newer than `frame`, -2 buffer too small (width, height set), -1 not live.
    static func previewPixels(_ handle: Int32, into buffer: UnsafeMutableRawPointer?, capacity: Int, frame: inout UInt32,
                              width: inout Int, height: inout Int) -> Int {
        var w: Int32 = 0, h: Int32 = 0
        let rc = bd2ml_preview_pixels(handle, buffer, capacity, &w, &h, &frame)
        if rc == 1 || rc == -2 { width = Int(w); height = Int(h) }
        return Int(rc)
    }
    /// The skeleton's animations (names and lengths in seconds); empty until the core has read the list.
    static func previewAnimations(_ handle: Int32) -> [PreviewAnimation] {
        guard handle > 0 else { return [] }
        var buf = [bd2ml_preview_anim_t](repeating: bd2ml_preview_anim_t(), count: 64)
        let n = Int(bd2ml_preview_animations(handle, &buf, Int32(buf.count)))
        return (0..<min(n, buf.count)).map { i in
            var a = buf[i]
            return PreviewAnimation(name: CText.string(&a.name), duration: Double(a.duration))
        }.filter { !$0.name.isEmpty }
    }
    /// Loop `name` from its start ("" = the setup pose).
    static func previewAnimation(_ handle: Int32, name: String) { name.withCString { bd2ml_preview_animation(handle, $0) } }
    static func previewPause(_ handle: Int32, _ paused: Bool) { bd2ml_preview_pause(handle, paused) }
    static func previewSeek(_ handle: Int32, seconds: Double) { bd2ml_preview_seek(handle, Float(seconds)) }
    /// The playhead as of the game's last frame; nil unless live with a working timeline.
    static func previewTime(_ handle: Int32) -> (time: Double, duration: Double, paused: Bool)? {
        var t: Float = 0, d: Float = 0
        var p = false
        guard handle > 0, bd2ml_preview_time(handle, &t, &d, &p) else { return nil }
        return (Double(t), Double(d), p)
    }
}

// MARK: - Preferences (manager.db)

/// Manager preferences in the core's state (manager.db, table `settings`) through bd2ml_pref_get/set. A key is read
/// from the core once and then served from memory (only the UI writes these keys). [any thread]
enum Prefs {
    private final class Cache: @unchecked Sendable {
        let lock = NSLock()
        var values: [String: String?] = [:]
    }
    private static let cache = Cache()

    /// Largest value read back. bd2ml_pref_get has no length query and cuts silently, so a value that fills the
    /// buffer is read again with a larger one.
    private static let maxValueBytes = 16 << 20

    static func string(_ key: String) -> String? {
        cache.lock.lock()
        defer { cache.lock.unlock() }
        if let v = cache.values[key] { return v }
        var cap = 512
        var v: String?
        while true {
            var buf = [CChar](repeating: 0, count: cap)
            let n = cap
            guard key.withCString({ bd2ml_pref_get($0, &buf, n) }) else { v = nil; break }
            let len = buf.firstIndex(of: 0) ?? n
            if len < n - 1 || n >= maxValueBytes {
                v = String(cString: buf)
                break
            }
            cap = n * 8
        }
        cache.values[key] = .some(v)
        return v
    }

    /// nil deletes the key. On a failed write the value still applies for this session (and the log says why).
    @discardableResult static func set(_ key: String, _ value: String?) -> Bool {
        cache.lock.lock()
        defer { cache.lock.unlock() }
        if let cur = cache.values[key], cur == value { return true }
        cache.values[key] = .some(value)
        let ok: Bool
        if let v = value {
            ok = key.withCString { k in v.withCString { bd2ml_pref_set(k, $0) } }
        } else {
            ok = key.withCString { bd2ml_pref_set($0, nil) }
        }
        if !ok { Core.log(.ui, "settings: '\(key)' not saved to manager.db", level: .error) }
        return ok
    }

    static func bool(_ key: String, default d: Bool) -> Bool {
        guard let v = string(key) else { return d }
        return v == "1" || v == "true"
    }

    static func set(_ key: String, bool: Bool) { set(key, bool ? "1" : "0") }

    static func double(_ key: String) -> Double? { string(key).flatMap(Double.init) }

    static func set(_ key: String, double: Double?) { set(key, double.map { String($0) }) }
}

// MARK: - Store

/// What changed since the last notification (pages rebuild only what depends on it).
struct StoreChange: OptionSet {
    let rawValue: Int
    static let mods = StoreChange(rawValue: 1 << 0)
    static let status = StoreChange(rawValue: 1 << 1)
    static let seen = StoreChange(rawValue: 1 << 2)
    static let log = StoreChange(rawValue: 1 << 3)
    static let issues = StoreChange(rawValue: 1 << 4)
    static let toast = StoreChange(rawValue: 1 << 5)
    static let panel = StoreChange(rawValue: 1 << 6)
    static let detail = StoreChange(rawValue: 1 << 7)
    static let language = StoreChange(rawValue: 1 << 8)
    /// State summarised by an extension page's row changed (ExtensionPages; Settings rebuilds its rows).
    static let extensions = StoreChange(rawValue: 1 << 9)
    /// The "Unable to Load" list (ModStore.unusable).
    static let unusable = StoreChange(rawValue: 1 << 10)
    /// Content-hash progress or results (ModHashes).
    static let hashes = StoreChange(rawValue: 1 << 11)
    /// The import history (ImportHistory).
    static let importLog = StoreChange(rawValue: 1 << 12)
    /// A character icon arrived from the game (CharIcons).
    static let icons = StoreChange(rawValue: 1 << 13)
    /// The character database was replaced (ModStore.characters: the game's data arrived, or the files changed).
    static let characters = StoreChange(rawValue: 1 << 14)
    /// The game's character-data build started, finished or became unavailable (CharacterSync.state).
    static let characterSync = StoreChange(rawValue: 1 << 15)
    /// The memory figures changed (ModStore.memory: Settings > Memory, the Status row).
    static let memory = StoreChange(rawValue: 1 << 16)
    /// The language choice changed without changing the language in use (Automatic ⇄ the same language picked by
    /// hand): the Language page and the Settings row follow, nothing is rebuilt.
    static let languageChoice = StoreChange(rawValue: 1 << 17)
    /// What the update check knows changed: a newer version appeared or went (UpdateCheck; Settings' rows follow).
    static let update = StoreChange(rawValue: 1 << 18)
    /// The sizes of the mods and their caches were read again, or a deletion on the storage page started or ended
    /// (ModStore.storage, storageScanning, storageBusy).
    static let storage = StoreChange(rawValue: 1 << 19)
}

/// What ModStore.didImport did beyond registering the folders.
struct ImportOutcome {
    struct Switch {
        let target: String
        let rel: String        // the imported variant now in use
        let now: String        // its folder name
        let before: String     // the folder name of the variant that was in use before
    }
    /// Imported rels the core did not find or could not switch on.
    var notEnabled: [String] = []
    /// Targets whose variant in use was another folder before this import.
    var switched: [Switch] = []

    /// "now in use for char000101, replaced Old Variant" (nil when no other variant was switched off).
    var switchedText: String? {
        guard !switched.isEmpty else { return nil }
        return L.nowInUseReplaced.f(ModWatch.names(switched.map { $0.target }), ModWatch.names(switched.map { $0.before }))
    }

    func switchedText(for rels: [String]) -> String? {
        let mine = switched.filter { s in rels.contains(s.rel) }
        guard !mine.isEmpty else { return nil }
        return ImportOutcome(switched: mine).switchedText
    }
}

/// The registry grouped by target name (one target = one Spine asset / scene prefab the game loads; its mod folders
/// are the target's variants). Rebuilt whenever the registry copy changes.
struct ModCatalog {
    /// Target names in first-seen scan order.
    let names: [String]
    /// Variants per target name, in scan order (the core's "first enabled wins" order).
    let variants: [String: [ModEntry]]

    init(_ mods: [ModEntry] = []) {
        var order: [String] = []
        var by: [String: [ModEntry]] = [:]
        for m in mods {
            if by[m.name] == nil { order.append(m.name) }
            by[m.name, default: []].append(m)
        }
        names = order
        variants = by
    }

    /// The variant the core applies: enabled and not shadowed.
    func active(_ name: String) -> ModEntry? { variants[name]?.first { $0.isActive } }
    func enabledCount(_ name: String) -> Int { variants[name]?.filter { $0.enabled }.count ?? 0 }
}

@MainActor
final class ModStore {
    static let shared = ModStore()

    private(set) var mods: [ModEntry] = [] {
        didSet { catalog = ModCatalog(mods); problemCache = nil; changed(.mods) }
    }
    private(set) var catalog = ModCatalog()
    private(set) var status = LoaderStatus() { didSet { changed(.status) } }
    private(set) var health = LoaderHealth() { didSet { changed(.status) } }
    /// Footprint, mod art in memory, budget, evictions (bd2ml_health, read with `health` on every refresh).
    private(set) var memory = MemoryInfo() { didSet { changed(.memory) } }
    private(set) var seen: [SeenAsset] = [] {
        didSet { seenNames = Set(seen.map { $0.name.lowercased() }); changed(.seen) }
    }
    private var seenNames = Set<String>()
    private(set) var logLines: [String] = [] { didSet { changed(.log) } }
    private(set) var paused = false { didSet { changed(.status) } }
    private(set) var statusDetail = "" { didSet { changed(.detail) } }
    /// File problems per mod folder (missing atlas / textures / skeleton), refreshed on every rescan.
    private(set) var issues: [String: [String]] = [:] { didSet { problemCache = nil; changed(.issues) } }
    /// What the loader cannot use in mods/ (Mods tab, "Unable to Load"): files directly in it and folders without a
    /// mod at any depth, each named by its path below mods/. Refreshed on every rescan.
    private(set) var unusable: [UnusableItem] = [] { didSet { changed(.unusable) } }
    private(set) var lastRefresh = Date.distantPast
    /// False while the panel is hidden.
    private(set) var panelVisible = false { didSet { changed(.panel) } }
    /// Short transient message shown at the bottom of the panel.
    var toast: String? { didSet { changed(.toast) } }
    /// Set by the Logs page while it shows the log with auto-refresh on; the 2 s refresh then also re-reads the log.
    var logAutoRefresh = false
    /// Imports in progress (Import page, Open-in); the automatic foreground rescan waits for them (ModWatch).
    private(set) var importsRunning = 0
    /// Import batches in progress by ImportProgress id, for the floating button's ring (no page observes them).
    private var importBatches: [Int: ImportActivity] = [:]
    private var lastImportBatch = 0

    /// The character database: the game's own data in manager.db (CharacterDatabase.swift; empty until the game built
    /// it); replaced by CharacterSync when the game delivers new data.
    private(set) var characters = CharacterDB.load() { didSet { changed(.characters) } }

    private var timer: Timer?
    private var toastTimer: Timer?
    private var problemCache: Int?

    private init() {}

    // ---- observation (main thread) ----

    private final class Observer {
        weak var owner: AnyObject?
        let handler: @MainActor (StoreChange) -> Void
        init(owner: AnyObject, handler: @escaping @MainActor (StoreChange) -> Void) { self.owner = owner; self.handler = handler }
    }

    private var observers: [Observer] = []
    private var pending: StoreChange = []

    /// Calls `handler` (main thread, next main-loop turn, coalesced) while `owner` is alive.
    func observe(_ owner: AnyObject, _ handler: @escaping @MainActor (StoreChange) -> Void) {
        observers.append(Observer(owner: owner, handler: handler))
    }

    private func changed(_ c: StoreChange) {
        let idle = pending.isEmpty
        pending.formUnion(c)
        guard idle else { return }
        DispatchQueue.main.async {
            MainActor.assumeIsolated { ModStore.shared.flush() }
        }
    }

    private func flush() {
        let c = pending
        pending = []
        guard !c.isEmpty else { return }
        observers.removeAll { $0.owner == nil }
        for o in observers where o.owner != nil { o.handler(c) }
    }

    // ---- preferences shared by several pages ----

    /// The manager's language: UI text and character / costume names (Strings.swift).
    var language: NameLanguage { L10n.language }

    /// Persists `ui.language` (nil = Automatic: the key is deleted); the panel rebuilds its pages when the language
    /// in use changes (PanelViewController), and the Language page follows the choice either way.
    func setLanguage(_ l: NameLanguage?) {
        guard l != L10n.choice else { return }
        let before = language
        L10n.set(l)
        Core.log(.ui, "settings: ui.language = \(l?.rawValue ?? "automatic (\(language.rawValue), from the \(L10n.automaticSource))")")
        if language != before {
            inspectFiles()   // file-issue texts are made in the language of the moment
            changed(.language)
        } else {
            changed(.languageChoice)
        }
    }

    /// Automatic follows the game's language, which the core learns at the lobby (the first launch) or remembers: when
    /// the language Automatic stands for changed, the pages are rebuilt in it. Cheap; part of every refresh.
    private func followAutomaticLanguage() {
        let before = language
        guard L10n.refreshAutomatic() else { return }
        Core.log(.ui, "settings: ui.language automatic: \(before.rawValue) -> \(language.rawValue) (from the \(L10n.automaticSource))")
        inspectFiles()
        changed(.language)
    }

    /// What the Mods tab's notice shows, from the core's health and the session switch.
    var state: LoaderState {
        switch health.state {
        case .failed: return .failed
        case .partial: return paused ? .paused : .hooksFailed
        case .active: return paused ? .paused : .active
        case .waiting: return .waiting
        }
    }

    // ---- lifecycle (driven by OverlayManager) ----

    func panelDidAppear() {
        panelVisible = true
        LivePreview.shared.setPanelVisible(true)
        rescan(silent: true)
        reloadLog()
        timer?.invalidate()
        let t = Timer(timeInterval: 2.0, repeats: true) { _ in
            MainActor.assumeIsolated { ModStore.shared.periodicRefresh() }
        }
        RunLoop.main.add(t, forMode: .common)
        timer = t
    }

    func panelDidDisappear() {
        panelVisible = false
        LivePreview.shared.setPanelVisible(false)   // the core destroys the preview's objects on the next frame
        timer?.invalidate()
        timer = nil
        // Once the panel is gone (nothing of ours on screen, dismissal animation done), let the core free the object
        // sets of mods that were reloaded, removed or switched off while it was open. It causes one short hitch at most.
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.4) {
            MainActor.assumeIsolated {
                guard !ModStore.shared.panelVisible else { return }
                Core.releaseUnused()
            }
        }
    }

    private func periodicRefresh() {
        guard panelVisible else { return }
        refresh()
        if logAutoRefresh { reloadLog() }
    }

    // ---- reads ----

    /// Cheap: status + registry copy, no disk scan.
    func refresh() {
        followAutomaticLanguage()
        let s = Core.status()
        if s != status { status = s }
        let (h, mem) = Core.health()
        if h != health { health = h }
        if mem != memory { memory = mem }
        let list = Core.listMods()
        if list != mods { mods = list }
        let p = Core.isPaused
        if p != paused { paused = p }
        let seenNow = Core.seenAssets()
        if seenNow != seen { seen = seenNow }
        lastRefresh = Date()
    }

    func rescan(silent: Bool = false) {
        let n = Core.rescan()
        refresh()
        inspectFiles()
        refreshUnusable()
        ModHashes.shared.refresh(mods)
        if ImportHistory.shared.prune(registry: mods) { changed(.importLog) }
        guard !silent else { return }
        show(L.toastRescanned.n(n))
        ModWatch.shared.userDidRescan()   // archives dropped into mods/ since the last check
    }

    private var folderGeneration = 0

    /// ModHashes progress or results changed (the duplicates page and row observe it).
    func hashesChanged() { changed(.hashes) }

    /// CharIcons received an icon (the Characters tab re-applies its rows).
    func iconsChanged() { changed(.icons) }

    /// CharacterSync merged new character data.
    func setCharacters(_ db: CharacterDB) { characters = db }

    /// CharacterSync's build state changed (Settings > About).
    func characterSyncChanged() { changed(.characterSync) }

    /// UpdateCheck learned of a newer version, or of none any more.
    func updateChanged() { changed(.update) }

    /// Rebuilds the "Unable to Load" list from the registry's rels and the mods folder's listings (no file reads) on
    /// the same background queue as the file checks; only the newest pass publishes. Runs after every rescan, and keeps
    /// the "Drop your mods here" note in place first.
    func refreshUnusable() {
        folderGeneration += 1
        let gen = folderGeneration
        let rels = mods.map { $0.rel }
        let failures = ArchiveSweep.shared.failures
        let dir = Core.modsDir
        let note = L.modsFolderNote.s
        DispatchQueue.global(qos: .utility).async {
            ModsFolderNote.ensure(in: dir, text: note)   // the "Drop your mods here" note (ModsFolder.swift)
            let items = ModsFolderScan.unusable(modsDir: dir, rels: rels, failures: failures)
            DispatchQueue.main.async {
                MainActor.assumeIsolated {
                    let store = ModStore.shared
                    guard gen == store.folderGeneration, items != store.unusable else { return }
                    store.unusable = items
                }
            }
        }
    }

    private var inspectGeneration = 0

    /// Reads every mod's files (atlas pages etc.) on a background queue; only the newest pass publishes.
    private func inspectFiles() {
        inspectGeneration += 1
        let gen = inspectGeneration
        let folders = mods.map { ($0.folder, $0.spine, $0.special) }
        let who = Dictionary(mods.map { ($0.folder, "\($0.name) '\($0.rel)'") }, uniquingKeysWith: { a, _ in a })   // for the log
        DispatchQueue.global(qos: .utility).async {
            var out: [String: [String]] = [:]
            for (f, spine, special) in folders {
                let i = ModInspector.issues(folder: f, spine: spine, special: special)
                if !i.isEmpty { out[f] = i }
            }
            DispatchQueue.main.async {
                MainActor.assumeIsolated {
                    let store = ModStore.shared
                    guard gen == store.inspectGeneration, out != store.issues else { return }
                    for f in out.keys where store.issues[f] == nil {   // newly found (not on a language change): one warning per folder
                        let en = ModInspector.issues(folder: f, spine: true, special: false, english: true)
                        Core.log(.mods, "file check: \(who[f] ?? "'\(Core.logPath(f))'"): \(en.isEmpty ? "fixed meanwhile" : en.joined(separator: "; "))", level: .warning)
                    }
                    store.issues = out
                }
            }
        }
    }

    func reloadStatusDetail() {
        statusDetail = Core.statusDetail()
    }

    func reloadLog(maxBytes: Int = 256 * 1024) {
        var lines = Core.logTail(maxBytes: maxBytes).components(separatedBy: "\n")
        while let last = lines.last, last.isEmpty { lines.removeLast() }
        if lines.count > 3000 { lines.removeFirst(lines.count - 3000) }
        if lines != logLines { logLines = lines }
    }

    // ---- per-mod queries ----

    func costume(for mod: ModEntry) -> Costume? { characters.character(for: mod.target) }

    func costume(forTarget name: String) -> Costume? { characters.character(for: ModTarget.infer(name)) }

    func variants(of name: String) -> [ModEntry] { catalog.variants[name] ?? [] }

    func mods(for costume: Costume) -> [ModEntry] {
        let ids = Set(costume.ids)
        return mods.filter { m in
            guard let c = characters.character(for: m.target) else { return false }
            return !ids.isDisjoint(with: c.ids)
        }
    }

    func issues(for mod: ModEntry) -> [String] { issues[mod.folder] ?? [] }

    /// Case-insensitive: mod targets are lower-cased modfile stems, scene prefabs are seen as "SpecialIllust71".
    func wasSeen(_ name: String) -> Bool { seenNames.contains(name.lowercased()) }

    /// A target needs attention when a variant failed to load or the variant in use has file problems. (Several
    /// variants on at once cannot happen since core 0.5.1: every rescan keeps one per target.)
    func targetHasProblem(_ name: String) -> Bool {
        variants(of: name).contains { $0.failed || ($0.enabled && issues[$0.folder] != nil) }
    }

    /// Targets that need attention (tab badge).
    var problemCount: Int {
        if let c = problemCache { return c }
        let c = catalog.names.filter { targetHasProblem($0) }.count
        problemCache = c
        return c
    }

    // ---- writes ----

    func setEnabled(_ mod: ModEntry, _ on: Bool) {
        // Restore by target name ONLY when this entry is the active owner of the name, and before the state change so
        // the count is exact (hooks run on this thread, so no Initialize can slip in between). A shadowed entry owns no
        // replacements; restoring by name there would revert the winner's art. Anything else is restored by the core's
        // own rescan inside set_enabled (records are tracked per owning entry).
        if !on && mod.isActive { _ = Core.restore(name: mod.name) }
        guard Core.setEnabled(rel: mod.rel, on) else {
            show(L.toastCouldNotUpdate.f(mod.displayName))
            refresh()
            return
        }
        // no line here: the core logs the switch ("mods:") and what it put back ("spine:")
        refresh()
        Haptics.tap()
        if on {
            show(L.toastUsing.f(mod.displayName, mod.name))
        } else {
            show(L.toastDisabled.f(mod.displayName))
        }
    }

    /// Uses `mod` for its target and switches every other variant of the target off (bd2ml_choose: one manager.db
    /// write, one rescan; the rescan reverts the previous owner's art).
    func choose(_ mod: ModEntry) {
        let r = Core.choose(rel: mod.rel)
        refresh()
        switch r {
        case -2:
            Haptics.warning()
            show(L.toastNotInstalled.f(mod.displayName))
        case ..<0:
            Haptics.warning()
            show(L.toastCouldNotSave.s)
        default:
            Haptics.tap()
            show(r == 0 ? L.toastAlreadyInUse.f(mod.displayName) : L.toastUsing.f(mod.displayName, mod.name))
        }
    }

    /// Switches every variant of a target off: the game shows its original art the next time the asset loads.
    func turnOff(target name: String) {
        let rels = variants(of: name).filter { $0.enabled }.map { $0.rel }
        guard !rels.isEmpty else { return }
        let changed = Core.setEnabled(rels: rels, false)
        refresh()
        guard changed >= 0 else {
            Haptics.warning()
            show(L.toastCouldNotSave.s)
            return
        }
        Haptics.tap()
        show(L.toastTargetOff.f(name))
    }

    /// Several targets at once (the Mods tab's edit mode), in one core call (one manager.db write, one rescan) instead
    /// of one rescan per mod. On: each target that is off gets its first variant (a target with a version in use keeps
    /// it; one mod per target). Off: every variant of them. The rescan also restores the assets of every mod that
    /// stopped being the active owner of its name.
    func setTargets(_ names: [String], on: Bool) {
        let rels: [String]
        if on {
            rels = names.compactMap { n in
                let vs = variants(of: n)
                return vs.contains { $0.enabled } ? nil : vs.first?.rel
            }
        } else {
            rels = names.flatMap { n in variants(of: n).filter { $0.enabled }.map { $0.rel } }
        }
        guard !rels.isEmpty else {
            show(on ? L.toastEnabledN.n(0) : L.toastDisabledN.n(0))
            return
        }
        let changed = Core.setEnabled(rels: rels, on)
        refresh()
        guard changed >= 0 else {
            Haptics.warning()
            show(L.toastCouldNotSave.s)
            return
        }
        Haptics.success()
        show(on ? L.toastEnabledN.n(changed) : L.toastDisabledN.n(changed))
    }

    func setPaused(_ on: Bool) {
        let n = Core.setPaused(on)
        refresh()
        Haptics.tap()
        show(on ? (n > 0 ? L.toastPausedRestored.n(n) : L.toastPaused.s) : L.toastResumed.s)
    }

    private func checkedFolder(_ mod: ModEntry) -> (folder: URL, root: URL)? {
        let base = URL(fileURLWithPath: Core.baseDir).standardizedFileURL.path
        let root = URL(fileURLWithPath: Core.modsDir).standardizedFileURL
        let folder = URL(fileURLWithPath: mod.folder).standardizedFileURL
        guard folder.path.hasPrefix(base + "/"), folder.path.hasPrefix(root.path + "/") else {
            show(L.toastOutsideMods.f(folder.path))
            return nil
        }
        return (folder, root)
    }

    /// Deletes a mod folder after the user confirmed. Only paths inside the mods folder are touched. A stale
    /// "disabled" entry for it is pruned by the core at the next manager.db write.
    func delete(_ mod: ModEntry) {
        guard let (folder, root) = checkedFolder(mod) else { return }
        // Only the active owner has replacements to put back (see setEnabled); do it before anything changes.
        let restored = mod.isActive ? Core.restore(name: mod.name) : 0
        do {
            try FileManager.default.removeItem(at: folder)
            ModStore.removeEmptyParents(of: folder, stopAt: root)
            Core.log(.mods, "\(mod.name) '\(mod.rel)': deleted (restored \(restored) asset(s))")
            rescan(silent: true)
            dropCaches(ofDeleted: [mod.rel])
            Haptics.success()
            show(L.toastDeleted.f(mod.displayName))
        } catch {
            Core.log(.mods, "\(mod.name) '\(mod.rel)': delete failed: \(Core.describe(error))", level: .error)
            rescan(silent: true)
            show(L.toastDeleteFailed.f(error.localizedDescription))
        }
    }

    /// Deletes every variant of the given targets (the Mods tab's edit mode) after the user confirmed: deepest folders
    /// first, so a mod nested in another one goes before its parent. Only paths inside the mods folder are touched;
    /// one rescan at the end.
    func delete(targets names: [String]) {
        let victims = names.flatMap { variants(of: $0) }.sorted { $0.folder.count > $1.folder.count }
        var deleted = 0
        var gone: [String] = []
        var firstError: String?
        for mod in victims {
            guard let (folder, root) = checkedFolder(mod) else { continue }
            let restored = mod.isActive ? Core.restore(name: mod.name) : 0
            do {
                try FileManager.default.removeItem(at: folder)
                ModStore.removeEmptyParents(of: folder, stopAt: root)
                Core.log(.mods, "\(mod.name) '\(mod.rel)': deleted (restored \(restored) asset(s))")
                deleted += 1
                gone.append(mod.rel)
            } catch {
                Core.log(.mods, "\(mod.name) '\(mod.rel)': delete failed: \(Core.describe(error))", level: .error)
                if firstError == nil { firstError = error.localizedDescription }
            }
        }
        Core.log(.mods, "edit mode: deleted \(deleted) of \(victims.count) folder(s) of \(names.count) target(s)")
        rescan(silent: true)
        dropCaches(ofDeleted: gone)
        if let e = firstError {
            Haptics.warning()
            show(L.toastDeleteFailed.f(e))
        } else {
            Haptics.success()
            show(L.toastDeletedFolders.n(deleted))
        }
    }

    // MARK: storage (Settings › Manage Mods Storage)

    /// What the mods and their caches take on disk, as of the last scan. nil until the first one finished.
    private(set) var storage: StorageSnapshot? { didSet { changed(.storage) } }
    /// A scan runs.
    private(set) var storageScanning = false { didSet { if storageScanning != oldValue { changed(.storage) } } }
    /// Mod folders are being deleted or caches pruned for the storage page: it takes no other action meanwhile.
    private(set) var storageBusy = false { didSet { if storageBusy != oldValue { changed(.storage) } } }
    private var storageGeneration = 0
    private let storageQueue = DispatchQueue(label: "bd2ml.storage", qos: .userInitiated)

    /// What deleted mods left in the caches is removed as well, off the main thread (every delete of the manager ends
    /// here: a deleted mod leaves nothing behind). The sizes are read again when a page has asked for them before.
    private func dropCaches(ofDeleted rels: [String]) {
        guard !rels.isEmpty else { return }
        storageQueue.async {
            _ = Core.dropCache(ofDeleted: rels)
            DispatchQueue.main.async {
                MainActor.assumeIsolated {
                    let s = ModStore.shared
                    if s.storage != nil { s.refreshStorage() }
                }
            }
        }
    }

    /// Reads the sizes again, off the main thread (a walk of every mod folder and both caches). Of several scans asked
    /// for in a row only the last one's result is kept.
    func refreshStorage() {
        storageGeneration += 1
        let gen = storageGeneration
        storageScanning = true
        storageQueue.async {
            let snap = Core.storageScan()
            DispatchQueue.main.async {
                MainActor.assumeIsolated {
                    let s = ModStore.shared
                    guard gen == s.storageGeneration else { return }
                    if let snap = snap { s.storage = snap }
                    s.storageScanning = false
                }
            }
        }
    }

    /// Deletes mods that are not in use, after the user confirmed (the storage page: a swipe or its edit mode), with
    /// what the loader made from them: their cache files go too, unless a remaining mod shares one. A mod in use is
    /// never deleted here: it is left out, whatever the caller passed. The folders are removed off the main thread,
    /// deepest first (hundreds of mods take a moment), then comes one rescan and the sizes are read again. `done`
    /// gets the number of folders deleted, on the main thread.
    func deleteUnused(rels: [String], done: ((Int) -> Void)? = nil) {
        let now = Dictionary(mods.map { ($0.rel, $0) }, uniquingKeysWith: { a, _ in a })
        let victims = Set(rels).compactMap { now[$0] }.filter { !$0.isActive }.sorted { $0.folder.count > $1.folder.count }
        var jobs: [(mod: ModEntry, folder: URL, root: URL)] = []
        for m in victims {
            guard let (folder, root) = checkedFolder(m) else { continue }
            jobs.append((m, folder, root))
        }
        guard !jobs.isEmpty, !storageBusy else {
            done?(0)
            return
        }
        storageBusy = true
        storageQueue.async {
            var gone: [String] = []
            var firstError: String?
            for j in jobs {
                do {
                    try FileManager.default.removeItem(at: j.folder)
                    ModStore.removeEmptyParents(of: j.folder, stopAt: j.root)
                    Core.log(.mods, "\(j.mod.name) '\(j.mod.rel)': deleted (it was not in use)")
                    gone.append(j.mod.rel)
                } catch {
                    Core.log(.mods, "\(j.mod.name) '\(j.mod.rel)': delete failed: \(Core.describe(error))", level: .error)
                    if firstError == nil { firstError = error.localizedDescription }
                }
            }
            let pruned = Core.dropCache(ofDeleted: gone)   // what the deleted folders left in the caches
            let total = jobs.count, deleted = gone.count
            DispatchQueue.main.async {
                MainActor.assumeIsolated {
                    let s = ModStore.shared
                    let cache = pruned.map { "\($0.files) cache file(s) of theirs removed, " + String(format: "%.1f MiB", Double($0.bytes) / 1_048_576) } ?? "their cache files could not be removed"
                    Core.log(.mods, "storage: deleted \(deleted) of \(total) mod folder(s) that were not in use; \(cache)")
                    s.storageBusy = false
                    s.rescan(silent: true)
                    s.refreshStorage()
                    if let e = firstError {
                        Haptics.warning()
                        s.show(L.toastDeleteFailed.f(e))
                    } else {
                        Haptics.success()
                        s.show(L.toastDeletedFolders.n(deleted))
                    }
                    done?(deleted)
                }
            }
        }
    }

    /// Deletes the cache files of every mod that is not in use, and what deleted mods left, after the user confirmed.
    /// No mod file is touched and no mod in use loses anything. A mod pruned here is baked again when it is next used.
    /// `done` gets what was deleted, nil when the core could not do it, on the main thread.
    func pruneUnusedCaches(done: ((CachePruned?) -> Void)? = nil) {
        guard !storageBusy else {
            done?(nil)
            return
        }
        storageBusy = true
        storageQueue.async {
            let pruned = Core.pruneUnusedCache()
            DispatchQueue.main.async {
                MainActor.assumeIsolated {
                    let s = ModStore.shared
                    s.storageBusy = false
                    s.refreshStorage()
                    if let p = pruned {
                        Haptics.success()
                        s.show(p.files > 0 ? L.toastCachePruned.f(ByteCountFormatter.string(fromByteCount: p.bytes, countStyle: .file)) : L.toastCacheNothing.s)
                    } else {
                        Haptics.warning()
                        s.show(L.toastCachePruneFailed.s)
                    }
                    done?(pruned)
                }
            }
        }
    }

    /// Renames the mod's own folder. A disabled mod stays disabled (its new rel is written to manager.db; the old
    /// entry is pruned by the core as stale).
    func rename(_ mod: ModEntry, to rawName: String) -> Bool {
        let name = rawName.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !name.isEmpty, !name.hasPrefix("."), !name.contains("/"), !name.contains(":") else {
            show(L.toastBadName.s)
            return false
        }
        guard let (folder, _) = checkedFolder(mod) else { return false }
        let dest = folder.deletingLastPathComponent().appendingPathComponent(name, isDirectory: true)
        if dest.path == folder.path { return true }
        guard !FileManager.default.fileExists(atPath: dest.path) else {
            show(L.toastNameExists.f(name))
            return false
        }
        do {
            try FileManager.default.moveItem(at: folder, to: dest)
        } catch {
            show(L.toastRenameFailed.f(error.localizedDescription))
            return false
        }
        let parent = (mod.rel as NSString).deletingLastPathComponent
        let newRel = parent.isEmpty ? name : parent + "/" + name
        _ = Core.rescan()
        Core.log(.mods, "\(mod.name) '\(mod.rel)': renamed to '\(newRel)'")
        if !mod.enabled {
            // newRel is NFC (keyboard input) while the file system hands the core NFD bytes: send the core's own string.
            // Disabling the new rel also drops the stale old rel from manager.db.
            guard let cr = coreRel(newRel), Core.setEnabled(rel: cr, false) else {
                Core.log(.mods, "\(mod.name) '\(newRel)': rename: could not keep it off", level: .warning)
                rescan(silent: true)
                show(L.toastRenamedButOn.f(name))
                return true
            }
        }
        rescan(silent: true)
        show(L.toastRenamed.f(name))
        return true
    }

    /// The core's byte-exact `rel` for a mod whose name was built in Swift. Foundation writes file names
    /// decomposed (NFD) on APFS, while archive names and keyboard input are usually precomposed (NFC); Swift's `==`
    /// compares canonically, the core compares bytes. APFS cannot hold two names that differ only by normalization,
    /// so the match is unique. Never convert to NFD instead: folder imports keep the source's bytes, so rels can mix.
    private func coreRel(_ r: String) -> String? {
        Core.listMods().first { $0.rel == r }?.rel
    }

    /// Deletes one entry of the "Unable to Load" list after the user confirmed, then rescans: a file directly in mods/,
    /// or a folder below it that holds no mod, named by its path below mods/. Refuses anything else: a path with a
    /// hidden, empty or dotted component, a folder that is or holds a registered mod, and a path that passes through a
    /// link (a grouping folder may be a link to a pack kept elsewhere: nothing outside mods/ is ever deleted).
    func deleteUnusable(_ name: String) {
        let root = URL(fileURLWithPath: Core.modsDir, isDirectory: true).standardizedFileURL
        let parts = name.split(separator: "/", omittingEmptySubsequences: false).map(String.init)
        let url = parts.reduce(root) { $0.appendingPathComponent($1) }
        let parent = url.deletingLastPathComponent()
        let parentRel = parts.dropLast().joined(separator: "/")
        let realRoot = root.resolvingSymlinksInPath().path
        guard !parts.isEmpty, parts.allSatisfy({ !$0.isEmpty && !$0.hasPrefix(".") && !$0.contains("\0") }),
              parent.resolvingSymlinksInPath().path == (parentRel.isEmpty ? realRoot : (realRoot as NSString).appendingPathComponent(parentRel)),
              unusable.contains(where: { $0.name == name }),
              !mods.contains(where: { $0.rel == name || $0.rel.hasPrefix(name + "/") }) else {
            Core.log(.mods, "unable to load: 'mods/\(name)': delete refused (not an Unable to Load entry)", level: .warning)
            show(L.toastOutsideMods.f(url.path))
            return
        }
        do {
            try FileManager.default.removeItem(at: url)   // a link is removed itself, never what it points to
            ArchiveSweep.shared.forget(name)
            Core.log(.mods, "unable to load: 'mods/\(name)' deleted")
            unusable.removeAll { $0.name == name }   // at once; the rescan's background pass confirms it
            rescan(silent: true)
            Haptics.success()
            show(L.toastDeleted.f(name))
        } catch {
            Core.log(.mods, "unable to load: 'mods/\(name)': delete failed: \(Core.describe(error))", level: .error)
            rescan(silent: true)
            show(L.toastDeleteFailed.f(error.localizedDescription))
        }
    }

    nonisolated static func removeEmptyParents(of url: URL, stopAt root: URL) {
        var dir = url.deletingLastPathComponent().standardizedFileURL
        let fm = FileManager.default
        while dir.path.hasPrefix(root.path + "/") {
            let items = (try? fm.contentsOfDirectory(atPath: dir.path)) ?? ["?"]
            let meaningful = items.filter { $0 != ".DS_Store" }
            guard meaningful.isEmpty else { break }
            try? fm.removeItem(at: dir)
            dir = dir.deletingLastPathComponent().standardizedFileURL
        }
    }

    // ---- extension pages ----

    /// An extension page changed state that its row summarises (ExtensionPages): posts `.extensions`.
    func extensionStateChanged() { changed(.extensions) }

    // ---- import ----

    /// Imports archives on a background queue, one after the other, then registers the new mods and makes each
    /// the variant in use for its target (didImport). `progress` (main thread) gets (finished, total) after each item.
    /// The reports get a note when another variant was switched off.
    func runImport(_ urls: [URL], progress: (@MainActor (Int, Int) -> Void)? = nil,
                   completion: @escaping ([ImportReport]) -> Void) {
        beginImport()
        let batch = beginImportBatch(archives: urls.count)
        DispatchQueue.global(qos: .userInitiated).async {
            // a picked folder stands for what it holds (ModImporter.folderItems), imported one by one while the
            // folder's security scope is held
            var items: [URL] = []
            var scoped: [URL] = []
            defer { for u in scoped { u.stopAccessingSecurityScopedResource() } }
            for u in urls {
                let s = u.startAccessingSecurityScopedResource()
                var isDir: ObjCBool = false
                guard FileManager.default.fileExists(atPath: u.path, isDirectory: &isDir), isDir.boolValue else {
                    if s { u.stopAccessingSecurityScopedResource() }
                    items.append(u)
                    continue
                }
                if s { scoped.append(u) }
                let inside = ModImporter.folderItems(u)
                let archives = inside.filter { (try? $0.resourceValues(forKeys: [.isDirectoryKey]).isDirectory) != true }.count
                Core.log(.imports, "folder '\(u.lastPathComponent)': \(inside.count) item(s) to import (\(archives) archive(s), \(inside.count - archives) mod folder(s))")
                items += inside.isEmpty ? [u] : inside
            }
            batch.setRemaining(items.count)
            var reports: [ImportReport] = []
            for (i, u) in items.enumerated() {
                reports.append(ModImporter.importPicked(u, progress: batch))
                batch.archiveDone()
                if let p = progress {
                    let done = i + 1, total = items.count
                    DispatchQueue.main.async { MainActor.assumeIsolated { p(done, total) } }
                }
            }
            DispatchQueue.main.async {
                MainActor.assumeIsolated {
                    let store = ModStore.shared
                    let outcome = store.didImport(reports, source: .picker)
                    store.endImportBatch(batch)
                    store.endImport()
                    for i in reports.indices {
                        if let t = outcome.switchedText(for: reports[i].rels) { reports[i].notes.append(t) }
                    }
                    let failedCount = reports.filter { !$0.ok }.count
                    let imported = reports.filter { $0.ok && !$0.rels.isEmpty }.count
                    let skipped = reports.flatMap { $0.skipped }
                    if failedCount == 0 && outcome.notEnabled.isEmpty { Haptics.success() } else { Haptics.warning() }
                    let notEnabled = outcome.notEnabled.isEmpty ? "" : L.toastNotEnabledSuffix.n(outcome.notEnabled.count)
                    var parts: [String] = []
                    if failedCount == 0 && imported == 0 && !skipped.isEmpty {
                        parts.append(L.dupAllSkipped.n(skipped.count, ModImporter.names(skipped)))
                    } else {
                        // the same count as the Import page's summary: items that imported something
                        parts.append(failedCount == 0 ? L.toastImported.n(imported) + notEnabled
                                                      : L.toastImportedPartly.f("\(imported)", "\(reports.count)", notEnabled))
                        if !skipped.isEmpty { parts.append(L.dupSkipped.n(skipped.count, ModImporter.names(skipped))) }
                    }
                    if let t = outcome.switchedText { parts.append(t) }
                    store.show(parts.joined(separator: L.toastJoin.s))
                    completion(reports)
                }
            }
        }
    }

    func beginImport() { importsRunning += 1 }

    /// A batch of `archives` archives starts; its owner reports through the returned object (any queue) and ends it
    /// with endImportBatch on the main thread.
    func beginImportBatch(archives: Int) -> ImportProgress {
        lastImportBatch += 1
        let p = ImportProgress(id: lastImportBatch, archives: archives)
        importBatches[p.id] = p.snapshot
        return p
    }

    /// From ImportProgress's main-queue hop; ignored once the batch has ended.
    func importBatchProgressed(_ id: Int, _ activity: ImportActivity) {
        guard importBatches[id] != nil else { return }
        importBatches[id] = activity
    }

    func endImportBatch(_ p: ImportProgress) { importBatches[p.id] = nil }

    /// Everything being imported now (nil = nothing): the floating button's ring prefers it to the core's bake.
    /// Several batches at once (an Open-in archive during an Import-page import, rare) count whole archives only.
    var importActivity: ImportActivity? {
        guard let first = importBatches.values.first else { return nil }
        guard importBatches.count > 1 else { return first }
        var sum = ImportActivity()
        for b in importBatches.values {
            sum.archivesDone += b.archivesDone
            sum.archivesTotal += b.archivesTotal
        }
        return sum
    }

    /// When the last running import ends, archives that arrived in mods/ meanwhile are unpacked (next main-loop turn,
    /// after the import's own toast).
    func endImport() {
        importsRunning = max(0, importsRunning - 1)
        guard importsRunning == 0 else { return }
        DispatchQueue.main.async {
            MainActor.assumeIsolated { ModWatch.shared.importsDidFinish() }
        }
    }

    /// Called on the main thread after the importer wrote new folders into mods/ (Import page, share sheet, archive
    /// sweep). The importer's rels come from archive/folder names (usually NFC); they are matched against the core's
    /// own strings (see coreRel). With "Activate Imported Mods" on (ImportOptions.activateImported, the default) each
    /// imported mod becomes the variant in use for its target: the targets' other
    /// enabled variants are switched off in one core call, then the imported ones on in one more (the core keeps one
    /// variant per target and would otherwise let the first in path order win), so a batch costs the same few
    /// manager.db writes and rescans as a single mod; when one import brings two variants of a target, the first in
    /// path order wins. With the option off the imported mods come in switched off and nothing that is in use changes:
    /// they are handed to the core as off before its scan sees them (Core.addOff), because a new folder sorted before
    /// the mod in use would otherwise take the target at that scan. Should one be on afterwards all the same, it is
    /// switched off and the mod that was in use is put back. Skipped duplicates are not in `rels`, so they never change the variant in use. Then the
    /// import-time hashes are recorded and the history gets one entry per mod. No toast here: callers show one.
    @discardableResult func didImport(_ reports: [ImportReport], source: ImportSource) -> ImportOutcome {
        var out = ImportOutcome()
        let rels = reports.flatMap { $0.rels }
        var before: [String: ModEntry] = [:]
        for m in Core.listMods() where m.isActive && before[m.name] == nil { before[m.name] = m }
        let activate = ImportOptions.activateImported
        if activate || rels.isEmpty || Core.addOff(rels: rels) <= 0 { _ = Core.rescan() }   // addOff scans itself when it added one
        var resolved: [ModEntry] = []
        if !rels.isEmpty {
            let known = Core.listMods()
            for r in rels {
                if let m = known.first(where: { $0.rel == r }) { resolved.append(m) } else {
                    out.notEnabled.append(r)
                    let top = r.split(separator: "/").first.map(String.init) ?? r
                    let near = known.filter { $0.rel.hasPrefix(top + "/") || $0.rel == top }.prefix(5).map { "'\($0.rel)'" }
                    Core.log(.imports, "'\(r)': not registered after the import" + (near.isEmpty ? "; the core lists nothing under 'mods/\(top)'"
                             : "; the core lists under 'mods/\(top)': " + near.joined(separator: ", ")), level: .warning)
                }
            }
            let newRels = Set(resolved.map { $0.rel })
            let targets = Set(resolved.map { $0.name })
            if activate {
                let others = known.filter { targets.contains($0.name) && !newRels.contains($0.rel) && $0.enabled }.map { $0.rel }
                if !others.isEmpty && Core.setEnabled(rels: others, false) < 0 {
                    Core.log(.imports, "could not switch off \(others.count) other variant(s): manager.db not written", level: .error)
                }
                if !resolved.isEmpty && Core.setEnabled(rels: resolved.map { $0.rel }, true) < 0 {
                    out.notEnabled += resolved.map { $0.rel }
                    Core.log(.imports, "could not switch on \(resolved.count) mod(s): manager.db not written", level: .error)
                }
            } else {
                // they came in off (Core.addOff). One that is on all the same (its name was not found before the scan,
                // or manager.db refused the write) is switched off now, and the mod it displaced is put back
                let on = resolved.filter { $0.enabled }.map { $0.rel }
                if !on.isEmpty {
                    Core.log(.imports, "\(on.count) imported mod(s) came in switched on: switched off now (Activate Imported Mods is off)", level: .warning)
                    if Core.setEnabled(rels: on, false) < 0 {
                        Core.log(.imports, "could not switch off \(on.count) imported mod(s): manager.db not written", level: .error)
                    }
                    let now = Core.listMods()
                    let back = targets.compactMap { before[$0] }.filter { old in !now.contains { $0.name == old.name && $0.isActive } && now.contains { $0.rel == old.rel } }.map { $0.rel }
                    if !back.isEmpty && Core.setEnabled(rels: back, true) < 0 {
                        Core.log(.imports, "could not put back \(back.count) mod(s) that were in use: manager.db not written", level: .error)
                    }
                }
                Core.log(.imports, "\(resolved.count) imported mod(s) added switched off (Activate Imported Mods is off); what is in use is unchanged")
            }
            var hashed: [(rel: String, sig: UInt64, hash: ModHash)] = []
            for rep in reports {
                for (r, h) in rep.hashes {
                    if let m = resolved.first(where: { $0.rel == r }) { hashed.append((m.rel, m.sig, h)) }
                }
            }
            ModHashes.shared.record(hashed)
            ImportHistory.shared.add(resolved, source: source)
            changed(.importLog)
        }
        rescan(silent: true)
        guard activate else { return out }   // nothing was to come into use
        let newRels = Set(resolved.map { $0.rel })
        var seen = Set<String>()
        for m in resolved where seen.insert(m.name).inserted {
            guard let now = mods.first(where: { $0.name == m.name && $0.isActive }), newRels.contains(now.rel) else {
                let inUse = mods.first(where: { $0.name == m.name && $0.isActive }).map { " ('\($0.rel)' is)" } ?? " (none is)"
                Core.log(.imports, "\(m.name) '\(m.rel)': not in use after the import\(inUse)", level: .warning)
                continue
            }
            if let old = before[m.name], old.rel != now.rel, !newRels.contains(old.rel) {
                out.switched.append(ImportOutcome.Switch(target: m.name, rel: now.rel, now: now.displayName, before: old.displayName))
                Core.log(.imports, "\(m.name) '\(now.rel)': now in use, replacing '\(old.rel)'")
            }
        }
        return out
    }

    // ---- misc ----

    /// A short message for the user: the panel's toast while it is open, else the overlay's bottom toast over the
    /// game (with `icon`; OverlayManager.showToast, which also keeps it until the overlay exists at launch).
    func show(_ message: String, icon: ToastIcon? = nil) {
        guard panelVisible else {
            OverlayManager.shared.showToast(message, icon: icon)
            return
        }
        showInPanel(message)
    }

    /// The panel's own toast (PanelViewController observes `toast`); never routed elsewhere.
    func showInPanel(_ message: String) {
        toast = message
        toastTimer?.invalidate()
        let t = Timer(timeInterval: 3.5, repeats: false) { _ in
            MainActor.assumeIsolated { ModStore.shared.toast = nil }
        }
        RunLoop.main.add(t, forMode: .common)
        toastTimer = t
    }

    /// Puts `text` on the clipboard; every copy says just "Copied" (owner, 2026-11-08).
    func copy(_ text: String) {
        UIPasteboard.general.string = text
        Haptics.tap()
        show(L.toastCopied.s)
    }

    static var isMac: Bool {
        ProcessInfo.processInfo.isMacCatalystApp || ProcessInfo.processInfo.isiOSAppOnMac
    }

    /// Opens a folder in the Files app (iPhone / iPad). The shareddocuments: scheme reaches the app's own Documents
    /// because the game declares UIFileSharingEnabled and LSSupportsOpeningDocumentsInPlace; when it cannot be opened
    /// the path is shown instead.
    func openInFiles(_ path: String) {
        let encoded = path.addingPercentEncoding(withAllowedCharacters: .urlPathAllowed) ?? path
        guard let url = URL(string: "shareddocuments://" + encoded) else {
            show(L.toastFilesUnavailable.f(path))
            return
        }
        UIApplication.shared.open(url, options: [:]) { ok in
            guard !ok else { return }
            DispatchQueue.main.async {
                MainActor.assumeIsolated {
                    Core.log(.ui, "folders: the Files app did not open '\(Core.logPath(path))'", level: .warning)
                    ModStore.shared.show(L.toastFilesUnavailable.f(path))
                }
            }
        }
    }

    /// Opens a web page in the browser (Safari on iPhone / iPad, the default browser on a Mac); when it cannot be
    /// opened the address is shown instead.
    func openWebPage(_ url: URL) {
        UIApplication.shared.open(url, options: [:]) { ok in
            guard !ok else { return }
            DispatchQueue.main.async {
                MainActor.assumeIsolated {
                    Core.log(.ui, "links: the browser did not open \(url.absoluteString)", level: .warning)
                    ModStore.shared.show(L.toastCouldNotOpen.f(url.absoluteString))
                }
            }
        }
    }

    /// Opens a folder in Finder (Mac only; the views hide the action elsewhere).
    func revealInFinder(_ path: String) {
        guard ModStore.isMac else { return }
        let url = URL(fileURLWithPath: path, isDirectory: true)
        UIApplication.shared.open(url, options: [:]) { ok in
            if !ok {
                DispatchQueue.main.async { MainActor.assumeIsolated { ModStore.shared.show(L.toastCouldNotOpen.f(path)) } }
            }
        }
    }
}

