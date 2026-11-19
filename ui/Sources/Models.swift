// Models.swift — value types shown by the UI: mod entries (from the core registry), mod types inferred from the
// target name (by prefix), the costume record of the character
// database (CharacterDB itself, built from the game's own data, is in CharacterDatabase.swift) and the core's health
// and memory figures as Swift values. User-visible labels come from Strings.swift (L).
import Foundation
import UIKit
import CBD2ML

// MARK: - Mod type inference

enum ModType: String, CaseIterable, Identifiable {
    case standing, cutscene, dating, scene, npc, minigame, unknown

    var id: String { rawValue }

    var label: String {
        switch self {
        case .standing: return L.typeStanding.s
        case .cutscene: return L.typeCutscene.s
        case .dating: return L.typeDating.s
        case .scene: return L.typeScene.s
        case .npc: return L.typeNPC.s
        case .minigame: return L.typeMinigame.s
        case .unknown: return L.typeOther.s
        }
    }

    /// Short form for the Mods tab's section index.
    var indexLabel: String {
        switch self {
        case .standing: return L.idxStanding.s
        case .cutscene: return L.idxCutscene.s
        case .dating: return L.idxDating.s
        case .scene: return L.idxScene.s
        case .npc: return L.idxNPC.s
        case .minigame: return L.idxMinigame.s
        case .unknown: return L.idxOther.s
        }
    }

    var symbol: String {
        switch self {
        case .standing: return "person.fill"
        case .cutscene: return "film"
        case .dating: return "heart.fill"
        case .scene: return "photo"
        case .npc: return "person.2.fill"
        case .minigame: return "gamecontroller.fill"
        case .unknown: return "questionmark.circle"
        }
    }

    var color: UIColor {
        switch self {
        case .standing: return .systemBlue
        case .cutscene: return .systemPurple
        case .dating: return .systemPink
        case .scene: return .systemTeal
        case .npc: return .systemOrange
        case .minigame: return .systemIndigo
        case .unknown: return .systemGray
        }
    }
}

/// What a mod replaces, derived from its target name (= lower-cased `.modfile` stem).
struct ModTarget: Hashable {
    let type: ModType
    /// Character/costume id for Standing/Cutscene ("000101"), dating id ("12"), scene/NPC id; nil for Minigame/unknown.
    let id: String?
    /// Dating only: everything after the prefix (the dating id).
    let realId: String?

    /// The type from the target name's prefix and the id after it: the first matching prefix wins, in this order.
    static func infer(_ targetName: String) -> ModTarget {
        let name = targetName.lowercased()
        let patterns: [(ModType, String)] = [
            (.cutscene, "cutscene_char"),
            (.standing, "char"),
            (.dating, "illust_dating"),
            (.scene, "illust_special"),
            (.scene, "specialillust"),
            (.scene, "illust_talk"),
            (.scene, "storypack2_2"),
            (.npc, "npc"),
            (.minigame, "rhythmhitanim"),
        ]
        for (type, prefix) in patterns where name.hasPrefix(prefix) {
            if type == .minigame { return ModTarget(type: .minigame, id: nil, realId: nil) }
            let rest = String(name.dropFirst(prefix.count))
            let id = rest.split(separator: "_", maxSplits: 1, omittingEmptySubsequences: false).first.map(String.init) ?? rest
            return ModTarget(type: type, id: id, realId: type == .dating ? rest : nil)
        }
        return ModTarget(type: .unknown, id: nil, realId: nil)
    }
}

// MARK: - Mod entries (core registry)

struct ModEntry: Identifiable, Hashable {
    let name: String      // target name, e.g. "char000101"
    let folder: String    // absolute folder
    let rel: String       // relative to mods/ (the key in manager.db's switched-off list)
    let enabled: Bool
    let loaded: Bool
    let failed: Bool
    let conflict: Bool
    /// Has Spine files (.skel/.json/.atlas): replaces the Spine asset `name`.
    let spine: Bool
    /// `.modfile` type "special": keyed by a scene prefab name, applies textures/ + modify rules (no Spine files).
    let special: Bool
    /// The core's change signature of the folder (names, sizes, modification times; core API 5): ModHashes rehashes
    /// a mod only when it differs from the cached one.
    let sig: UInt64
    /// The Spine version the mod's skeleton names, major * 100 + minor (401 = 4.1); 0 when none (core API 24).
    let skelVersion: Int
    /// Made for an older game version: the skeleton is older than the Spine the game runs and loads converted, so it
    /// can look different from what its creator made (core API 24). False until the game's runtime is ready; the
    /// periodic refresh picks it up then, because it is part of the entry's equality.
    let compat: Bool
    let target: ModTarget

