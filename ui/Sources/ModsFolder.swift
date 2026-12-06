// ModsFolder.swift — what lies in Documents/mods besides mods: archives dropped into its top level are unpacked
// automatically (ArchiveSweep), and everything the loader cannot use (files in the top level, folders without a mod
// at any depth) is listed in the Mods tab's "Unable to Load" section (ModsFolderScan -> ModStore.unusable).
//
// AUTOMATIC UNPACKING (ArchiveSweep)
// When: from ModWatch (AutoRescan.swift) after the launch and foreground rescans, and after every import (ModStore
// .endImport once no import is left running). Never while another import runs; one sweep at a time.
// What: only regular files (no symbolic links, no hidden files) directly in mods/ named *.zip, *.7z or *.rar, found
// with one directory listing. Nothing below the top level and nothing outside mods/ is ever looked at, imported or
// deleted. Each archive is imported like on the Import page (ModImporter.importArchive: staging folder
// mods/.bd2ml-import-*, one rename into place), on a background queue, one after the other; the registry is then
// updated once on the main thread (ModStore.didImport: rescan, each new mod becomes the variant in use, history).
// Duplicates of installed mods are left out like on the Import page (an archive of nothing but duplicates counts as
// unpacked and is deleted: its content is installed already).
// Afterwards: an imported archive is deleted, but only if it is still the file that was listed (same size and
// modification time, still a regular file). A failed archive stays where it is and is remembered (name, size,
// modification time, reason; in manager.db `ui.archive_failures`, so across launches too): it is listed under "Unable
// to Load" and not tried again until it changes (a copy that was still being written is retried once it is complete,
// a replaced file is tried again). Failures that may go away by themselves (cannot read/write, out of memory) are kept
// for this session only and retried at the next launch. An archive that was imported but could not be deleted is
// remembered the same way, so it is never imported twice.
//
// UNABLE TO LOAD (ModsFolderScan)
// Computed after every rescan on the utility queue the file checks use, from the registry's rels (bd2ml_list_mods)
// plus directory listings and stats only (no file is opened). Folders, at any depth (0.9.0: mods may be sorted into
// folders of folders): a folder that is a registered mod is the loader's and never opened. A folder above registered
// mods (one that groups them) is listed once to look at the folders in it. Any other folder holds no registered mod,
// and is walked like the core's scan (dot-entries skipped, links followed, a folder with exactly one .modfile is a
// leaf) to say why: empty, no .modfile, several .modfiles in one folder, only an archive inside, a path too long for
// the loader. It is listed by its path below mods/, so a broken folder inside a creator's folder shows as
// "Creator/Broken". Files: only those directly in mods/ (a file beside mods in a grouping folder is nobody's
// business): failed archives (with the reason), a .modfile (the core ignores it), other archive formats (tar, gz …:
// extract first) and any other file. Archives not tried yet are not listed (the next sweep takes them). The cost stays
// at one listing per grouping folder plus one stat per entry in it. Deleting an entry (ModStore.deleteUnusable)
// removes exactly that file or folder after a confirmation.
//
// THE NOTE (ModsFolderNote, owner 2026-11-08)
// mods/Drop your mods here.txt says what goes in the folder, in the manager's language, for whoever opens it in Files
// or Finder. It is written after every rescan when it is missing or its text differs (a deleted note comes back, a
// language switch rewrites it); the core ignores files in the mods root and "Unable to Load" skips this one.
import Foundation

enum ModsFolderNote {
    static let fileName = "Drop your mods here.txt"

    /// Writes the note into `modsDir` unless it already holds `text`. [any thread]
    static func ensure(in modsDir: String, text: String) {
        let url = URL(fileURLWithPath: modsDir).appendingPathComponent(fileName)
        let data = Data(text.utf8)
        if let cur = try? Data(contentsOf: url), cur == data { return }
        do {
            try data.write(to: url, options: .atomic)
        } catch {
            Core.log(.mods, "mods folder note: could not write \(fileName) (\(error.localizedDescription))", level: .warning)
        }
    }
}

/// Size and modification time (milliseconds) of a file as a listing reports them (no read).
struct FileStamp: Equatable {
    let size: UInt64
    let mtime: Int64

    init(size: UInt64, date: Date?) {
        self.size = size
        mtime = Int64(((date?.timeIntervalSince1970 ?? 0) * 1000).rounded())
    }

    init(size: UInt64, mtime: Int64) {
        self.size = size
        self.mtime = mtime
    }
}

