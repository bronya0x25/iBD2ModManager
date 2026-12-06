// Importer.swift — unpacks a mod archive (.zip, .7z or .rar) into Documents/mods/: the mod root is the folder that
// holds the `.modfile` (intro.modfile ignored), everything outside it is dropped. Archives with several mods are kept
// together: mods/<archive name>/<path below the common folder of all mod roots>.
//
// Folders (Choose Folder on the Import page): a picked folder stands for what it holds (folderItems): itself when a
// .modfile lies at its top level, otherwise every archive in it and every subfolder with a .modfile somewhere below,
// and inside a subfolder without one (a folder of archives) the same again, 4 levels deep. Each archive is imported as
// above. Each mod folder is copied in with its structure as it is (importFolder: mods/<folder>/…, a category folder of
// mods stays one), through the same duplicate check and names. A folder of that name that
// exists already is never replaced: the import goes next to it as "<name> 2", "<name> 3" … (identical content is caught
// by the content hashes below, not by the name). Imported mods are on, like any folder dropped in; ModStore.didImport
// then makes each one the variant in use for its target.
//
// Work happens on a background queue inside a hidden staging folder (mods/.bd2ml-import-*, skipped by the core's
// scanner because it starts with '.'), then moves into place in one rename. Only the main-thread hand-off
// (ModStore.didImport) talks to the core. Report texts are made here in the manager's language (L is thread-safe).
//
// Archives: the kind comes from the first bytes (a 7z or RAR renamed .zip still imports), else from the extension. A
// zip is read in-house (ZipReader.swift) and only the entries below the mod roots are extracted; 7z and RAR (RAR4 and
// RAR5) go through the core (CoreArchive.swift: list to find the roots exactly as for a zip, then extract the whole
// archive into the staging folder, both capped at ZipArchive.maxTotalUncompressed), after which the common folder of
// the roots is moved into place and junk (__MACOSX, .DS_Store, ._*) removed. Every error ends up as a localized
// report message.
//
// Duplicates (place): before anything is moved into place, every mod root in the staging folder is hashed
// (ModHashes.hash, the same definition as for installed mods) and looked up among the installed mods' cached hashes.
// With "Skip importing duplicate mods" on (manager.db `ui.skip_duplicates`, default on) an identical mod is left out
// (and an import of nothing but duplicates commits nothing); off, it is imported anyway. Installed mods whose hash is
// still pending are not compared. The hashes of the imported mods travel in the report and are recorded by
// ModStore.didImport, so they are never computed twice.
// Used by the Import page, the share sheet (OpenIn.swift) and the automatic unpacking of archives lying in mods/
// (ArchiveSweep, ModsFolder.swift).
import Foundation

enum ImportOptions {
    /// "Skip importing duplicate mods" (manager.db `ui.skip_duplicates`, default on). [any thread]
    static var skipDuplicates: Bool {
        get { Prefs.bool(UIPrefs.skipDuplicates, default: true) }
        set { Prefs.set(UIPrefs.skipDuplicates, bool: newValue) }
    }

    /// "Activate Imported Mods" (manager.db `ui.activate_imported`, default on): every mod an import brings becomes
    /// the one in use for its target, and the mod that was in use for it is switched off (one mod per target). Off: the
    /// imported mods come in switched off and nothing that is in use changes (ModStore.didImport). [any thread]
    static var activateImported: Bool {
        get { Prefs.bool(UIPrefs.activateImported, default: true) }
        set { Prefs.set(UIPrefs.activateImported, bool: newValue) }
    }
}

/// A mod left out of an import because an installed mod has the same content hash.
struct SkippedDuplicate: Equatable {
    let root: String       // the mod folder inside the import ("Pack/char000101")
    let existing: String   // rel of the identical installed mod
}