    var id: String { rel }
    var displayName: String {
        let last = (rel as NSString).lastPathComponent
        return last.isEmpty ? (folder as NSString).lastPathComponent : last
    }
    /// Folder path above the mod folder inside its root (e.g. "Pack A" for "Pack A/char000101"), or nil.
    var parentPath: String? {
        let p = (rel as NSString).deletingLastPathComponent
        return p.isEmpty ? nil : p
    }
    /// Will be applied by the core (enabled and not shadowed). Since core 0.5.1 at most one variant per target is
    /// enabled; `conflict` on a disabled entry only means "another variant of this target is in use".
    var isActive: Bool { enabled && !conflict }

    init(_ c: bd2ml_mod_t) {
        var m = c
        name = CText.string(&m.name)
        folder = CText.string(&m.folder)
        rel = CText.string(&m.rel)
        enabled = m.enabled
        loaded = m.loaded
        failed = m.failed
        conflict = m.conflict
        spine = m.spine
        special = m.special
        sig = m.sig
        let previewed = ModEntry.previewCompat.contains(rel)
        skelVersion = m.skel_version == 0 && previewed ? 401 : Int(m.skel_version)
        compat = m.compat || previewed
        target = ModTarget.infer(name)
    }

    /// BD2UI_PREVIEW_COMPAT=<rel>,<rel>… (the preview hosts): these mod folders count as made for an older game
    /// version, Spine 4.1 on a game that runs 4.2 (LoaderStatus.gameSpine). The hosts have no engine, so the core never
    /// learns the game's Spine and reports no mod as compat.
    fileprivate static let previewCompat: Set<String> = {
        guard let v = ProcessInfo.processInfo.environment["BD2UI_PREVIEW_COMPAT"] else { return [] }
        return Set(v.split(separator: ",").map { $0.trimmingCharacters(in: .whitespaces) }.filter { !$0.isEmpty })
    }()
    /// "Scene" for a Spine scene, "Scene · textures" for a texture-only one, "Standing · rules only" for a tweak-only one.
    var kindLabel: String {
        if special { return L.kindTextures.f(target.type.label) }
        return spine ? target.type.label : L.kindRulesOnly.f(target.type.label)
    }
}

/// Helpers for fixed-size C char arrays imported as tuples.
enum CText {
    static func string<T>(_ tuple: inout T) -> String {
        withUnsafeBytes(of: &tuple) { raw -> String in
            let bytes = raw.bindMemory(to: UInt8.self)
            let len = bytes.firstIndex(of: 0) ?? bytes.count
            return String(decoding: UnsafeBufferPointer(rebasing: bytes[0..<len]), as: UTF8.self)
        }
    }

    /// Takes ownership of a malloc'd C string returned by the core and frees it with bd2ml_free.
    static func take(_ p: UnsafeMutablePointer<CChar>?) -> String {
        guard let p = p else { return "" }
        defer { bd2ml_free(p) }
        return String(cString: p)
    }
}

// MARK: - Loader status

struct LoaderStatus: Equatable {
    var apiVersion: Int = 0
    var runtimeReady = false
    var hooksInstalled = false
    var modsRegistered = 0
    var assetsReplaced = 0
    var gameVersion = "?"
    var loaderVersion = "?"
    /// The Spine the game runs, major * 100 + minor (402 = 4.2); 0 until the runtime is ready (core API 24). Read in
    /// the same refresh as the mod list, so it is in step with ModEntry.compat (the mod page's Compat note names it).
    var gameSpine = 0

    init() {}

    init(_ s: bd2ml_status_t) {
        apiVersion = Int(s.api_version)
        runtimeReady = s.runtime_ready
        hooksInstalled = s.hooks_installed
        modsRegistered = Int(s.mods_registered)
        assetsReplaced = Int(s.assets_replaced)
        gameVersion = s.game_version.map { String(cString: $0) } ?? "?"
        loaderVersion = s.loader_version.map { String(cString: $0) } ?? "?"
        gameSpine = s.game_spine == 0 && !ModEntry.previewCompat.isEmpty ? 402 : Int(s.game_spine)   // BD2UI_PREVIEW_COMPAT
    }

