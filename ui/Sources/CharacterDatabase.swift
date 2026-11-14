// CharacterDatabase.swift — the Characters tab's database (CharacterDB) and its refresh from the running game
// (CharacterSync, core API 7; the rows live in manager.db since API 15: bd2ml_characters_list / bd2ml_characters_free /
// bd2ml_characters_refresh / bd2ml_characters_set_callback).
//
// SOURCE
// The game only: the core builds the tables `characters` and `character_dating` of manager.db from the game's
// Addressables catalog (the costumes that have Spine art, their head-icon and portrait files) and its tables (names,
// character, grade, element, the dating map), and replaces them in one transaction when the game version or catalog
// changed. One row per costume id (a prestige or special skin is a row of its own that names its costume); a name is NULL in a language the game has no text for; "element" is one of
// "water", "fire", "wind", "light", "dark". Nothing is shipped with the manager: until the
// game built the tables (preview host, first launch before the lobby, the game could not serve them) the database is
// empty and the Characters tab shows its empty state.
//
// BUILD (CharacterDB.load, any thread)
// One snapshot (bd2ml_characters_list: one malloc block), every string copied into Swift before it is freed. One
// costume per id in the snapshot's order. A character name the row lacks comes from another costume of the same
// character id (only while every character id has a single English name); the names shown fall back to English, then
// to any language the game has, then to the id.
//
// REFRESH (CharacterSync, main thread)
// At ui-ready the callback is installed and bd2ml_characters_refresh(false) asked: 1 = the tables are current, 0 = a
// build started (the callback follows), -1 = the engine is not up yet (the core then builds on its own once the lobby
// is up, and the same callback reports it) or there is none (preview host). Every activation asks again (a catalog
// downloaded in-game makes the tables stale). After a callback with ok = true the snapshot is read on a background
// queue; the new database replaces ModStore.characters, which posts `.characters` (Characters tab, Mods rows, the
// variant chooser, Settings > About re-read it).
import Foundation
import UIKit
import CBD2ML

// MARK: - Database

/// What the game's tables were built from (meta characters_label / characters_built).
struct CharacterGameSource: Equatable {
    /// "game 2.38.11 · catalog 82ad6bcb"
    let label: String
    let built: Date?
}

/// Lookup tables over the game's character data. Immutable; built on any thread (CharacterDB.load).
final class CharacterDB: @unchecked Sendable {
    /// The costumes of the Characters tab (empty until the game built its data).
    let characters: [Costume]
    /// nil while there is no game data.
    let game: CharacterGameSource?
    private let byCostumeId: [String: Costume]
    private let datingToCostume: [String: String]

    private init(characters: [Costume], dating: [String: String], game: CharacterGameSource?) {
        self.characters = characters
        self.game = game
        var map: [String: Costume] = [:]
        for c in characters {
            for id in c.ids where map[id] == nil { map[id] = c }
        }
        byCostumeId = map
        datingToCostume = dating
    }

    static let empty = CharacterDB(characters: [], dating: [:], game: nil)

    // ---- loading (any thread) ----

    /// One costume row of the snapshot, in Swift.
    private struct Row {
        let id: String
        let characterId: Int?
        let grade: Int?
        let element: String?
        let standing: Bool
        let cutscene: Bool
        let icon: String?
        let portrait: String?
        let skinOf: String?
        let skinType: Int?
        /// The costume this row is art of, when the game names the art by another id than the costume's (core API 23).
        let artOf: String?
        /// Non-empty texts only, by NameLanguage code.
        let costumeNames: [String: String]
        let characterNames: [String: String]
    }

    /// The game's data from manager.db; an empty database before the game built it.
    static func load() -> CharacterDB {
        guard let snap = bd2ml_characters_list() else {
            Core.log(.chars, "database: the character tables could not be read (out of memory); no character data", level: .error)
            return empty
        }
        defer { bd2ml_characters_free(snap) }
        let s = snap.pointee
        var rows: [Row] = []
        rows.reserveCapacity(Int(max(0, s.n_costumes)))
        var seen = Set<String>()
        for i in 0..<Int(max(0, s.n_costumes)) {
            let c = s.costumes[i]
            guard let id = text(c.id), seen.insert(id).inserted else { continue }
            rows.append(Row(id: id, characterId: c.character_id > 0 ? Int(c.character_id) : nil,
                            grade: c.grade > 0 ? Int(c.grade) : nil, element: text(c.element)?.lowercased(),
                            standing: c.standing, cutscene: c.cutscene, icon: text(c.icon), portrait: text(c.portrait), skinOf: text(c.skin_of), skinType: c.skin_type >= 0 ? Int(c.skin_type) : nil,
                            artOf: text(c.art_of).flatMap { $0 == id ? nil : $0 },
                            costumeNames: names(c.name), characterNames: names(c.character)))
        }
        var dating: [String: String] = [:]
        for i in 0..<Int(max(0, s.n_dating)) {
            let d = s.dating[i]
            if let cid = text(d.costume_id) { dating[String(d.dating_id)] = cid }
        }
        let label = text(s.label)
        let built = text(s.built).flatMap { isoDate.date(from: $0) }
        let skipped = Int(s.skipped)
        guard !rows.isEmpty, let l = label else { return empty }
        return build(rows, dating: dating, game: CharacterGameSource(label: l, built: built), skipped: skipped)
    }