/// An archive in the top level of mods/ that stays there: the import failed, or it was imported but could not be
/// deleted (`imported`). `transient` failures are not saved in manager.db.
struct ArchiveFailure: Equatable {
    let name: String
    let stamp: FileStamp
    let reason: String
    var imported = false
    var transient = false
}

/// One entry of the Mods tab's "Unable to Load" section: a file directly in mods/, or a folder anywhere below it that
/// holds no mod. `name` is its path below mods/ ("Broken", "Creator/Broken").
struct UnusableItem: Equatable {
    enum Kind: Equatable {
        case archive(String)             // could not be imported; the reason (localized when it happened)
        case emptyFolder
        case noModfile
        case severalModfiles(String)     // path of the folder holding them, from mods/
        case pathTooLong(String)         // name of the folder holding the .modfile (its path is what is too long to show)
        case nestedArchive(String)       // path of an archive inside
        case rootModfile
        case unsupportedArchive(String)  // extension
        case strayFile
    }
    let name: String
    let isFolder: Bool
    let kind: Kind

    /// The reason in the manager's language of the moment.
    var reason: String {
        switch kind {
        case .archive(let r): return r
        case .emptyFolder: return L.unusableEmptyFolder.s
        case .noModfile: return L.unusableNoModfile.s
        case .severalModfiles(let p): return L.unusableSeveralModfiles.f(p)
        case .pathTooLong(let p): return L.unusablePathTooLong.f(p)
        case .nestedArchive(let p): return L.unusableNestedArchive.f(p)
        case .rootModfile: return L.unusableRootModfile.s
        case .unsupportedArchive(let ext): return L.unusableUnsupportedArchive.f(ext)
        case .strayFile: return L.unusableStrayFile.s
        }
    }

    var symbol: String {
        switch kind {
        case .archive, .unsupportedArchive: return "doc.zipper"
        case .rootModfile: return "doc.text"
        case .strayFile: return "doc"
        default: return "questionmark.folder"
        }
    }
}

// MARK: - Automatic unpacking

@MainActor
final class ArchiveSweep {
    static let shared = ArchiveSweep()

    struct Candidate {
        let name: String
        let url: URL
        let stamp: FileStamp
    }

    struct Outcome {
        /// Archives imported (and deleted, unless they are also in `failed` with `imported` set).
        var unpacked: [String] = []
        var failed: [ArchiveFailure] = []
        /// The import reports of the archives that were imported (for ModStore.didImport).
        var reports: [ImportReport] = []
        /// What ModStore.didImport did with them (variants switched).
        var outcome = ImportOutcome()
        /// Mods left out as duplicates of installed ones.
        var skipped: [SkippedDuplicate] { reports.flatMap { $0.skipped } }
        /// Archives that could not be imported (the toast's count).
        var importFailures: [ArchiveFailure] { failed.filter { !$0.imported } }
    }

    /// Archives in the top level of mods/ that stay there, by file name (saved in manager.db unless transient).
    private(set) var failures: [String: ArchiveFailure] = [:] {
        didSet { if failures != oldValue { Self.save(failures) } }
    }
    private(set) var running = false

    private init() {
        failures = Self.load()
    }

    /// The archives directly in mods/ that are due: regular *.zip / *.7z / *.rar files that are not an unchanged
    /// earlier failure. One directory listing (main thread is fine). Forgets failures whose file is gone.
    func candidates() -> [Candidate] {
        let all = Self.topLevelArchives()
        let present = Set(all.map { $0.name })
        failures = failures.filter { present.contains($0.key) }
        return all.filter { c in failures[c.name]?.stamp != c.stamp }
    }