    /// The IL2CPP runtime came up but the hooks could not be installed.
    var hooksFailed: Bool { runtimeReady && !hooksInstalled }
}

/// The memory figures of bd2ml_health (API 8 / 10 / 11 / 15): Settings > Memory and the Status row. Whole MiB, so a
/// refresh whose numbers did not visibly change posts nothing.
struct MemoryInfo: Equatable {
    /// phys_footprint now (what the memory limit is judged on) and this session's peak; nil when not reported.
    var footprintMB: Int? = nil
    var peakMB: Int? = nil
    /// iOS memory warnings this session.
    var warnings = 0
    /// The loader's own resident mod objects (texture pages + text assets) and their sets.
    var modArtMB = 0
    var modSets = 0
    /// The cache budget in force (always automatic; on a Mac halved after a memory warning); 0 = not reported.
    var budgetMB = 0
    /// Sets unloaded this session.
    var evicted = 0
    /// API 11: the increased-memory-limit entitlement is in this process's signature; nil = unknown.
    var limitEntitled: Bool? = nil
    /// API 17: the device's free and inactive memory (host_statistics64); nil = unknown. On a Mac, which has no
    /// per-app limit, their sum is what the system can still give the game (Settings' Free Memory there).
    var deviceFreeMB: Int? = nil
    var deviceInactiveMB: Int? = nil
    /// API 21, phones (nil on a Mac): the memory limit the core plans the game's memory against now, the fixed limit it
    /// grows back to (always automatic: the lower of what iOS allows and half of the device's memory), what iOS allows
    /// the process, whether memory pressure lowered the limit, and the headroom under it.
    var limitMB: Int? = nil
    var limitCeilingMB: Int? = nil
    var limitLowered = false
    var limitIOSMB: Int? = nil
    var headroomMB: Int? = nil
    /// API 21: what every memory check keeps free for the game's own bursts (256 MiB). The usable limit is the memory
    /// limit minus this, and Settings' Headroom is what is left under the usable limit.
    var marginMB = 0
    /// Settings' Headroom: what is left under the usable limit (never below 0); nil on a Mac.
    var usableHeadroomMB: Int? { headroomMB.map { max(0, $0 - marginMB) } }
    /// API 21: the footprint and the memory limit over the last hour, and the memory events (Settings' timeline).
    var history = MemoryHistory()

    init() {}

    init(_ m: bd2ml_health_t) {
        footprintMB = m.footprint_mb > 0 ? Int(m.footprint_mb.rounded()) : nil
        peakMB = m.peak_mb > 0 ? Int(m.peak_mb.rounded()) : nil
        warnings = Int(m.memory_warnings)
        modArtMB = max(0, Int(m.mod_tex_mb.rounded()))
        modSets = Int(m.mod_sets)
        budgetMB = Int(m.tex_budget_mb)
        evicted = Int(m.tex_evicted)
        limitEntitled = m.mem_limit_entitled < 0 ? nil : m.mem_limit_entitled != 0
        deviceFreeMB = m.device_free_mb >= 0 ? Int(m.device_free_mb.rounded()) : nil
        deviceInactiveMB = m.device_inactive_mb >= 0 ? Int(m.device_inactive_mb.rounded()) : nil
        limitMB = Self.mib(m.mem_limit_mb)
        limitCeilingMB = Self.mib(m.mem_limit_ceiling_mb)
        limitLowered = m.mem_limit_lowered
        limitIOSMB = Self.mib(m.mem_limit_ios_mb)
        headroomMB = m.mem_limit_mb > 0 ? max(0, Int(m.headroom_mb.rounded())) : nil
        marginMB = max(0, Int(m.game_margin_mb.rounded()))
    }

    /// Free + inactive memory of the device in MiB, when either is reported.
    var deviceAvailableMB: Int? {
        guard deviceFreeMB != nil || deviceInactiveMB != nil else { return nil }
        return (deviceFreeMB ?? 0) + (deviceInactiveMB ?? 0)
    }

