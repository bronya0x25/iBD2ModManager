// DiagnosticsExport.swift — Settings › Export Diagnostics: one zip file with what a bug report needs, offered with the
// system share sheet (UIActivityViewController; the Mac share menu under PlayCover).
//
// CONTENTS (bd2modloader-diagnostics-<yyyyMMdd-HHmm>.zip, entries "stored" with their CRC-32, no third-party code)
//   bd2modloader.log, bd2modloader.log.1      the log and its previous generation, when present
//   memory.csv, memory.csv.1                  the core's memory samples, when present
//   memory_timeline.csv                       Settings › Memory's timeline (bd2ml_memory_history: the last hour), one row
//                                             per 5 s sample and per memory event, oldest first, in memory.csv's style
//                                             (timelineCSV)
//   memory_census.txt                         the memory census, asked for right before the zip is made (freshCensus:
//                                             it runs on the game's next frame; the export waits up to 5 s for it, then
//                                             takes whatever census is there)
//   diagnostics.txt                           bd2ml_status_detail()
//   settings.txt                              every manager.db key the manager knows (the core's texture / bake /
//                                             skeleton settings, the ui.* preferences) through bd2ml_pref_get
//   mods.txt                                  the registry as the Mods tab sees it, the file checks, "Unable to Load"
//   device.txt                                versions, OS, device model, free disk space, the memory-limit entitlement
// Nothing else is read: never the game's own files or anything of the account. Files larger than 64 MiB keep their
// tail. The zip is written to a folder of the temporary directory that is emptied before each export.
import Foundation
import UIKit

enum DiagnosticsExport {
    /// manager.db keys the core reads (bd2ml.h, "Manager preferences").
    static let coreKeys = ["vanilla_pages", "bake_pages", "bake_parallel", "astc_block", "trim_mb",
                           "convert_skel", "resource_level", "voice_actor_names"]
    private static let maxFileBytes = 64 << 20
    private static let maxValueBytes = 64 << 10

    /// What the export reads from the main thread; the rest is read on the background queue.
    struct Snapshot {
        let date: Date
        let mods: [ModEntry]
        let issues: [String: [String]]
        let unusable: [UnusableItem]
        let status: LoaderStatus
        let limitEntitled: Bool?
        let platform: String
        let osName: String
        let osVersion: String
        let language: String
    }

    struct Result {
        let url: URL
        let files: [String]
        let bytes: Int
    }

    /// Asks the core for a memory census and calls `done` on the main thread once it has been written (true) or after
    /// `timeout` (false): the census runs on the game's next frame, at most one per 15 s, so a second export soon after
    /// the first may wait the whole time; without the game's runtime there is none to wait for.
    @MainActor static func freshCensus(timeout: TimeInterval = 5, done: @escaping @MainActor (Bool) -> Void) {
        guard ModStore.shared.status.runtimeReady else {
            Core.log(.ui, "diagnostics: no memory census (the game's runtime is not up); the export carries the last one, if any")
            done(false)
            return
        }
        let before = Core.memoryCensusCount
        let start = CACurrentMediaTime()
        Core.memoryCensus()
        func poll() {
            let ms = Int((CACurrentMediaTime() - start) * 1000)
            if Core.memoryCensusCount != before {
                Core.log(.ui, "diagnostics: memory census written after \(ms) ms")
                done(true)
            } else if CACurrentMediaTime() - start >= timeout {
                Core.log(.ui, "diagnostics: no new memory census within \(ms) ms; the export carries the last one, if any")
                done(false)
            } else {
                DispatchQueue.main.asyncAfter(deadline: .now() + 0.1) { MainActor.assumeIsolated { poll() } }
            }
        }
        poll()
    }

    @MainActor static func snapshot() -> Snapshot {
        let store = ModStore.shared
        store.refresh()
        let d = UIDevice.current
        return Snapshot(date: Date(), mods: store.mods, issues: store.issues, unusable: store.unusable,
                        status: store.status, limitEntitled: store.memory.limitEntitled,
                        platform: ModStore.isMac ? "Mac (PlayCover, Mac Catalyst)" : d.model,
                        osName: d.systemName, osVersion: d.systemVersion,
                        language: store.language.rawValue + (L10n.isAutomatic
                            ? " (automatic; the game's language: \(Core.gameLanguage?.rawValue ?? "not known yet"))" : " (chosen)"))
    }

