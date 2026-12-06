// AutoRescan.swift — the automatic light rescan, the automatic unpacking of archives lying in mods/ and their summary
// toast (ModWatch).
//
// WHEN
// Once per launch, from the core's ui-ready callback (OverlayManager.coreDidBecomeReady; the core's own first scan
// has run by then), and every time the app becomes active again (UIApplication.didBecomeActiveNotification,
// Entry.swift). At most one automatic rescan per 2 s (which also absorbs the activation that follows the launch), and
// none while an import is running (ModStore.importsRunning: Import page, Open-in, the unpacking below), so a folder
// that is being moved into place is never reported on its own. ModStore.rescan(silent:) is cheap: the core's scan
// reads only .modfiles and folder listings (the file checks and the "Unable to Load" list that follow run on a
// background queue).
//
// ARCHIVES IN mods/
// Right after the rescan, the top level of mods/ is listed for .zip / .7z files (ArchiveSweep, ModsFolder.swift); each
// one is imported like on the Import page, on a background queue, and deleted once it is in place; one
// that fails stays and is listed under "Unable to Load" with the reason (tried again once it changes, or at the next
// launch). The same check runs whenever the last running import finishes (importsDidFinish), so an archive that
// arrived during an import is not left waiting for the next foreground switch, and after a rescan the user asked for
// (pull to refresh, Rescan; userDidRescan). The toast then waits for the unpacking.
//
// DIFF AND PERSISTENCE
// The mods are compared by `rel` (path below mods/, the registry's key). In the foreground "before" is the registry
// right before this rescan (Core.listMods); at launch it is the list remembered from the previous session: a JSON
// array of rels in manager.db (`ui.known_mods`, through Prefs = bd2ml_pref_get/set), written after the launch scan
// and whenever the store's registry copy changes (ModStore `.mods`), so mods imported, deleted or renamed from the
// panel are not reported again at the next launch. Without a remembered list (first launch with this version, or an
// unreadable value) only the mods unpacked from archives are reported. Swift String equality is canonical, so the NFC
// and NFD spellings of a folder name are the same mod. A mod folder that is gone from one path and new at another
// under the same name was moved (sorted into a folder): it counts as neither. A change shows one toast: "2 new mods:
// A, B", "1 mod removed: C", "Mods: 2 added, 1 removed", "12 mods moved", prefixed with "2 archives unpacked, " and followed by a line "1 archive could not be
// imported: X.7z" when archives were handled (names are folder or file names, three at most, long ones cut); no change
// shows nothing. Every automatic rescan writes one "auto-rescan:" line to the log, the unpacking "auto-unpack:" lines.
import Foundation
import UIKit

@MainActor
final class ModWatch {
    static let shared = ModWatch()

    /// Minimum time between two automatic rescans.
    nonisolated static let minInterval: CFTimeInterval = 2.0
    /// Names listed in a toast before "+N more", and the length a name is cut to.
    nonisolated static let maxNames = 3
    nonisolated static let maxNameLength = 28

    private var started = false
    private var lastScan: CFTimeInterval = -1e9
    /// Duration of the latest automatic rescan on the main thread (core scan + registry copy + starting the
    /// background passes), for the log line.
    private var lastRescanMs = 0

    private init() {}

    /// The launch check (main thread, Unity main thread; never touches Unity).
    func coreDidBecomeReady() {
        guard !started else { return }
        started = true
        lastScan = CACurrentMediaTime()
        let previous = Self.loadKnown()
        let store = ModStore.shared
        let t0 = CACurrentMediaTime()
        store.rescan(silent: true)
        lastRescanMs = Int((CACurrentMediaTime() - t0) * 1000)
        let now = Self.rels(store.mods)
        if previous == nil {
            Core.log(.mods, "auto-rescan (launch): \(now.count) mod(s); no list from an earlier session to compare with")
        }
        Self.saveKnown(now)
        store.observe(self) { change in
            if change.contains(.mods) { ModWatch.shared.persist() }
        }
        // without a remembered list only what the archives add is reported
        unpackThenReport(before: previous ?? now, when: "launch", quietIfUnchanged: previous == nil)
    }