    /// Whole MiB; nil for -1 (unknown) and 0.
    private static func mib(_ v: Double) -> Int? { v > 0 ? Int(v.rounded()) : nil }

    /// BD2UI_PREVIEW_MEMORY=sample (tools/ui_preview.sh --memory sample): fixed figures of a phone shown instead of the
    /// host's own, which has no engine and no per-app limit. BD2UI_PREVIEW_MEMORY=lowered: the same phone after memory
    /// pressure lowered its limit. The footprint, the mods and the headroom are the timeline's last sample.
    static let preview: MemoryInfo? = {
        let mode = ProcessInfo.processInfo.environment["BD2UI_PREVIEW_MEMORY"]
        guard mode == "sample" || mode == "lowered" else { return nil }
        var m = MemoryInfo()
        m.peakMB = 2712; m.warnings = 1; m.modSets = 12; m.evicted = 3; m.marginMB = 256
        m.limitEntitled = false; m.limitMB = 3374; m.limitCeilingMB = 3374; m.limitIOSMB = 3374
        if mode == "lowered" {
            m.limitEntitled = true; m.limitIOSMB = 6140; m.limitCeilingMB = 4096; m.limitMB = 2862; m.limitLowered = true
        }
        m.history = MemoryHistory.preview(lowered: mode == "lowered", ceiling: Float(m.limitCeilingMB ?? 3374))
        if let last = m.history.samples.last {
            m.footprintMB = Int(last.footprint); m.modArtMB = Int(last.mods)
            m.limitMB = Int(last.limit); m.headroomMB = max(0, Int(last.limit - last.footprint))
            m.peakMB = max(m.peakMB ?? 0, Int(m.history.samples.map(\.footprint).max() ?? 0))
            m.budgetMB = max(0, m.modArtMB + (m.headroomMB ?? 0) - m.marginMB)
        }
        return m
    }()
}

/// The core's headline state (bd2ml_health): the Settings tab's Status row.
struct LoaderHealth: Equatable {
    enum State: Int { case waiting = 0, active = 1, partial = 2, failed = 5 }   // 4 (disabled by marker) is gone since 0.7.1

    var state = State.waiting
    var hooksFailed = 0
    var paused = false
    /// The core's UI-ready reason (diagnostic, English).
    var reason = ""

    init() {}

    init(_ h: bd2ml_health_t) {
        var m = h
        state = State(rawValue: Int(m.state)) ?? .failed
        hooksFailed = Int(m.hooks_failed)
        paused = m.paused
        reason = CText.string(&m.reason)
    }

    var headline: String {
        switch state {
        case .waiting: return L.healthStarting.s
        case .active: return L.healthActive.s
        case .partial: return L.healthPartial.f("\(hooksFailed)")
        case .failed: return L.healthFailed.s
        }
    }

    /// Mods work (or are about to): no warning colours, no tab badge.
    var isHealthy: Bool { state == .active || state == .waiting }

    /// Tile / tint colour of the Status row.
    var color: UIColor {
        switch state {
        case .active: return .systemGreen
        case .waiting: return .systemGray
        case .partial: return .systemOrange
        case .failed: return .systemRed
        }
    }

    var symbol: String {
        switch state {
        case .active: return "checkmark.seal.fill"
        case .waiting: return "hourglass"
        case .partial: return "exclamationmark.triangle.fill"
        case .failed: return "exclamationmark.octagon.fill"
        }
    }
}

/// The core's background work (bd2ml_background, API 12): the bake pass that compresses texture pages and converts JSON
/// skeletons while the game runs. Drawn as the progress ring on the floating button (FloatingButtonLayer polls it).
struct BackgroundWork: Equatable {
    var running = false
    /// Items of the pass finished (baked, converted, already cached, failed or deferred) and in all, pages and
    /// skeletons together; `total` is 0 while the pass is still listing them.
    var done = 0
    var total = 0

    init() {}

    init(running: Bool, done: Int, total: Int) {
        self.running = running
        self.done = max(0, done)
        self.total = max(0, total)
    }

    /// 0...1 of the running pass; nil while idle or while the pass is still listing its items.
    var fraction: Double? {
        guard running, total > 0 else { return nil }
        return min(max(Double(done) / Double(total), 0), 1)
    }
}