    /// memory_timeline.csv: the timeline as Settings › Memory draws it, in memory.csv's style (local time, whole MiB).
    /// `row` is sample (every 5 s, and on both sides of a change of the memory limit) or an event: warning, critical,
    /// normal (the phone's pressure level changing) or app_warning (a memory warning iOS sent the app). `t_s` is the
    /// core's clock (seconds since the loader started). mods_mib is the loader's own mod objects within the footprint;
    /// limit_mib the memory limit in force and usable_mib that minus the game's margin (both empty without a limit, on
    /// a Mac); evicted_mib the mod objects evicted since the sample before. An event row carries the footprint only.
    /// `date` is the wall-clock time of the history's `now`.
    static func timelineCSV(_ h: MemoryHistory, at date: Date) -> String {
        let f = DateFormatter()
        f.locale = Locale(identifier: "en_US_POSIX")
        f.dateFormat = "yyyy-MM-dd'T'HH:mm:ss"
        func stamp(_ t: Double) -> String { f.string(from: date.addingTimeInterval(t - h.now)) + "," + String(format: "%.1f", t) }
        func mib(_ v: Float) -> String { String(format: "%.0f", v) }
        var rows: [(t: Double, order: Int, line: String)] = []   // samples before events at the same moment
        for s in h.samples {
            let limit = s.limit > 0 ? mib(s.limit) : "", usable = h.usable(s).map(mib) ?? ""
            rows.append((s.t, 0, "\(stamp(s.t)),sample,\(mib(s.footprint)),\(mib(s.mods)),\(limit),\(usable),\(mib(s.evicted))"))
        }
        for e in h.events {
            let kind: String
            switch e.kind {
            case .normal: kind = "normal"
            case .warning: kind = "warning"
            case .critical: kind = "critical"
            case .iosWarning: kind = "app_warning"
            }
            rows.append((e.t, 1, "\(stamp(e.t)),\(kind),\(mib(e.footprint)),,,,"))
        }
        rows.sort { ($0.t, $0.order) < ($1.t, $1.order) }
        return "time,t_s,row,footprint_mib,mods_mib,limit_mib,usable_mib,evicted_mib\n" + rows.map { $0.line + "\n" }.joined()
    }

    /// [any thread] Builds the zip; throws when it cannot be written.
    static func build(_ s: Snapshot) throws -> Result {
        var zip = StoredZip(date: s.date)
        var files: [String] = []
        func add(_ name: String, _ data: Data) {
            zip.add(name, data)
            files.append(name)
        }
        func addFile(_ name: String, _ path: String) {
            guard let d = try? Data(contentsOf: URL(fileURLWithPath: path), options: .mappedIfSafe) else { return }
            add(name, d.count > maxFileBytes ? Data(d.suffix(maxFileBytes)) : d)
        }
        let log = Core.logPath
        let dir = (log as NSString).deletingLastPathComponent
        addFile("bd2modloader.log", log)
        addFile("bd2modloader.log.1", log + ".1")
        addFile("memory.csv", (dir as NSString).appendingPathComponent("memory.csv"))
        addFile("memory.csv.1", (dir as NSString).appendingPathComponent("memory.csv.1"))
        let mem = Core.health().1
        add("memory_timeline.csv", Data(timelineCSV(mem.history, at: Date()).utf8))
        addFile("memory_census.txt", (Core.baseDir as NSString).appendingPathComponent("memory_census.txt"))
        add("diagnostics.txt", Data(Core.statusDetail().utf8))
        add("settings.txt", Data(settingsText().utf8))
        add("mods.txt", Data(modsText(s).utf8))
        add("device.txt", Data(deviceText(s).utf8))

        let stamp = DateFormatter()
        stamp.locale = Locale(identifier: "en_US_POSIX")
        stamp.dateFormat = "yyyyMMdd-HHmm"
        let folder = FileManager.default.temporaryDirectory.appendingPathComponent("bd2ml-diagnostics", isDirectory: true)
        try? FileManager.default.removeItem(at: folder)   // earlier exports
        try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
        let url = folder.appendingPathComponent("bd2modloader-diagnostics-\(stamp.string(from: s.date)).zip")
        let data = zip.finished()
        try data.write(to: url, options: .atomic)
        return Result(url: url, files: files, bytes: data.count)
    }

    // ---- texts ----

    private static func settingsText() -> String {
        var out = "# manager.db settings the manager knows (bd2ml_pref_get); \"(not set)\" = the default\n\n# core\n"
        func line(_ k: String) {
            guard let v = Prefs.string(k) else { out += "\(k) = (not set)\n"; return }
            let bytes = v.utf8.count
            out += bytes > maxValueBytes ? "\(k) = \(String(v.prefix(maxValueBytes))) … (cut, \(bytes) bytes)\n" : "\(k) = \(v)\n"
        }
        coreKeys.forEach(line)
        out += "\n# manager (ui.*)\n"
        UIPrefs.all.forEach(line)
        return out
    }

    private static func modsText(_ s: Snapshot) -> String {
        let inUse = s.mods.filter { $0.isActive }.count
        var out = "# mods as the Mods tab sees them: \(s.mods.count) folder(s), \(inUse) in use\n"
        out += "# target\tfolder (in mods/)\tswitch\tstate\tkind\tfile check\n"
        for m in s.mods {
            let state: String
            if m.failed { state = "load failed" }
            else if m.isActive { state = m.loaded ? "in use, loaded" : "in use, not loaded yet" }
            else if m.enabled { state = "shadowed by another variant" }
            else { state = m.loaded ? "off (still cached)" : "off" }
            let kind = m.special ? "textures (special)" : m.spine ? "spine" : "rules only"
            let issues = (s.issues[m.folder] ?? []).joined(separator: "; ")
            out += [m.name, m.rel, m.enabled ? "on" : "off", state, kind, issues.isEmpty ? "-" : issues].joined(separator: "\t") + "\n"
        }
        out += "\n# Unable to Load (top level of mods/): \(s.unusable.count)\n"
        for u in s.unusable { out += "\(u.name)\(u.isFolder ? "/" : "")\t\(u.kind)\n" }
        return out
    }