struct ImportReport: Identifiable {
    let id = UUID()
    let source: String
    let ok: Bool
    var message: String
    let rels: [String]
    let targets: [String]
    var warnings: [String]
    /// The failure may go away by itself (a file-system or memory error, not the archive's content): the automatic
    /// unpacking then tries again at the next launch instead of remembering it in manager.db.
    var transient = false
    /// Mods not imported because an identical one is installed ("Skip importing duplicate mods").
    var skipped: [SkippedDuplicate] = []
    /// Content hash of each imported mod by rel (ModStore.didImport records them with the core's folder signature).
    var hashes: [String: ModHash] = [:]
    /// Lines added after the import (ModStore.runImport: which variant is now in use).
    var notes: [String] = []
    /// `message` in English, for the log (empty: `message` is English already or was not shown).
    var logMessage = ""

    /// The outcome as the log writes it (English).
    var logText: String { logMessage.isEmpty ? message : logMessage }

    /// Nothing new: every mod in it was a duplicate.
    var onlyDuplicates: Bool { ok && rels.isEmpty && !skipped.isEmpty }
}

/// Reports one import batch from the importer's background queue to ModStore.importActivity (the floating button's
/// ring). Every call only changes the state under a lock; the newest state reaches the main queue at most ten times a
/// second (a large pack writes thousands of files). Updates for a batch that has ended are dropped there. [any thread]
final class ImportProgress: @unchecked Sendable {
    let id: Int
    private let lock = NSLock()
    private var state: ImportActivity
    private var hopPending = false
    private var lastHop: UInt64 = 0
    private static let minInterval: UInt64 = 100_000_000   // ns

    init(id: Int, archives: Int) {
        self.id = id
        state = ImportActivity(archivesTotal: max(0, archives))
    }

    var snapshot: ImportActivity {
        lock.lock()
        defer { lock.unlock() }
        return state
    }

    /// `remaining` archives are left, the one being imported included (the Open-in queue grows while it runs).
    func setRemaining(_ remaining: Int) { update { $0.archivesTotal = $0.archivesDone + max(0, remaining) } }
    /// The archive being imported has `count` files to write.
    func setFileTotal(_ count: Int) { update { $0.fileTotal = max(0, count); $0.fileDone = 0 } }
    /// One more of them is written.
    func fileWritten() { update { $0.fileDone += 1 } }
    /// The archive is finished (imported, left out or failed).
    func archiveDone() { update { $0.archivesDone += 1; $0.fileDone = 0; $0.fileTotal = 0 } }

    private func update(_ change: (inout ImportActivity) -> Void) {
        lock.lock()
        change(&state)
        let schedule = !hopPending
        hopPending = true
        let now = DispatchTime.now().uptimeNanoseconds
        let wait = lastHop + Self.minInterval > now ? lastHop + Self.minInterval - now : 0
        lock.unlock()
        guard schedule else { return }   // the hop already on its way takes this state too
        DispatchQueue.main.asyncAfter(deadline: .now() + .nanoseconds(Int(wait))) {
            self.lock.lock()
            self.hopPending = false
            self.lastHop = DispatchTime.now().uptimeNanoseconds
            let s = self.state
            self.lock.unlock()
            MainActor.assumeIsolated { ModStore.shared.importBatchProgressed(self.id, s) }
        }
    }
}

enum ImportError: LocalizedError {
    case noModfile
    case io(String)

    var errorDescription: String? {
        switch self {
        case .noModfile: return L.errNoModfile.s
        case .io(let s): return s
        }
    }
}

extension ImportError: LogDescribable {
    var logDescription: String {
        switch self {
        case .noModfile: return L.errNoModfile.en
        case .io(let s): return s
        }
    }
}

enum ModImporter {
    // MARK: mod-root detection (shared by every kind)

    private struct Layout {
        let base: [String]        // common folder of all mod roots (components relative to the source)
        let roots: [[String]]     // folders holding exactly the modfiles
        let rootTargets: [[String]: [String]]   // modfile stems per root
        let warnings: [String]
        let logWarnings: [String]   // the same in English
        var targets: [String] { roots.flatMap { rootTargets[$0] ?? [] } }
    }

    private static func isModfile(_ name: String) -> Bool {
        let l = name.lowercased()
        return l.hasSuffix(".modfile") && l != "intro.modfile"
    }