/// One import batch in progress: the archives one Import-page action, the Open-in queue or one unpacking sweep of
/// mods/ handles (ImportProgress feeds it to ModStore.importActivity). Drawn as the floating button's progress ring,
/// before the core's bake that usually follows.
struct ImportActivity: Equatable {
    var archivesDone = 0
    var archivesTotal = 0
    /// Files of the archive being imported: written so far / to write (0 = not known: still listing, or a folder).
    var fileDone = 0
    var fileTotal = 0

    /// Nothing measurable yet: no archive count, or the first archive's file count is still unknown. Later archives
    /// whose count is not known yet count as not started, so a batch does not flip between turning and filling.
    var isIndeterminate: Bool { archivesTotal <= 0 || (archivesDone == 0 && fileTotal <= 0) }

    /// (archivesDone + fileDone / fileTotal) / archivesTotal; nil while indeterminate.
    var fraction: Double? {
        guard !isIndeterminate else { return nil }
        let current = fileTotal > 0 ? min(1, Double(fileDone) / Double(fileTotal)) : 0
        return min(1, max(0, (Double(archivesDone) + current) / Double(archivesTotal)))
    }
}

/// What the Mods tab's notice shows, derived from the core's health and the session switch.
enum LoaderState: Equatable {
    case waiting, active, paused, hooksFailed, failed

    var title: String {
        switch self {
        case .waiting: return L.stateWaiting.s
        case .active: return L.healthActive.s
        case .paused: return L.statePaused.s
        case .hooksFailed: return L.stateHooksFailed.s
        case .failed: return L.healthFailed.s
        }
    }

    var message: String {
        switch self {
        case .waiting: return L.stateWaitingMsg.s
        case .active: return L.stateActiveMsg.s
        case .paused: return L.statePausedMsg.s
        case .hooksFailed: return L.stateHooksFailedMsg.s
        case .failed: return L.stateFailedMsg.s
        }
    }

    var symbol: String {
        switch self {
        case .waiting: return "hourglass"
        case .active: return "checkmark.circle.fill"
        case .paused: return "pause.circle.fill"
        case .failed: return "exclamationmark.octagon.fill"
        case .hooksFailed: return "exclamationmark.triangle.fill"
        }
    }

    var color: UIColor {
        switch self {
        case .waiting: return Palette.muted
        case .active: return Palette.ok
        case .paused: return Palette.warn
        case .hooksFailed, .failed: return Palette.bad
        }
    }

    var isProblem: Bool { self != .active && self != .waiting }
}

// Log lines (LogLevel, LogArea, LogLine) are in LogLine.swift (Foundation only, compiled by regtest/logline_test.swift).

/// A SkeletonDataAsset name the hooks saw this session, with the mod that replaced it (if any).
struct SeenAsset: Identifiable, Hashable {
    let name: String
    let mod: String
    var id: String { name }
    var target: ModTarget { ModTarget.infer(name) }
}

// MARK: - Characters (costume records; the database is CharacterDatabase.swift)

/// The manager's language: UI text (Strings.swift) and character / costume names. The codes are the core's (the
/// bd2ml_text5_t name columns, bd2ml_game_language).
enum NameLanguage: String, CaseIterable, Identifiable {
    case en, kr, jp, cn, tw
    var id: String { rawValue }

    /// The language's own name (Language page, rows of the Names section).
    var label: String {
        switch self {
        case .en: return "English"
        case .kr: return "한국어"
        case .jp: return "日本語"
        case .cn: return "简体中文"
        case .tw: return "繁體中文"
        }
    }

    /// The language's name in the current UI language.
    var localizedName: String {
        switch self {
        case .en: return L.langEnglish.s
        case .kr: return L.langKorean.s
        case .jp: return L.langJapanese.s
        case .cn: return L.langSimplifiedChinese.s
        case .tw: return L.langTraditionalChinese.s
        }
    }
}

/// One id a costume's art is named by, and which art the game has under it: "char<id>" (standing) and
/// "cutscene_char<id>" (cutscene), the names mods target.
struct CostumeArt: Hashable {
    let id: String
    let standing: Bool
    let cutscene: Bool
}