    /// Imports `items` one after the other on a background queue, deletes each imported archive, remembers the
    /// failures, then registers the new mods (main thread) and calls `completion`. Counts as an import while it runs.
    func run(_ items: [Candidate], completion: @escaping @MainActor (Outcome) -> Void) {
        guard !running, !items.isEmpty else { completion(Outcome()); return }
        running = true
        let store = ModStore.shared
        store.beginImport()
        let batch = store.beginImportBatch(archives: items.count)
        Core.log(.imports, "auto-unpack: \(items.count) archive(s) in mods/ (\(items.prefix(10).map { "'\($0.name)'" }.joined(separator: ", "))\(items.count > 10 ? " (+\(items.count - 10))" : ""))")
        DispatchQueue.global(qos: .userInitiated).async {
            var work = Outcome()
            for c in items {
                ArchiveSweep.process(c, progress: batch, into: &work)
                batch.archiveDone()
            }
            let finished = work
            DispatchQueue.main.async {
                MainActor.assumeIsolated {
                    var result = finished
                    let sweep = ArchiveSweep.shared
                    for n in result.unpacked { sweep.failures[n] = nil }
                    for f in result.failed { sweep.failures[f.name] = f }
                    sweep.running = false
                    if !result.unpacked.isEmpty { ThumbnailLoader.shared.invalidate() }
                    // rescan ("Unable to Load" too), the imported mods become the variants in use, history + hashes
                    result.outcome = store.didImport(result.reports, source: .sweep)
                    let notOn = result.outcome.notEnabled
                    if !notOn.isEmpty { Core.log(.imports, "auto-unpack: \(notOn.count) imported mod(s) could not be switched on", level: .warning) }
                    store.endImportBatch(batch)
                    store.endImport()
                    completion(result)
                }
            }
        }
    }

    /// The share sheet handed over a file that lies directly in mods/ (opened in place) and the import of its copy
    /// finished: settle the original the way the sweep would (deleted after a success, remembered after a failure), so
    /// the sweep that follows the import does not import it a second time.
    func settleOpenedInPlace(_ url: URL, report: ImportReport) {
        let path = Self.canonicalPath(url)
        guard let c = Self.topLevelArchives().first(where: { Self.canonicalPath($0.url) == path }) else { return }
        defer { ModStore.shared.refreshUnusable() }
        if report.ok {
            do {
                try FileManager.default.removeItem(at: c.url)
                failures[c.name] = nil
                Core.log(.imports, "auto-unpack: '\(c.name)' (opened in place from mods/) imported; archive deleted")
            } catch {
                failures[c.name] = ArchiveFailure(name: c.name, stamp: c.stamp,
                                                  reason: L.archiveNotDeleted.f(error.localizedDescription), imported: true)
            }
        } else {
            failures[c.name] = ArchiveFailure(name: c.name, stamp: c.stamp, reason: report.message, transient: report.transient)
        }
    }

    /// The file was deleted from the "Unable to Load" list.
    func forget(_ name: String) { failures[name] = nil }

    // ---- background ----

    nonisolated private static func process(_ c: Candidate, progress: ImportProgress, into r: inout Outcome) {
        guard stamp(of: c.url) == c.stamp else {
            Core.log(.imports, "auto-unpack: '\(c.name)' changed since the listing; left for the next rescan")
            return
        }
        let report = ModImporter.importArchive(c.url, progress: progress)
        guard report.ok else {
            r.failed.append(ArchiveFailure(name: c.name, stamp: c.stamp, reason: report.message, transient: report.transient))
            Core.log(.imports, "auto-unpack: '\(c.name)' stays in mods/\(report.transient ? " (tried again at the next launch)" : ""): \(report.logText)", level: .warning)
            return
        }
        r.reports.append(report)
        r.unpacked.append(c.name)
        // delete only the file that was imported (still a regular file of the same size and date)
        guard stamp(of: c.url) == c.stamp else {
            Core.log(.imports, "auto-unpack: '\(c.name)' imported (\(report.logText)) but changed meanwhile; not deleted", level: .warning)
            return
        }
        do {
            try FileManager.default.removeItem(at: c.url)
            Core.log(.imports, "auto-unpack: '\(c.name)' imported (\(report.logText)); archive deleted")
        } catch {
            Core.log(.imports, "auto-unpack: '\(c.name)' imported, but not deleted: \(Core.describe(error))", level: .warning)
            r.failed.append(ArchiveFailure(name: c.name, stamp: c.stamp,
                                           reason: L.archiveNotDeleted.f(error.localizedDescription), imported: true))
        }
    }

