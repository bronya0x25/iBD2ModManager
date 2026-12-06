// ImportHistory.swift — the log of imported mods behind the Import History page (ImportHistoryViewController).
//
// ModStore.didImport adds one entry per imported mod (rel, folder name, target, where it came from, time), in import
// order; the list is kept in manager.db `ui.import_log` (through Prefs, a JSON array, at most `maxEntries`, oldest
// dropped). After every rescan (ModStore.rescan) entries whose mod is no longer in the registry are removed, so a
// deleted (or renamed) mod disappears from the history. A mod moved into another folder keeps its entry (0.9.0).
// Main thread only.
import Foundation

/// Where an import came from.
enum ImportSource: String {
    case picker, share, sweep

    var label: String {
        switch self {
        case .picker: return L.sourcePicker.s
        case .share: return L.sourceShare.s
        case .sweep: return L.sourceSweep.s
        }
    }

    var symbol: String {
        switch self {
        case .picker: return "plus.circle"
        case .share: return "square.and.arrow.down"
        case .sweep: return "folder"
        }
    }
}

@MainActor
final class ImportHistory {
    static let shared = ImportHistory()
    static let maxEntries = 300

    struct Entry: Equatable {
        let rel: String
        let name: String       // mod folder name
        let target: String     // target name (char000101 …)
        let source: ImportSource
        let date: Date
    }

    /// Oldest first (import order).
    private(set) var entries: [Entry] = []

    private init() {
        entries = Self.load()
    }

    func add(_ mods: [ModEntry], source: ImportSource) {
        guard !mods.isEmpty else { return }
        let now = Date()
        for m in mods {
            entries.append(Entry(rel: m.rel, name: m.displayName, target: m.name, source: source, date: now))
        }
        if entries.count > Self.maxEntries { entries.removeFirst(entries.count - Self.maxEntries) }
        save()
    }

    /// Drops entries whose mod is no longer registered (after a rescan). A mod that was sorted into another folder
    /// keeps its entry: the one registered mod with the entry's folder name and target that no entry names yet takes it
    /// over. Returns true when something changed.
    @discardableResult func prune(registry mods: [ModEntry]) -> Bool {
        guard !entries.isEmpty else { return false }
        let live = Set(mods.map { $0.rel })
        guard entries.contains(where: { !live.contains($0.rel) }) else { return false }
        let named = Set(entries.map { $0.rel })
        var unnamed: [String: [String]] = [:]   // folder name + target -> rels no entry names
        for m in mods where !named.contains(m.rel) { unnamed[m.displayName + "\0" + m.name, default: []].append(m.rel) }
        var moved = 0
        let kept = entries.compactMap { e -> Entry? in
            if live.contains(e.rel) { return e }
            let key = e.name + "\0" + e.target
            guard let rels = unnamed[key], rels.count == 1 else { return nil }
            unnamed[key] = nil
            moved += 1
            return Entry(rel: rels[0], name: e.name, target: e.target, source: e.source, date: e.date)
        }
        let dropped = entries.count - kept.count
        Core.log(.imports, "history: " + (dropped > 0 ? "\(dropped) entr\(dropped == 1 ? "y" : "ies") of removed mods dropped" : "")
                 + (dropped > 0 && moved > 0 ? ", " : "") + (moved > 0 ? "\(moved) entr\(moved == 1 ? "y" : "ies") followed a moved mod" : ""))
        entries = kept
        save()
        return true
    }

    // ---- manager.db `ui.import_log` ----

    private static func load() -> [Entry] {
        guard let s = Prefs.string(UIPrefs.importLog), let d = s.data(using: .utf8),
              let arr = try? JSONSerialization.jsonObject(with: d) as? [[String: Any]] else { return [] }
        return arr.compactMap { o in
            guard let rel = o["rel"] as? String, let name = o["name"] as? String, let target = o["target"] as? String,
                  let src = (o["source"] as? String).flatMap(ImportSource.init(rawValue:)),
                  let t = (o["time"] as? NSNumber)?.doubleValue else { return nil }
            return Entry(rel: rel, name: name, target: target, source: src, date: Date(timeIntervalSince1970: t))
        }
    }

    private func save() {
        let arr: [[String: Any]] = entries.map {
            ["rel": $0.rel, "name": $0.name, "target": $0.target, "source": $0.source.rawValue,
             "time": NSNumber(value: ($0.date.timeIntervalSince1970 * 1000).rounded() / 1000)]
        }
        guard let d = try? JSONSerialization.data(withJSONObject: arr), let s = String(data: d, encoding: .utf8) else { return }
        Prefs.set(UIPrefs.importLog, arr.isEmpty ? nil : s)
    }
}