    /// The app is active again (back from the background, or the window got focus on the Mac).
    func appDidBecomeActive() {
        guard started else { return }
        let t = CACurrentMediaTime()
        guard t - lastScan >= Self.minInterval else { return }
        let store = ModStore.shared
        guard store.importsRunning == 0 else {
            Core.log(.mods, "auto-rescan (foreground): skipped, an import is running")
            return
        }
        lastScan = t
        let before = Self.rels(Core.listMods())
        let t0 = CACurrentMediaTime()
        store.rescan(silent: true)
        lastRescanMs = Int((CACurrentMediaTime() - t0) * 1000)
        unpackThenReport(before: before, when: "foreground")
    }

    /// The last running import finished (ModStore.endImport): archives that arrived meanwhile are unpacked now.
    func importsDidFinish() { unpackIfDue(when: "after import") }

    /// The user rescanned (ModStore.rescan(silent: false)): archives dropped in since the last check are unpacked too.
    func userDidRescan() { unpackIfDue(when: "manual rescan") }

    /// Unpacks the archives lying in mods/ when there are any (and no import runs); reports only what they changed.
    private func unpackIfDue(when: String) {
        guard started, ModStore.shared.importsRunning == 0, !ArchiveSweep.shared.running else { return }
        let due = ArchiveSweep.shared.candidates()
        guard !due.isEmpty else { return }
        let before = Self.rels(ModStore.shared.mods)
        ArchiveSweep.shared.run(due) { outcome in
            ModWatch.shared.report(before: before, after: Self.rels(ModStore.shared.mods), archives: outcome, when: when)
        }
    }

    /// Unpacks the archives lying in mods/ (unless an import runs), then reports. The registry was just rescanned.
    private func unpackThenReport(before: [String], when: String, quietIfUnchanged: Bool = false) {
        let store = ModStore.shared
        let due = store.importsRunning == 0 && !ArchiveSweep.shared.running ? ArchiveSweep.shared.candidates() : []
        guard !due.isEmpty else {
            report(before: before, after: Self.rels(store.mods), archives: nil, when: when, quietIfUnchanged: quietIfUnchanged)
            return
        }
        ArchiveSweep.shared.run(due) { outcome in
            ModWatch.shared.report(before: before, after: Self.rels(ModStore.shared.mods), archives: outcome, when: when)
        }
    }

    private func persist() {
        Self.saveKnown(Self.rels(ModStore.shared.mods))
    }

    private func report(before: [String], after: [String], archives: ArchiveSweep.Outcome?, when: String,
                        quietIfUnchanged: Bool = false) {
        let old = Set(before)
        let new = Set(after)
        var added = after.filter { !old.contains($0) }
        var removed = before.filter { !new.contains($0) }
        let moved = Self.takeMoved(added: &added, removed: &removed)
        let unpacked = archives?.unpacked ?? []
        let failed = archives?.importFailures ?? []
        guard !added.isEmpty || !removed.isEmpty || moved > 0 || !unpacked.isEmpty || !failed.isEmpty else {
            // only the launch says so: the light rescans at every activation would repeat it all session
            if !quietIfUnchanged && when == "launch" {
                Core.log(.mods, "auto-rescan (launch): same \(after.count) mod(s) as the last session (rescan \(lastRescanMs) ms)")
            }
            return
        }
        Core.log(.mods, "auto-rescan (\(when)): \(added.count) added, \(removed.count) removed" + (moved > 0 ? ", \(moved) moved" : "")
                 + (archives == nil ? "" : ", \(unpacked.count) archive(s) unpacked, \(failed.count) not imported")
                 + Self.logList("added", added) + Self.logList("removed", removed))
        var text = Self.summary(added: added, removed: removed, moved: moved, unpacked: unpacked.count, failed: failed.map { $0.name })
        var extra: [String] = []
        if let a = archives, !a.skipped.isEmpty { extra.append(L.dupSkipped.n(a.skipped.count, ModImporter.names(a.skipped))) }
        if let t = archives?.outcome.switchedText { extra.append(t) }
        if !extra.isEmpty {
            // after the first line ("2 archives unpacked, 3 new mods: …"), before the failures line
            var lines = text.components(separatedBy: "\n")
            if unpacked.isEmpty && added.isEmpty && removed.isEmpty { lines.insert(extra.joined(separator: L.toastJoin.s), at: 0) }
            else { lines[0] += L.toastJoin.s + extra.joined(separator: L.toastJoin.s) }
            text = lines.joined(separator: "\n")
        }
        ModStore.shared.show(text, icon: !failed.isEmpty ? .problem : unpacked.isEmpty ? .modsChanged : .imported)
    }