    /// Regular files (not links, not hidden) named *.zip / *.7z / *.rar directly in mods/. [any thread]
    nonisolated static func topLevelArchives() -> [Candidate] {
        let root = URL(fileURLWithPath: Core.modsDir, isDirectory: true)
        let keys: [URLResourceKey] = [.isRegularFileKey, .isSymbolicLinkKey, .fileSizeKey, .contentModificationDateKey]
        guard let items = try? FileManager.default.contentsOfDirectory(at: root, includingPropertiesForKeys: keys,
                                                                       options: [.skipsHiddenFiles]) else { return [] }
        var out: [Candidate] = []
        for u in items {
            let name = u.lastPathComponent
            guard !name.hasPrefix("."), ModImporter.isArchiveName(name),
                  let v = try? u.resourceValues(forKeys: Set(keys)),
                  v.isSymbolicLink != true, v.isRegularFile == true else { continue }
            out.append(Candidate(name: name, url: u,
                                 stamp: FileStamp(size: UInt64(max(0, v.fileSize ?? 0)), date: v.contentModificationDate)))
        }
        return out.sorted { $0.name.localizedStandardCompare($1.name) == .orderedAscending }
    }

    /// Size and modification time of a regular file (lstat: a link is not followed); nil for anything else.
    /// [any thread]
    nonisolated static func stamp(of url: URL) -> FileStamp? {
        guard let a = try? FileManager.default.attributesOfItem(atPath: url.path),
              a[.type] as? FileAttributeType == .typeRegular else { return nil }
        return FileStamp(size: (a[.size] as? NSNumber)?.uint64Value ?? 0, date: a[.modificationDate] as? Date)
    }

    // ---- manager.db `ui.archive_failures` ----

    nonisolated private static func load() -> [String: ArchiveFailure] {
        guard let s = Prefs.string(UIPrefs.archiveFailures), let d = s.data(using: .utf8),
              let obj = try? JSONSerialization.jsonObject(with: d) as? [String: [String: Any]] else { return [:] }
        var out: [String: ArchiveFailure] = [:]
        for (name, v) in obj {
            guard let size = (v["size"] as? NSNumber)?.uint64Value, let mtime = (v["mtime"] as? NSNumber)?.int64Value,
                  let reason = v["reason"] as? String else { continue }
            out[name] = ArchiveFailure(name: name, stamp: FileStamp(size: size, mtime: mtime), reason: reason,
                                       imported: (v["imported"] as? Bool) ?? false)
        }
        return out
    }

    nonisolated private static func save(_ failures: [String: ArchiveFailure]) {
        var obj: [String: [String: Any]] = [:]
        for (name, f) in failures where !f.transient {
            obj[name] = ["size": NSNumber(value: f.stamp.size), "mtime": NSNumber(value: f.stamp.mtime),
                         "reason": f.reason, "imported": f.imported]
        }
        guard !obj.isEmpty else { Prefs.set(UIPrefs.archiveFailures, nil); return }
        guard let d = try? JSONSerialization.data(withJSONObject: obj, options: [.sortedKeys]),
              let s = String(data: d, encoding: .utf8) else { return }
        Prefs.set(UIPrefs.archiveFailures, s)
    }

    nonisolated private static func canonicalPath(_ url: URL) -> String {
        url.standardizedFileURL.resolvingSymlinksInPath().path
    }
}

// MARK: - Unable to load

enum ModsFolderScan {
    /// The longest path below mods/ the core registers, in bytes (BD2_REL_MAX in core/internal.h).
    static let coreRelBytes = 511
    /// Levels below mods/ walked at most (the core's SCAN_MAX_DEPTH: a guard against link loops, no real tree gets there).
    static let walkDepth = 64
    /// Entries looked at in one pass at most (a huge folder that is no mod costs no more than this).
    static let walkBudget = 50_000