    /// `keepTop`: the common folder of the roots stays where it is (a picked folder keeps its structure: a folder of
    /// one mod in a category folder stays `<category>/<mod>/…`). An archive drops the folders above it.
    private static func layout(files: [[String]], keepTop: Bool = false) throws -> Layout {
        var byFolder: [[String]: [String]] = [:]
        for f in files where !f.isEmpty && isModfile(f.last!) {
            byFolder[Array(f.dropLast()), default: []].append(f.last!)
        }
        guard !byFolder.isEmpty else { throw ImportError.noModfile }
        var warnings: [String] = [], logWarnings: [String] = []
        var roots: [[String]] = []
        var rootTargets: [[String]: [String]] = [:]
        for (folder, modfiles) in byFolder.sorted(by: { $0.key.joined(separator: "/") < $1.key.joined(separator: "/") }) {
            roots.append(folder)
            if modfiles.count > 1 {
                warnings.append(L.warnSeveralModfiles.f(folder.isEmpty ? L.topLevel.s : folder.joined(separator: "/"), "\(modfiles.count)"))
                logWarnings.append(L.warnSeveralModfiles.fen(folder.isEmpty ? L.topLevel.en : folder.joined(separator: "/"), "\(modfiles.count)"))
            }
            rootTargets[folder] = modfiles.map { String($0.dropLast(".modfile".count)).lowercased() }
        }
        var base = roots[0]
        for r in roots.dropFirst() {
            var n = 0
            while n < base.count, n < r.count, base[n] == r[n] { n += 1 }
            base = Array(base.prefix(n))
        }
        if keepTop { base = [] }
        return Layout(base: base, roots: roots, rootTargets: rootTargets, warnings: warnings, logWarnings: logWarnings)
    }

    private static func cleanName(_ s: String) -> String {
        var n = s.replacingOccurrences(of: "/", with: "_").replacingOccurrences(of: ":", with: "_")
        while n.hasPrefix(".") { n.removeFirst() }
        n = n.trimmingCharacters(in: .whitespacesAndNewlines)
        return n.isEmpty ? "Imported mod" : n   // a folder name, not UI text
    }

    /// Picks mods/<name>, or "<name> 2", "<name> 3", ... next to an existing folder of that name: an import never
    /// replaces a folder (identical content is caught by the content hashes instead, see place).
    private static func destination(for name: String, mods: URL) -> URL {
        let fm = FileManager.default
        let first = mods.appendingPathComponent(name, isDirectory: true)
        if !fm.fileExists(atPath: first.path) { return first }
        var i = 2
        while true {
            let u = mods.appendingPathComponent("\(name) \(i)", isDirectory: true)
            if !fm.fileExists(atPath: u.path) { return u }
            i += 1
        }
    }