    // ---- texts ----

    nonisolated static func summary(added: [String], removed: [String]) -> String {
        if removed.isEmpty { return L.toastModsAdded.n(added.count, names(added)) }
        if added.isEmpty { return L.toastModsRemoved.n(removed.count, names(removed)) }
        return L.toastModsChanged.f("\(added.count)", "\(removed.count)")
    }

    /// A mod folder that was sorted into another folder keeps its name: it is taken out of both lists and counted as
    /// moved, not reported as one new mod and one removed (the core keeps its switch the same way, by what is in the
    /// folder: registry.c). Folders of one name are paired off one for one.
    nonisolated static func takeMoved(added: inout [String], removed: inout [String]) -> Int {
        guard !added.isEmpty, !removed.isEmpty else { return 0 }
        func last(_ r: String) -> String { (r as NSString).lastPathComponent }
        var gone: [String: Int] = [:]
        for r in removed { gone[last(r), default: 0] += 1 }
        var arrived: [String: Int] = [:]
        added = added.filter { a in
            guard let n = gone[last(a)], n > 0 else { return true }
            gone[last(a)] = n - 1
            arrived[last(a), default: 0] += 1
            return false
        }
        var moved = 0
        removed = removed.filter { r in
            guard let n = arrived[last(r)], n > 0 else { return true }
            arrived[last(r)] = n - 1
            moved += 1
            return false
        }
        return moved
    }

    /// "2 archives unpacked, 3 new mods: A, B, C, 4 mods moved" + "\n1 archive could not be imported: X.7z" (each part
    /// only when it applies).
    nonisolated static func summary(added: [String], removed: [String], moved: Int = 0, unpacked: Int, failed: [String]) -> String {
        var first: [String] = []
        if unpacked > 0 { first.append(L.toastArchivesUnpacked.n(unpacked)) }
        if !added.isEmpty || !removed.isEmpty { first.append(summary(added: added, removed: removed)) }
        if moved > 0 { first.append(L.toastModsMoved.n(moved)) }
        var lines: [String] = []
        if !first.isEmpty { lines.append(first.joined(separator: L.toastJoin.s)) }
        if !failed.isEmpty { lines.append(L.toastArchivesFailed.n(failed.count, names(failed))) }
        return lines.joined(separator: "\n")
    }

    /// "A, B, C +2 more": folder names (the last path component, like ModEntry.displayName), each once.
    nonisolated static func names(_ rels: [String]) -> String {
        var unique = Set<String>()
        var list: [String] = []
        for r in rels {
            let last = (r as NSString).lastPathComponent
            let n = last.isEmpty ? r : last
            if unique.insert(n).inserted { list.append(n) }
        }
        let shown = list.prefix(maxNames).map { n -> String in
            n.count > maxNameLength ? String(n.prefix(maxNameLength - 1)) + "…" : n
        }
        var s = shown.joined(separator: L.listSeparator.s)
        if list.count > shown.count { s += L.moreCount.n(list.count - shown.count) }
        return s
    }

    nonisolated private static func logList(_ label: String, _ rels: [String]) -> String {
        guard !rels.isEmpty else { return "" }
        return "; \(label): " + rels.prefix(10).map { "'\($0)'" }.joined(separator: ", ") + (rels.count > 10 ? " (+\(rels.count - 10))" : "")
    }

    // ---- remembered list (manager.db `ui.known_mods`) ----

    nonisolated private static func rels(_ mods: [ModEntry]) -> [String] { mods.map { $0.rel } }

    nonisolated static func loadKnown() -> [String]? {
        guard let s = Prefs.string(UIPrefs.knownMods), let d = s.data(using: .utf8),
              let list = try? JSONSerialization.jsonObject(with: d) as? [String] else { return nil }
        return list
    }

    nonisolated static func saveKnown(_ rels: [String]) {
        guard let d = try? JSONSerialization.data(withJSONObject: rels),
              let s = String(data: d, encoding: .utf8) else { return }
        Prefs.set(UIPrefs.knownMods, s)
    }
}