struct Costume: Identifiable, Hashable {
    /// The costume's id first. After it, the other ids its art is named by: the game names the art of most 3 and 4
    /// star characters by an older id than the costume's own.
    let ids: [String]
    let character: String
    let costume: String
    let characterNames: [String: String]
    let costumeNames: [String: String]
    let standing: Bool
    let cutscene: Bool
    let grade: Int?
    let element: String?
    let characterId: Int?
    /// The game's file name of the costume's round head icon ("icon_char000708_173.png"), shown by the character
    /// button; nil when unknown (CharIcons).
    let icon: String?
    /// The game's file name of the costume's upper-body portrait, the art of the inventory cards
    /// ("illust_inven_char000708_170.png"); nil when unknown (CharIcons then shows the placeholder card).
    let portrait: String?
    /// A skin (an alternate look of a costume, listed under its own id) names the costume it belongs to ("000201").
    /// nil for a costume.
    let skinOf: String?
    /// With `skinOf`: the game's kind of skin (0 a prestige skin, 1 a special skin). nil for a costume or when unknown.
    let skinType: Int?
    /// The art per id (see `ids`): an id without art of its own is not in it. `standing` and `cutscene` above say
    /// whether any of them has that art.
    let arts: [CostumeArt]

    var id: String { ids.joined(separator: ",") }

    func characterName(_ lang: NameLanguage) -> String { characterNames[lang.rawValue] ?? characterNames["en"] ?? character }
    /// Sort key of the Characters tab in every language.
    var englishCharacterName: String { characterNames["en"] ?? character }
    func costumeName(_ lang: NameLanguage) -> String { costumeNames[lang.rawValue] ?? costumeNames["en"] ?? costume }
    func displayName(_ lang: NameLanguage) -> String { characterName(lang) + " — " + costumeName(lang) }

    /// A costume put together from the game's rows (CharacterDB.load).
    init(ids: [String], character: String, costume: String, characterNames: [String: String],
         costumeNames: [String: String], standing: Bool, cutscene: Bool, grade: Int?, element: String?, characterId: Int?,
         icon: String?, portrait: String?, skinOf: String? = nil, skinType: Int? = nil, arts: [CostumeArt]? = nil) {
        self.ids = ids
        self.character = character
        self.costume = costume
        self.characterNames = characterNames
        self.costumeNames = costumeNames
        self.standing = standing
        self.cutscene = cutscene
        self.grade = grade
        self.element = element
        self.characterId = characterId
        self.icon = icon
        self.portrait = portrait
        self.skinOf = skinOf
        self.skinType = skinOf == nil ? nil : skinType
        self.arts = arts ?? ids.map { CostumeArt(id: $0, standing: standing, cutscene: cutscene) }
    }
}

// MARK: - Mod folder inspection (file errors)

/// Checks a mod folder the way the loader reads it: a skeleton (.skel or .json), an .atlas, and every PNG page the
/// atlas names. Runs on a background queue from ModStore after a rescan (a few stat calls per mod).
enum ModInspector {
    struct FileInfo: Identifiable, Hashable {
        let name: String
        let size: Int64
        var id: String { name }
    }

    static func files(in folder: String) -> [FileInfo] {
        let fm = FileManager.default
        guard let names = try? fm.contentsOfDirectory(atPath: folder) else { return [] }
        return names.filter { !$0.hasPrefix(".") }.sorted { $0.localizedStandardCompare($1) == .orderedAscending }.map { n in
            let attrs = try? fm.attributesOfItem(atPath: (folder as NSString).appendingPathComponent(n))
            return FileInfo(name: n, size: (attrs?[.size] as? NSNumber)?.int64Value ?? 0)
        }
    }

    /// The manager does not inspect a mod's structure (user decision, 2026-11-01): a mod is trusted to have what it
    /// needs -- there is no reliable way to tell a well-formed mod from the files alone (an atlas-only redraw, a
    /// rules-only tweak and a texture pack all look "incomplete" to a checklist, and all of them are valid). What the
    /// loader actually did with a mod is in its log. Only a folder that has vanished since the scan is reported.
    static func issues(folder: String, spine: Bool, special: Bool, english: Bool = false) -> [String] {
        _ = spine; _ = special
        return FileManager.default.fileExists(atPath: folder) ? [] : [english ? L.issueFolderMissing.en : L.issueFolderMissing.s]
    }
}