    private static func makeStaging(in mods: URL) throws -> URL {
        let s = mods.appendingPathComponent(".bd2ml-import-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: s, withIntermediateDirectories: true)
        return s
    }

    /// The staged payload (the common folder of all mod roots) -> duplicate check -> mods/<destName>. Throws only for
    /// file-system errors of the final move.
    private static func place(payload: URL, lay: Layout, destName: String, source: String, fileCount: Int,
                              logName: String) throws -> ImportReport {
        let fm = FileManager.default
        let mods = URL(fileURLWithPath: Core.modsDir, isDirectory: true)
        for w in lay.logWarnings { Core.log(.imports, "\(logName): \(w)", level: .warning) }
        let skipDuplicates = ImportOptions.skipDuplicates
        let installed = ModHashes.shared.installedIndex()
        var keep: [[String]] = []                  // roots relative to the payload
        var hashes: [[String]: ModHash] = [:]
        var skipped: [SkippedDuplicate] = []
        var skippedRoots: [[String]] = []
        var skippedFiles = 0
        for root in lay.roots {
            let rel = Array(root.dropFirst(lay.base.count))
            var dir = payload
            for c in rel { dir.appendPathComponent(c, isDirectory: true) }
            let h = try? ModHashes.hash(folder: dir)
            if let h = h, let existing = installed[h.hash]?.first {
                let shown = root.isEmpty ? destName : root.joined(separator: "/")
                if skipDuplicates {
                    skipped.append(SkippedDuplicate(root: shown, existing: existing))
                    skippedRoots.append(rel)
                    skippedFiles += h.files
                    Core.log(.imports, "\(logName): '\(shown)' is identical to 'mods/\(existing)'; skipped")
                    continue
                }
                Core.log(.imports, "\(logName): '\(shown)' is identical to 'mods/\(existing)'; imported anyway (duplicates allowed)")
            }
            keep.append(rel)
            if let h = h { hashes[rel] = h }
        }
        // a skipped root that is the payload itself (or holds kept roots below it) cannot be taken out on its own
        while !keep.isEmpty, let i = skippedRoots.firstIndex(where: { r in keep.contains { $0.starts(with: r) } }) {
            keep.append(skippedRoots.remove(at: i))
            skipped.remove(at: i)
        }
        if keep.isEmpty {
            Core.log(.imports, "\(logName): nothing new, \(skipped.count) duplicate(s) of installed mods")
            var r = ImportReport(source: source, ok: true, message: L.dupAllSkipped.n(skipped.count, names(skipped)),
                                 rels: [], targets: [], warnings: lay.warnings, skipped: skipped)
            r.logMessage = L.dupAllSkipped.nen(skipped.count, names(skipped))
            return r
        }
        for r in skippedRoots {
            var dir = payload
            for c in r { dir.appendPathComponent(c, isDirectory: true) }
            try? fm.removeItem(at: dir)
            ModStore.removeEmptyParents(of: dir, stopAt: payload.standardizedFileURL)
        }
        let dest = destination(for: destName, mods: mods)
        try fm.moveItem(at: payload, to: dest)
        let keptRoots = lay.roots.filter { keep.contains(Array($0.dropFirst(lay.base.count))) }
        var relHashes: [String: ModHash] = [:]
        let rels = keptRoots.map { root -> String in
            let rel = Array(root.dropFirst(lay.base.count))
            let r = ([dest.lastPathComponent] + rel).joined(separator: "/")
            if let h = hashes[rel] { relHashes[r] = h }
            return r
        }
        let targets = keptRoots.flatMap { lay.rootTargets[$0] ?? [] }
        let shownTargets = targets.prefix(20).joined(separator: ", ") + (targets.count > 20 ? " (+\(targets.count - 20))" : "")
        Core.log(.imports, "\(logName) -> 'mods/\(dest.lastPathComponent)' (" + (fileCount > 0 ? "\(fileCount - skippedFiles) files; " : "")
                 + "\(targets.count) mod(s): \(shownTargets))"
                 + (skipped.isEmpty ? "" : "; \(skipped.count) duplicate(s) skipped"))
        var message = L.reportImported.f("mods/" + dest.lastPathComponent)
        var logMessage = L.reportImported.fen("mods/" + dest.lastPathComponent)
        if fileCount > 0 {
            message += " — " + L.fileCount.n(fileCount - skippedFiles)
            logMessage += " — " + L.fileCount.nen(fileCount - skippedFiles)
        }
        if !skipped.isEmpty {
            message += L.toastJoin.s + L.dupSkipped.n(skipped.count, names(skipped))
            logMessage += L.toastJoin.en + L.dupSkipped.nen(skipped.count, names(skipped))
        }
        var r = ImportReport(source: source, ok: true, message: message, rels: rels, targets: targets,
                             warnings: lay.warnings, skipped: skipped, hashes: relHashes)
        r.logMessage = logMessage
        return r
    }

    /// The installed mods that skipped mods duplicate, as folder names ("A, B +1 more").
    static func names(_ skipped: [SkippedDuplicate]) -> String {
        ModWatch.names(skipped.map { $0.existing })
    }

    // MARK: dispatch by kind

    /// Archives the importer unpacks (Import page, share sheet, automatic unpacking of mods/).
    static let archiveExtensions: Set<String> = ["zip", "7z", "rar"]
    /// Archive extensions nothing here can read; the user is told to extract them first.
    static let unsupportedArchiveExtensions: Set<String> = ["tar", "gz", "tgz", "xz", "bz2"]

    static func isArchiveName(_ name: String) -> Bool {
        archiveExtensions.contains((name as NSString).pathExtension.lowercased())
    }

    /// A file picked on the Import page: a .zip, .7z or .rar is imported; other archives get a clear "extract it first"
    /// report, anything else "not an archive". `progress` gets the archive's file count and each file written.
    /// Picked items are opened where they are (0.7.1; before, Choose Files had iOS copy each archive into the app
    /// first): the read is coordinated, so a file in iCloud Drive that is not on the device yet is downloaded first, and
    /// the unpacked mods are written to the mods folder. The picked file itself is never changed or deleted.
    /// [any thread]
    static func importPicked(_ url: URL, progress: ImportProgress? = nil) -> ImportReport {
        let scoped = url.startAccessingSecurityScopedResource()
        defer { if scoped { url.stopAccessingSecurityScopedResource() } }
        var report: ImportReport?
        var error: NSError?
        NSFileCoordinator(filePresenter: nil).coordinate(readingItemAt: url, options: [.withoutChanges], error: &error) { u in
            report = importPickedItem(u, progress: progress)
        }
        if let r = report { return r }
        if let e = error { Core.log(.imports, "'\(url.lastPathComponent)': coordinated read failed (\(Core.describe(e))); read directly", level: .warning) }
        return importPickedItem(url, progress: progress)   // a local file reads all the same
    }

    private static func importPickedItem(_ url: URL, progress: ImportProgress?) -> ImportReport {
        var isDir: ObjCBool = false
        if FileManager.default.fileExists(atPath: url.path, isDirectory: &isDir), isDir.boolValue {
            return importFolder(url, progress: progress)
        }
        let exists = FileManager.default.fileExists(atPath: url.path, isDirectory: &isDir) && !isDir.boolValue
        let ext = url.pathExtension.lowercased()
        if archiveExtensions.contains(ext) || (exists && archiveKind(url) != nil) {
            return importArchive(url, progress: progress)
        }
        let name = url.lastPathComponent
        if unsupportedArchiveExtensions.contains(ext) {
            Core.log(.imports, "'\(name)': skipped (.\(ext) archives are not supported)", level: .warning)
            var r = ImportReport(source: name, ok: false, message: L.errUnsupportedArchive.f(ext), rels: [], targets: [], warnings: [])
            r.logMessage = L.errUnsupportedArchive.fen(ext)
            return r
        }
        var r = ImportReport(source: name, ok: false, message: exists ? L.errNotAnArchive.s : L.errNotAccessible.s,
                             rels: [], targets: [], warnings: [])
        r.logMessage = exists ? L.errNotAnArchive.en : L.errNotAccessible.en
        Core.log(.imports, "'\(name)': not imported: \(r.logMessage)", level: .warning)
        return r
    }

    enum ArchiveKind { case zip, sevenZip, rar }

    /// The archive kind from the file's signature (first 8 bytes), nil when it is none of them: zip "PK\3\4" (or the
    /// empty-archive "PK\5\6"), 7z "7z\xBC\xAF\x27\x1C", RAR4 "Rar!\x1A\x07\x00", RAR5 "Rar!\x1A\x07\x01\x00".
    static func archiveKind(_ url: URL) -> ArchiveKind? {
        guard let h = try? FileHandle(forReadingFrom: url) else { return nil }
        defer { try? h.close() }
        guard let d = try? h.read(upToCount: 8), d.count >= 4 else { return nil }
        let b = [UInt8](d)
        if b.starts(with: [0x37, 0x7A, 0xBC, 0xAF, 0x27, 0x1C]) { return .sevenZip }
        if b.starts(with: [0x52, 0x61, 0x72, 0x21, 0x1A, 0x07, 0x00]) { return .rar }
        if b.starts(with: [0x52, 0x61, 0x72, 0x21, 0x1A, 0x07, 0x01, 0x00]) { return .rar }
        if b[0] == 0x50, b[1] == 0x4B, (b[2] == 3 && b[3] == 4) || (b[2] == 5 && b[3] == 6) { return .zip }
        return nil
    }

    /// A .zip, .7z or .rar file: by signature, else by extension (an unreadable or truncated file then fails with the
    /// matching reader's message). [any thread]
    static func importArchive(_ url: URL, progress: ImportProgress? = nil) -> ImportReport {
        let byName: ArchiveKind
        switch url.pathExtension.lowercased() {
        case "7z": byName = .sevenZip
        case "rar": byName = .rar
        default: byName = .zip
        }
        switch archiveKind(url) ?? byName {
        case .zip: return importZip(url, progress: progress)
        case .sevenZip: return importCoreArchive(url, format: .sevenZip, progress: progress)
        case .rar: return importCoreArchive(url, format: .rar, progress: progress)
        }
    }

    // MARK: zip

    static func importZip(_ url: URL, progress: ImportProgress? = nil) -> ImportReport {
        let name = url.lastPathComponent
        let mods = URL(fileURLWithPath: Core.modsDir, isDirectory: true)
        var staging: URL?
        defer { if let s = staging { try? FileManager.default.removeItem(at: s) } }
        do {
            try FileManager.default.createDirectory(at: mods, withIntermediateDirectories: true)
            let zip = try ZipArchive(url: url)
            let files = zip.entries.filter { !$0.isDirectory && !$0.isJunk }
            let lay = try layout(files: files.map { $0.components })
            let selected = files.filter { !$0.isSymlink && $0.components.count > lay.base.count && Array($0.components.prefix(lay.base.count)) == lay.base }
            let total = selected.reduce(UInt64(0)) { $0 &+ $1.uncompressedSize }
            guard total < ZipArchive.maxTotalUncompressed else { throw ZipError.tooLarge }
            progress?.setFileTotal(selected.count)

            let st = try makeStaging(in: mods)
            staging = st
            let payload = st.appendingPathComponent("payload", isDirectory: true)
            try FileManager.default.createDirectory(at: payload, withIntermediateDirectories: true)
            for e in selected {
                let relComponents = e.components.dropFirst(lay.base.count)
                var dst = payload
                for c in relComponents { dst.appendPathComponent(c) }
                try zip.extract(e, to: dst)
                progress?.fileWritten()
            }
            var report = try place(payload: payload, lay: lay, destName: cleanName((name as NSString).deletingPathExtension),
                                   source: name, fileCount: selected.count, logName: "'\(name)'")
            let links = files.filter { $0.isSymlink }.count
            if links > 0 {
                report.warnings.append(L.warnSymlinks.n(links))
                Core.log(.imports, "'\(name)': \(L.warnSymlinks.nen(links))", level: .warning)
            }
            return report
        } catch {
            return failed(name, error)
        }
    }

    // MARK: folders

    /// What a picked folder holds to import, in name order (see the file header). Hidden files, macOS metadata, symbolic
    /// links and other files are left out. An empty result means there is nothing to import: the caller imports the
    /// folder itself, which then fails with "no .modfile". [any thread; the caller holds the folder's security scope]
    static func folderItems(_ dir: URL) -> [URL] {
        let top = (try? FileManager.default.contentsOfDirectory(atPath: dir.path)) ?? []
        if top.contains(where: isModfile) { return [dir] }
        return folderItems(in: dir, depth: 0)
    }

    private static func folderItems(in dir: URL, depth: Int) -> [URL] {
        let keys: [URLResourceKey] = [.isDirectoryKey, .isSymbolicLinkKey]
        guard let children = try? FileManager.default.contentsOfDirectory(at: dir, includingPropertiesForKeys: keys,
                                                                          options: [.skipsHiddenFiles]) else { return [] }
        var out: [URL] = []
        let sorted = children.sorted { $0.lastPathComponent.localizedStandardCompare($1.lastPathComponent) == .orderedAscending }
        for u in sorted where u.lastPathComponent != "__MACOSX" {
            let v = try? u.resourceValues(forKeys: Set(keys))
            if v?.isSymbolicLink == true { continue }
            if v?.isDirectory == true {
                if hasModfile(below: u) { out.append(u) }
                else if depth < 3 { out += folderItems(in: u, depth: depth + 1) }
            } else if isArchiveName(u.lastPathComponent) || unsupportedArchiveExtensions.contains(u.pathExtension.lowercased()) {
                out.append(u)   // an unsupported one gets its "extract it first" report
            }
        }
        return out
    }

    private static func hasModfile(below dir: URL) -> Bool {
        guard let en = FileManager.default.enumerator(at: dir, includingPropertiesForKeys: nil, options: [.skipsHiddenFiles]) else { return false }
        for case let u as URL in en where isModfile(u.lastPathComponent) { return true }
        return false
    }

    /// Copies an unpacked mod folder (or a folder of several mods) into mods/<folder name> with its structure as it is,
    /// through the same staging, duplicate check and names as an archive.
    static func importFolder(_ dir: URL, progress: ImportProgress? = nil) -> ImportReport {
        let name = dir.lastPathComponent
        let fm = FileManager.default
        let mods = URL(fileURLWithPath: Core.modsDir, isDirectory: true)
        var staging: URL?
        defer { if let s = staging { try? fm.removeItem(at: s) } }
        do {
            try fm.createDirectory(at: mods, withIntermediateDirectories: true)
            guard let en = fm.enumerator(atPath: dir.path) else { throw ImportError.io(L.errNotAccessible.s) }
            var files: [[String]] = []
            var links = 0
            while let rel = en.nextObject() as? String {
                let parts = rel.split(separator: "/").map(String.init)
                guard let last = parts.last else { continue }
                let type = en.fileAttributes?[.type] as? FileAttributeType
                if last.hasPrefix(".") || last == "__MACOSX" {   // hidden files and macOS metadata, as in an archive
                    if type == .typeDirectory { en.skipDescendants() }
                    continue
                }
                if type == .typeSymbolicLink { links += 1; continue }
                if type == .typeRegular { files.append(parts) }
            }
            let lay = try layout(files: files, keepTop: true)
            let selected = files
            progress?.setFileTotal(selected.count)
            let st = try makeStaging(in: mods)
            staging = st
            let payload = st.appendingPathComponent("payload", isDirectory: true)
            for f in selected {
                var src = dir
                for c in f { src.appendPathComponent(c) }
                var dst = payload
                for c in f { dst.appendPathComponent(c) }
                try fm.createDirectory(at: dst.deletingLastPathComponent(), withIntermediateDirectories: true)
                try fm.copyItem(at: src, to: dst)
                progress?.fileWritten()
            }
            var report = try place(payload: payload, lay: lay, destName: cleanName(name), source: name,
                                   fileCount: selected.count, logName: "'\(name)' (folder)")
            if links > 0 {
                report.warnings.append(L.warnSymlinks.n(links))
                Core.log(.imports, "'\(name)' (folder): \(L.warnSymlinks.nen(links))", level: .warning)
            }
            return report
        } catch {
            return failed(name, error)
        }
    }

    /// Errors about the archive itself (format, damage, password, size, no mod inside) stay until the file changes;
    /// anything else (cannot read or write, out of memory) may not.
    static func isTransient(_ error: Error) -> Bool {
        if error is ZipError || error is ImportError { return false }
        if let e = error as? CoreArchiveError { return e.isTransient }
        return true
    }

    /// The failure report of an archive (logged as E with the English reason and the error's code).
    private static func failed(_ name: String, _ error: Error) -> ImportReport {
        let why = Core.describe(error)
        Core.log(.imports, "'\(name)': failed: \(why)", level: .error)
        var r = ImportReport(source: name, ok: false, message: error.localizedDescription,
                             rels: [], targets: [], warnings: [], transient: isTransient(error))
        r.logMessage = why
        return r
    }

    /// Lists the mod targets inside a zip without extracting it (reads only the central directory).
    static func peekZip(_ url: URL) -> [String]? {
        guard let zip = try? ZipArchive(url: url) else { return nil }
        let names = zip.entries.filter { !$0.isDirectory && !$0.isJunk && isModfile($0.lastComponent) }
            .map { String($0.lastComponent.dropLast(".modfile".count)).lowercased() }
        return names
    }

    // MARK: 7z and RAR (through the core)

    static func importCoreArchive(_ url: URL, format: CoreArchiveFormat, progress: ImportProgress? = nil) -> ImportReport {
        let name = url.lastPathComponent
        let fm = FileManager.default
        let mods = URL(fileURLWithPath: Core.modsDir, isDirectory: true)
        var staging: URL?
        defer { if let s = staging { try? fm.removeItem(at: s) } }
        do {
            try fm.createDirectory(at: mods, withIntermediateDirectories: true)
            let entries = try CoreArchive.list(url, format: format)
            let files = entries.filter { !$0.isDirectory && !$0.isJunk }
            let lay = try layout(files: files.map { $0.components })
            // everything is unpacked (the core has no per-entry extraction), so the cap covers the whole archive
            let total = entries.filter { !$0.isDirectory }.reduce(UInt64(0)) { $0 &+ $1.size }
            guard total < ZipArchive.maxTotalUncompressed else { throw ZipError.tooLarge }
            progress?.setFileTotal(entries.filter { !$0.isDirectory }.count)   // the core writes every file
            let selected = files.filter { $0.components.count > lay.base.count && Array($0.components.prefix(lay.base.count)) == lay.base }

            let st = try makeStaging(in: mods)
            staging = st
            let unpacked = st.appendingPathComponent("unpacked", isDirectory: true)
            try CoreArchive.extract(url, format: format, to: unpacked, maxTotal: ZipArchive.maxTotalUncompressed,
                                    progress: progress)
            var base = unpacked
            for c in lay.base { base.appendPathComponent(c, isDirectory: true) }
            let payload = st.appendingPathComponent("payload", isDirectory: true)
            try fm.moveItem(at: base, to: payload)
            removeJunk(in: payload)
            return try place(payload: payload, lay: lay, destName: cleanName((name as NSString).deletingPathExtension),
                             source: name, fileCount: selected.count, logName: "'\(name)' (\(format.rawValue))")
        } catch {
            return failed(name, error)
        }
    }

    /// Lists the mod targets inside a 7z without extracting it (reads only the headers).
    static func peek7z(_ url: URL) -> [String]? { peekCoreArchive(url, format: .sevenZip) }

    /// Lists the mod targets inside a RAR without extracting it (reads only the headers).
    static func peekRar(_ url: URL) -> [String]? { peekCoreArchive(url, format: .rar) }

    private static func peekCoreArchive(_ url: URL, format: CoreArchiveFormat) -> [String]? {
        guard let entries = try? CoreArchive.list(url, format: format) else { return nil }
        return entries.filter { !$0.isDirectory && !$0.isJunk && isModfile($0.lastComponent) }
            .map { String($0.lastComponent.dropLast(".modfile".count)).lowercased() }
    }

    /// Deletes macOS metadata (__MACOSX folders, .DS_Store, ._* files) inside a staged payload; the zip path never
    /// extracts them in the first place. Only ever called on the importer's own staging folder.
    private static func removeJunk(in dir: URL) {
        let fm = FileManager.default
        guard let en = fm.enumerator(at: dir, includingPropertiesForKeys: nil, options: []) else { return }
        var junk: [URL] = []
        for case let u as URL in en {
            let n = u.lastPathComponent
            if n == "__MACOSX" { junk.append(u); en.skipDescendants() }
            else if n == ".DS_Store" || n.hasPrefix("._") { junk.append(u) }
        }
        for u in junk { try? fm.removeItem(at: u) }
    }
}