    private static func deviceText(_ s: Snapshot) -> String {
        let iso = ISO8601DateFormatter()
        iso.timeZone = .current
        var free = "unknown"
        if let v = try? URL(fileURLWithPath: Core.baseDir).resourceValues(forKeys: [.volumeAvailableCapacityForImportantUsageKey,
                                                                                    .volumeTotalCapacityKey]),
           let avail = v.volumeAvailableCapacityForImportantUsage {
            free = gib(Double(avail)) + (v.volumeTotalCapacity.map { " of " + gib(Double($0)) } ?? "")
        }
        let entitled = s.limitEntitled.map { $0 ? "yes" : "no" } ?? "unknown"
        let lines = [
            "exported: \(iso.string(from: s.date)) (time zone \(TimeZone.current.identifier))",
            "manager: \(BD2UIInfo.version)",
            "loader: \(s.status.loaderVersion) (API \(s.status.apiVersion))",
            "build: \(Core.buildId)",
            "game: \(s.status.gameVersion)",
            "platform: \(s.platform)",
            "OS: \(s.osName) \(s.osVersion) (\(ProcessInfo.processInfo.operatingSystemVersionString))",
            "device: \(sysctl("hw.machine") ?? "?") / \(sysctl("hw.model") ?? "?")",
            "physical memory: \(gib(Double(ProcessInfo.processInfo.physicalMemory)))",
            "free disk space: \(free)",
            "increased-memory-limit entitlement: \(entitled)",
            "manager language: \(s.language) (system \(Locale.preferredLanguages.first ?? "?"))",
        ]
        return lines.joined(separator: "\n") + "\n"
    }

    private static func gib(_ bytes: Double) -> String { String(format: "%.1f GiB", bytes / 1_073_741_824) }

    private static func sysctl(_ name: String) -> String? {
        var size = 0
        guard sysctlbyname(name, nil, &size, nil, 0) == 0, size > 0 else { return nil }
        var buf = [CChar](repeating: 0, count: size)
        guard sysctlbyname(name, &buf, &size, nil, 0) == 0 else { return nil }
        return String(cString: buf)
    }
}

/// A zip archive of "stored" (uncompressed) entries with UTF-8 names and CRC-32 (ZipReader's CRC32), built in memory.
/// Entries and the archive stay below 4 GiB (no zip64): the export caps each file at 64 MiB.
struct StoredZip {
    private var body = Data()
    private var central = Data()
    private var count: UInt16 = 0
    private let dosTime: UInt16
    private let dosDate: UInt16

    init(date: Date) {
        let c = Calendar(identifier: .gregorian).dateComponents([.year, .month, .day, .hour, .minute, .second], from: date)
        dosTime = UInt16((c.hour ?? 0) << 11 | (c.minute ?? 0) << 5 | (c.second ?? 0) / 2)
        dosDate = UInt16(max(0, (c.year ?? 1980) - 1980) << 9 | (c.month ?? 1) << 5 | (c.day ?? 1))
    }

    mutating func add(_ name: String, _ content: Data) {
        let n = Data(name.utf8)
        let crc = CRC32.checksum(content)
        let size = UInt32(clamping: content.count)
        let offset = UInt32(clamping: body.count)
        body.le32(0x0403_4B50)               // local file header
        body.le16(20); body.le16(0x0800)     // version needed 2.0; flags: UTF-8 name
        body.le16(0)                         // method: stored
        body.le16(dosTime); body.le16(dosDate)
        body.le32(crc); body.le32(size); body.le32(size)
        body.le16(UInt16(n.count)); body.le16(0)
        body.append(n)
        body.append(content)
        central.le32(0x0201_4B50)            // central directory header
        central.le16(0x031E)                 // made by: Unix, 3.0
        central.le16(20); central.le16(0x0800); central.le16(0)
        central.le16(dosTime); central.le16(dosDate)
        central.le32(crc); central.le32(size); central.le32(size)
        central.le16(UInt16(n.count)); central.le16(0); central.le16(0)   // name, extra, comment lengths
        central.le16(0); central.le16(0)     // disk number, internal attributes
        central.le32(0o100644 << 16)         // external attributes: a regular file, rw-r--r--
        central.le32(offset)
        central.append(n)
        count += 1
    }

    func finished() -> Data {
        var out = body
        out.append(central)
        out.le32(0x0605_4B50)                // end of central directory
        out.le16(0); out.le16(0)
        out.le16(count); out.le16(count)
        out.le32(UInt32(clamping: central.count)); out.le32(UInt32(clamping: body.count))
        out.le16(0)
        return out
    }
}

private extension Data {
    mutating func le16(_ v: UInt16) { append(UInt8(v & 0xFF)); append(UInt8(v >> 8)) }
    mutating func le32(_ v: UInt32) { le16(UInt16(v & 0xFFFF)); le16(UInt16(v >> 16)) }
}