    private static func text(_ p: UnsafePointer<CChar>?) -> String? {
        guard let p = p else { return nil }
        let t = String(cString: p).trimmingCharacters(in: .whitespacesAndNewlines)
        return t.isEmpty ? nil : t
    }

    private static func names(_ t: bd2ml_text5_t) -> [String: String] {
        var m: [String: String] = [:]
        for (l, p) in [(NameLanguage.en, t.en), (.kr, t.kr), (.jp, t.jp), (.cn, t.cn), (.tw, t.tw)] {
            if let v = text(p) { m[l.rawValue] = v }
        }
        return m
    }

    private static let isoDate: ISO8601DateFormatter = {
        let f = ISO8601DateFormatter()
        f.formatOptions = [.withInternetDateTime]
        return f
    }()

    private static func build(_ rows: [Row], dating: [String: String], game: CharacterGameSource, skipped: Int) -> CharacterDB {
        // character names per game character id, for costumes the text tables could not name; only while every id
        // has a single English name (otherwise the id is not one character and nothing is shared)
        var sharedNames: [Int: [String: String]] = [:]
        var english: [Int: Set<String>] = [:]
        for r in rows {
            guard let cid = r.characterId else { continue }
            for (l, v) in r.characterNames where sharedNames[cid]?[l] == nil { sharedNames[cid, default: [:]][l] = v }
            if let en = r.characterNames["en"] { english[cid, default: []].insert(en) }
        }
        if english.values.contains(where: { $0.count > 1 }) {
            Core.log(.chars, "database: a character id carries several English names; names are not shared between costumes")
            sharedNames = [:]
        }

        let langs = NameLanguage.allCases.map(\.rawValue)
        func first(_ m: [String: String]) -> String? { m["en"] ?? langs.lazy.compactMap { m[$0] }.first }
        // Art named by another id than its costume's (Row.artOf) joins its costume: one entry with the costume's id
        // first and every art id after it, each art with its own standing / cutscene. The costume's own row leads
        // when it has one (art under its own id as well), else the first of the art rows, which carry its names.
        let own = Set(rows.filter { $0.artOf == nil }.map(\.id))
        var artRows: [String: [Row]] = [:]
        for r in rows { if let o = r.artOf { artRows[o, default: []].append(r) } }
        var out: [Costume] = []
        var shared = 0
        var joined = 0
        for r in rows {
            var group = [r]
            var ids = [r.id]
            if let o = r.artOf {
                guard !own.contains(o), artRows[o]?.first?.id == r.id else { continue }   // listed with its costume
                group = artRows[o] ?? [r]
                ids = [o] + group.map(\.id)
                joined += group.count
            } else if let more = artRows[r.id] {
                group += more
                ids += more.map(\.id)
                joined += more.count
            }
            var charNames = r.characterNames
            if let sib = r.characterId.flatMap({ sharedNames[$0] }) {
                var used = false
                for l in langs where charNames[l] == nil {
                    if let v = sib[l] { charNames[l] = v; used = true }
                }
                if used { shared += 1 }
            }
            out.append(Costume(
                ids: ids,
                character: first(charNames) ?? "char" + r.id,
                costume: first(r.costumeNames) ?? r.id,
                characterNames: charNames,
                costumeNames: r.costumeNames,
                standing: group.contains { $0.standing },
                cutscene: group.contains { $0.cutscene },
                grade: r.grade,
                element: r.element,
                characterId: r.characterId,
                icon: group.lazy.compactMap(\.icon).first,
                portrait: group.lazy.compactMap(\.portrait).first,
                skinOf: r.skinOf,
                skinType: r.skinType,
                arts: group.map { CostumeArt(id: $0.id, standing: $0.standing, cutscene: $0.cutscene) }))
        }
        var line = "database: \(game.label): \(out.count) costume(s), \(dating.count) Secret Event illustration(s)"
        if joined > 0 { line += ", \(joined) art id(s) listed with their costume" }
        if skipped > 0 { line += ", \(skipped) without a CostumeTable row left out by the core" }
        if shared > 0 { line += ", character names shared for \(shared)" }
        Core.log(.chars, line)
        return CharacterDB(characters: out, dating: dating, game: game)
    }