    /// Everything in `modsDir` the loader cannot use: files directly in it, and folders at any depth that hold no mod.
    /// `rels` = the registry (bd2ml_list_mods), `failures` = ArchiveSweep's remembered archives. Listings and stats
    /// only. [any thread]
    static func unusable(modsDir: String, rels: [String], failures: [String: ArchiveFailure]) -> [UnusableItem] {
        let fm = FileManager.default
        guard let names = try? fm.contentsOfDirectory(atPath: modsDir) else { return [] }
        // the registered mod folders, and every folder above one (Swift string equality is canonical: NFC == NFD)
        let mods = Set(rels)
        var groups = Set<String>()
        for r in rels {
            var p = (r as NSString).deletingLastPathComponent
            while !p.isEmpty, groups.insert(p).inserted { p = (p as NSString).deletingLastPathComponent }
        }
        var out: [UnusableItem] = []
        var budget = walkBudget

        /// A folder below mods/: a mod is left alone, a grouping folder is looked into, anything else is explained.
        func visit(_ path: String, _ rel: String, depth: Int) {
            if mods.contains(rel) { return }
            guard groups.contains(rel) else {
                if let kind = classifyFolder(path, rel: rel, depth: depth, budget: &budget) {
                    out.append(UnusableItem(name: rel, isFolder: true, kind: kind))
                }
                return
            }
            guard depth < walkDepth, budget > 0, let entries = try? fm.contentsOfDirectory(atPath: path) else { return }
            for e in entries where !e.hasPrefix(".") {
                budget -= 1
                if budget <= 0 { return }
                let full = (path as NSString).appendingPathComponent(e)
                var isDir: ObjCBool = false
                if fm.fileExists(atPath: full, isDirectory: &isDir), isDir.boolValue { visit(full, rel + "/" + e, depth: depth + 1) }
            }
        }

        for n in names where !n.hasPrefix(".") && n != ModsFolderNote.fileName {   // dot-entries: the core skips them too (staging folders, .DS_Store)
            let path = (modsDir as NSString).appendingPathComponent(n)
            var isDir: ObjCBool = false
            let exists = fm.fileExists(atPath: path, isDirectory: &isDir)   // follows links, like the core's stat()
            if exists && isDir.boolValue {
                visit(path, n, depth: 1)
                continue
            }
            let ext = (n as NSString).pathExtension.lowercased()
            let regular = (try? fm.attributesOfItem(atPath: path))?[.type] as? FileAttributeType == .typeRegular
            if ModImporter.archiveExtensions.contains(ext) && regular {
                // listed once the sweep failed on this very file; untried (or changed) archives are next in line
                if let f = failures[n], let st = ArchiveSweep.stamp(of: URL(fileURLWithPath: path)), st == f.stamp {
                    out.append(UnusableItem(name: n, isFolder: false, kind: .archive(f.reason)))
                }
                continue
            }
            let kind: UnusableItem.Kind
            if ext == "modfile" { kind = .rootModfile }
            else if ModImporter.unsupportedArchiveExtensions.contains(ext) { kind = .unsupportedArchive(ext) }
            else { kind = .strayFile }
            out.append(UnusableItem(name: n, isFolder: false, kind: kind))
        }
        return out.sorted { $0.name.localizedStandardCompare($1.name) == .orderedAscending }
    }

    /// Why a folder without a registered mod holds none; nil when it does hold one the way the core counts mods
    /// (the registry is about to list it). `depth`: the folder's level below mods/.
    private static func classifyFolder(_ path: String, rel: String, depth: Int, budget: inout Int) -> UnusableItem.Kind? {
        let fm = FileManager.default
        var left = budget
        var sawEntry = false
        var foundMod = false
        var several: String?
        var long: String?
        var archive: String?

        func walk(_ dir: String, _ rel: String, depth: Int) {
            guard left > 0, !foundMod, let entries = try? fm.contentsOfDirectory(atPath: dir) else { return }
            var modfiles = 0
            var subdirs: [(String, String)] = []
            for e in entries where !e.hasPrefix(".") {
                left -= 1
                if left <= 0 { break }
                sawEntry = true
                let full = (dir as NSString).appendingPathComponent(e)
                var isDir: ObjCBool = false
                guard fm.fileExists(atPath: full, isDirectory: &isDir) else { continue }
                if isDir.boolValue { subdirs.append((full, rel + "/" + e)); continue }
                let lower = e.lowercased()
                if lower.hasSuffix(".modfile") {
                    if lower != "intro.modfile" { modfiles += 1 }
                } else if archive == nil {
                    let ext = (lower as NSString).pathExtension
                    if ModImporter.archiveExtensions.contains(ext) || ModImporter.unsupportedArchiveExtensions.contains(ext) {
                        archive = rel + "/" + e
                    }
                }
            }
            if modfiles == 1 {
                // the core takes a mod at any depth, unless its path does not fit the registry
                if rel.utf8.count <= coreRelBytes { foundMod = true } else if long == nil { long = rel }
                return   // a mod folder is a leaf, like in the core's scan
            }
            if modfiles > 1 && several == nil { several = rel }
            guard depth < walkDepth else { return }
            for (full, r) in subdirs { walk(full, r, depth: depth + 1) }
        }

        walk(path, rel, depth: depth)
        budget = left
        if foundMod { return nil }
        if !sawEntry { return .emptyFolder }
        if let s = several { return .severalModfiles(s) }
        if let l = long { return .pathTooLong((l as NSString).lastPathComponent) }
        if let a = archive { return .nestedArchive(a) }
        return .noModfile
    }
}