    // ---- lookups ----

    func character(costumeId: String) -> Costume? { byCostumeId[costumeId] }

    /// Dating episode numbers whose illustration belongs to this costume (reverse of the dating map).
    func datingIds(for costume: Costume) -> [String] {
        let ids = Set(costume.ids)
        return datingToCostume.filter { ids.contains($0.value) }.map { $0.key }
            .sorted { (Int($0) ?? 0, $0) < (Int($1) ?? 0, $1) }
    }

    /// Spine asset names (= mod target names) that replace art of this costume.
    func targetNames(for costume: Costume) -> [String] {
        var out: [String] = []
        for a in costume.arts {
            if a.standing || !a.cutscene { out.append("char" + a.id) }
            if a.cutscene { out.append("cutscene_char" + a.id) }
        }
        out += datingIds(for: costume).map { "illust_dating" + $0 }
        var seen = Set<String>()
        return out.filter { seen.insert($0).inserted }
    }

    /// Mapping: Standing/Cutscene by costume id, Dating through the dating map. Scenes, NPCs and minigames are not tied
    /// to a costume.
    func character(for target: ModTarget) -> Costume? {
        guard let id = target.id, !id.isEmpty else { return nil }
        switch target.type {
        case .standing, .cutscene: return byCostumeId[id]
        case .dating: return datingToCostume[id].flatMap { byCostumeId[$0] }
        default: return nil
        }
    }
}

// MARK: - Refresh from the game

private let charactersCallback: bd2ml_characters_fn = { ok, _ in
    let deliver = { MainActor.assumeIsolated { CharacterSync.shared.delivered(ok: ok) } }
    if Thread.isMainThread { deliver() } else { DispatchQueue.main.async(execute: deliver) }
}

@MainActor
final class CharacterSync {
    static let shared = CharacterSync()

    enum State: Equatable {
        /// Nothing running (the tables are current, or no build was asked for).
        case idle
        /// The game is building its data (the callback follows).
        case building
        /// No engine, or not ready yet (the core builds on its own once the lobby is up).
        case unavailable
        /// The last build could not be completed.
        case failed
    }

    private(set) var state: State = .idle
    private var started = false
    private var generation = 0

    private init() {}

    /// ui-ready (main thread): install the callback and ask the game whether its data is current.
    func coreDidBecomeReady() {
        guard !started else { return }
        started = true
        bd2ml_characters_set_callback(charactersCallback, nil)
        refresh(reason: "launch")
    }

    /// The app is active again: a catalog may have been downloaded meanwhile.
    func appDidBecomeActive() {
        guard started else { return }
        refresh(reason: "foreground")
    }

    private func refresh(reason: String) {
        let rc = bd2ml_characters_refresh(false)
        let before = state
        switch rc {
        case 1: if state != .building { state = .idle }
        case 0: state = .building
        default: if state != .building { state = .unavailable }
        }
        guard state != before else { return }
        let what = rc == 1 ? "current" : rc == 0 ? "build started" : "not available (no engine, or the game is not ready yet)"
        Core.log(.chars, "game data (\(reason)): \(what)")
        ModStore.shared.characterSyncChanged()
    }

    /// The core's callback (main thread): the tables were replaced (ok) or the game could not serve them.
    fileprivate func delivered(ok: Bool) {
        guard ok else {
            state = .failed
            Core.log(.chars, "game data: the game could not provide its character data; the Characters tab keeps \(Self.describe(ModStore.shared.characters))", level: .warning)
            ModStore.shared.characterSyncChanged()
            return
        }
        state = .idle
        ModStore.shared.characterSyncChanged()
        reload(reason: "game data built")
    }

    /// Reads the snapshot on a background queue; the newest one replaces ModStore.characters.
    private func reload(reason: String) {
        generation += 1
        let gen = generation
        DispatchQueue.global(qos: .utility).async {
            let t0 = CFAbsoluteTimeGetCurrent()
            let db = CharacterDB.load()
            let ms = Int((CFAbsoluteTimeGetCurrent() - t0) * 1000)
            DispatchQueue.main.async {
                MainActor.assumeIsolated { CharacterSync.shared.install(db, generation: gen, reason: reason, ms: ms) }
            }
        }
    }

    private func install(_ db: CharacterDB, generation gen: Int, reason: String, ms: Int) {
        guard gen == generation else { return }
        Core.log(.chars, "database: reloaded (\(reason), \(ms) ms): \(Self.describe(db))")
        ModStore.shared.setCharacters(db)
    }

    private static func describe(_ db: CharacterDB) -> String {
        let n = "\(db.characters.count) costume(s)"
        guard let g = db.game else { return "no game data, \(n)" }
        return "\(g.label), \(n)"
    }
}
