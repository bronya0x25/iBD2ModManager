// Strings.swift — the manager's localization (GENERATED once from a translation table; edit it here directly).
//
// One setting selects both the UI language and the character / costume names: `ui.language` in manager.db
// (bd2ml_pref_get/set) = en | kr | jp | cn | tw, the codes of the core's name columns (NameLanguage). Absent =
// Automatic: the game's own language once the core knows it (bd2ml_game_language, API 15: read from the game at the
// title screen and remembered between launches), else the system language mapped to one of the five (ko → kr,
// ja → jp, zh-Hant / zh-TW / zh-HK / zh-MO → tw, other zh → cn), else English. ModStore re-resolves Automatic on every
// refresh, so the panel switches to the game's language the first time the core learns it.
//
// Every user-visible string is a case of `L` with its five translations in `L.row` (en, kr, jp, cn, tw):
//   L.close.s                  plain text
//   L.deleteTitle.f(name)      {0}, {1} … replaced by the arguments (one pass, positional, so translations may reorder)
//   L.modCount.n(3)            count as {0} (further arguments {1} …); English may carry "singular|plural"
// The switch in `row` is exhaustive, so a key without translations does not compile. Thread-safe: the importer and the
// file checks format their texts on background queues.
import Foundation

enum L10n {
    private final class Box: @unchecked Sendable {
        let lock = NSLock()
        var language: NameLanguage?
    }
    private static let box = Box()

    /// The manager's language (resolved on first use, then cached; see refreshAutomatic).
    static var language: NameLanguage {
        box.lock.lock()
        defer { box.lock.unlock() }
        if let l = box.language { return l }
        let l = choice ?? automaticLanguage
        box.language = l
        return l
    }

    /// The language picked by hand (`ui.language`); nil = Automatic.
    static var choice: NameLanguage? { NameLanguage(rawValue: Prefs.string(UIPrefs.language) ?? "") }

    static var isAutomatic: Bool { choice == nil }

    /// What Automatic stands for now: the game's language when the core knows it, else the system language.
    static var automaticLanguage: NameLanguage { Core.gameLanguage ?? systemLanguage() }

    /// Where Automatic's language comes from, for the log ("game" / "system").
    static var automaticSource: String { Core.gameLanguage == nil ? "system" : "game" }

    /// Saves `ui.language` (nil deletes it: Automatic) and switches every later lookup. ModStore.setLanguage notifies
    /// the pages.
    static func set(_ l: NameLanguage?) {
        Prefs.set(UIPrefs.language, l?.rawValue)
        let resolved = l ?? automaticLanguage
        box.lock.lock()
        box.language = resolved
        box.lock.unlock()
    }

    /// Re-resolves Automatic (the core may have learned the game's language since); true when the language changed.
    static func refreshAutomatic() -> Bool {
        guard isAutomatic else { return false }
        let now = automaticLanguage
        box.lock.lock()
        defer { box.lock.unlock() }
        guard box.language != now else { return false }
        let had = box.language != nil
        box.language = now
        return had
    }

    /// Locale for dates in the manager's language (Import History, duplicate list).
    static var locale: Locale {
        switch language {
        case .en: return Locale(identifier: "en_US")
        case .kr: return Locale(identifier: "ko_KR")
        case .jp: return Locale(identifier: "ja_JP")
        case .cn: return Locale(identifier: "zh_Hans_CN")
        case .tw: return Locale(identifier: "zh_Hant_TW")
        }
    }

    /// The first of the user's preferred languages that is one of the five, else English.
    static func systemLanguage() -> NameLanguage {
        for id in Locale.preferredLanguages {
            let s = id.lowercased()
            if s.hasPrefix("en") { return .en }
            if s.hasPrefix("ko") { return .kr }
            if s.hasPrefix("ja") { return .jp }
            if s.hasPrefix("zh") {
                let traditional = s.contains("hant") || s.hasSuffix("-tw") || s.hasSuffix("-hk") || s.hasSuffix("-mo")
                return traditional ? .tw : .cn
            }
        }
        return .en
    }

    static func text(_ key: L) -> String {
        let row = key.row
        switch language {
        case .en: return row[0]
        case .kr: return row[1]
        case .jp: return row[2]
        case .cn: return row[3]
        case .tw: return row[4]
        }
    }

    /// Replaces {0}, {1} … in one pass (an argument containing "{1}" stays as it is).
    static func fill(_ template: String, _ args: [String]) -> String {
        guard template.contains("{") else { return template }
        var out = ""
        var i = template.startIndex
        while i < template.endIndex {
            let c = template[i]
            if c == "{", let close = template[i...].firstIndex(of: "}"),
               let n = Int(template[template.index(after: i)..<close]), n >= 0, n < args.count {
                out += args[n]
                i = template.index(after: close)
            } else {
                out.append(c)
                i = template.index(after: i)
            }
        }
        return out
    }
}

/// Keys of every user-visible string (translations in `row` below).
enum L: CaseIterable {
    // MARK: General
    case close, cancel, ok, done, save, search, refresh, copy, more, filter, options, yes, no, unknown, notYet,
        off, use, delete, details, detailsFor, deleteEllipsis, renameEllipsis, copyPath, copyTargetName,
        copyName, copyNamePlain, showInFinder, showModsFolderInFinder,
        rescanFolder, previewImage, noResults
    // MARK: Tabs
    case tabMods, tabCharacters, tabSettings, logs
    // MARK: Support prompt (SupportPrompt.swift)
    case supportPromptTitle, supportPromptMessage, noThanks
    // MARK: Mod types and kinds
    case typeStanding, typeCutscene, typeDating, typeScene, typeNPC, typeMinigame, typeOther, idxStanding,
        idxCutscene, idxDating, idxScene, idxNPC, idxMinigame, idxOther, kindTextures, kindRulesOnly
    // MARK: Mods tab filter
    case filterAll, filterInUse, filterOff, filterProblems, filterCompat, allTypes, menuShow, menuType, clearFilters
    // MARK: Health and loader state
    case status, healthStarting, healthActive, healthPartial,
        healthFailed, stateWaiting, statePaused, stateHooksFailed, stateWaitingMsg, stateActiveMsg,
        statePausedMsg, stateHooksFailedMsg, stateFailedMsg, resumeMods
    // MARK: Settings
    case modManager, language, manageModsStorage, pullToRescan, pauseMods,
        secOverlay, showFloatingButton, resetButtonPosition, keyboardShortcut, gesture, overlayFooter,
        overlayFooterHidden, shortcutRecording, shortcutNeedsModifier, reset, resetToDefault, resetShortcutAX,
        gestureDoubleTap, gestureSwipeUp, gestureSwipeDown, gestureSwipeLeft, gestureSwipeRight, gestureFooter,
        defaultChoice, automatic, automaticValue, modsFolder, secAbout, version, versionWithLoader, gameVersion,
        acknowledgements, diagnostics,
        creditBrownDustX, creditSpine, officialRepository, buyMeACoffee, supportProject
    // MARK: Game Tweaks
    case gameTweaks, nOn, tweaksLocalFooter, tweaksWriteFailedTitle, tweaksWriteFailedMessage,
        secLevel, level, levelDefault, levelFooter, levelPendingFooter, levelUnavailableFooter,
        returnToTitleTitle, returnToTitleMessage, returnNow, later, returnToTitle, showVoiceActors, voiceActorsFooter
    // MARK: Memory (Settings > Memory)
    case secMemory, memoryLimit, memoryLimitFooter, memLimitLoweredValue, memTimeline, memTimelineSpan, memTimelineEmpty, memTimelineNow, memEventWarning, memEventCritical, memEventAppWarning, memEventEvicted, memSeriesGame, memSeriesMods, memUsableLimit, memTimelineAX, memTimelineAXLimit, memIOSLimit, memFootprint, memWarnings, memEvicted, memNotReported,
        mib, memPeak,
        memModTextures, memOfBudget, memFreeMemory, gib, memHeadroom, memLimitEntitled,
        exportDiagnostics, exportDiagnosticsFooter, toastExportFailed
    // MARK: Manage Mods Storage (Settings)
    case storageInUseCount, storageNotInUseCount, storageModsBytes, storageCacheBytes, storageSelectedBytes,
        storageCalculating, storageModSize, storageAllInUse, storageEmptyFooter, clearUnusedCache, clearUnusedCacheFooter,
        clearUnusedCacheTitle, clearUnusedCacheMessage, storageDeleteTitle, storageDeleteMessage, storageDeleteNoSize
    // MARK: Character data (the Characters tab's empty state, CharacterSync)
    case charDataBuilding, charDataNotLoaded, charDataFirstInstall
    // MARK: Language page
    case languageFooter, langAutoGame, langAutoSystem, langEnglish, langKorean, langJapanese, langSimplifiedChinese,
        langTraditionalChinese
    // MARK: Mods tab
    case modsSearchPlaceholder, importMods, variantCount, inUseAX, offOriginalArt, badgeError, badgeFileIssue,
        badgeCompat, needsAttention, noModsTitle, noModsMessage, noResultsFiltered, noResultsQuery, noModsFiltered, noModsQuery, useVersion,
        turnOffOriginal, turnOn, turnOff, edit, selectAll, deselectAll, selectMods, selectedCount, deleteTargetsTitle,
        deleteTargetsMessage, toastDeletedFolders, modsViewTypes, modsViewFolders
    // MARK: Variant chooser
    case noModsShort, noModReplaces, noModsInstalled, noModsInstalledHint, originalArt, offAX, inUse, inUseLoaded,
        loadErrorSeeLog, fileIssueCount, targetFooter, target, type, character, costume, seenThisSession, costumeID,
        grade, element, standingCutscene, names, elementFire, elementWater, elementWind, elementLight, elementDark,
        useThisVersion, deleteTitle, deleteMessage, deleteMod, deleteModEllipsis
    // MARK: Mod detail and rename
    case modTitle, modNotFound, modNotFoundMessage, detailUseFooter, lastLoadFailed, compatNote, compatNoteVersions,
        problems, replaces, loaded,
        cachedNotInUse, location, files, filesFooter, replacesFooter, renameMod, folderName, folderNameHeader, renameFooter
    // MARK: Live preview (mod detail)
    case livePreview, tryAgain, previewRendering, previewWaiting, previewNoEngine, previewNothing,
        previewFailed, fullScreen, previewAnimation, previewSetupPose, previewZoomHint, previewPlay, previewPause,
        previewTimeline, previewTimeValue, previewSeconds, previewAnimationMenu, previewSetupPoseItem
    // MARK: Characters tab
    case charactersSearchPlaceholder, onlyCostumesWithMods, modCount, oneIsOn, allOff, noCharacterData,
        noCharacterDataMessage, noModdedCharacters, noModdedCharactersMessage, nothingMatches, showAllCharacters
    // MARK: Import
    case chooseFiles, chooseFolder, folderIsModsTitle, folderIsModsMessage, clear, clearResults, addMods, addModsFooter, modsFolderLink, modsFolderNote, chooseFolderFooter, chooseFolderFooterMac, replacesList, results, errNoModfile, errUnsupportedArchive,
        errNotAnArchive, errNotAccessible, warnSeveralModfiles, topLevel, reportImported, fileCount,
        warnSymlinks, zipNotAZip, zipCorrupt, zipEncrypted, zipMethod, zipCRC, zipUnsafePath, zipTooLarge, archiveOpen,
        sevenZipNotA7z, sevenZipUnsupported, sevenZipTooLarge, archiveDamaged, archiveIO, archiveMemory, rarNotARar,
        rarUnsupported, rarTooLarge, toastModImported, toastModsImported, toastImportFailedNamed,
        dupSkipped, dupAllSkipped, nowInUseReplaced
    // MARK: Duplicates and import history (Import page)
    case skipDuplicates, activateImported, checkDuplicates, checkingDuplicates,
        checkingDuplicatesProgress, noDuplicates, duplicateSetHeader, duplicateRowDetail, duplicateDeleteMessage,
        duplicatesFooter, importHistory, importHistoryRowAX, today, yesterday, sourcePicker, sourceShare, sourceSweep,
        noImportsTitle, noImportsMessage, duplicateMods, duplicateSetCount, duplicatesEmptyFooter, importProgress, sumImported,
        sumDuplicates, sumFailed
    // MARK: Mods folder (automatic unpacking, "Unable to Load")
    case archiveNotDeleted, toastArchivesUnpacked, toastArchivesFailed, toastJoin, unusableHeader, unusableFooter,
        unusableNoModfile, unusableEmptyFolder, unusableSeveralModfiles, unusablePathTooLong, unusableNestedArchive,
        unusableRootModfile, unusableUnsupportedArchive, unusableStrayFile, unusableDeleteFolderMessage,
        unusableDeleteFileMessage, deleteNamed
    // MARK: File checks
    case issueFolderMissing
    // MARK: Logs page
    case filterLogLines, logEmpty,
        noLogLine,
        logWarningsErrors, noProblemLines, logSessionStarted, logLevelWarning, logLevelError, logArea,
        logAllAreas, noAreaLines
    // MARK: Toasts
    case toastRescanned, toastCouldNotUpdate, toastUsing, toastDisabled, toastNotInstalled,
        toastCouldNotSave, toastAlreadyInUse, toastTargetOff, toastEnabledN, toastDisabledN, toastPaused,
        toastPausedRestored, toastResumed, toastOutsideMods, toastDeleted, toastDeleteFailed, toastBadName,
        toastCachePruned, toastCacheNothing, toastCachePruneFailed,
        toastNameExists, toastRenameFailed, toastRenamedButOn, toastRenamed,
        toastImported, toastNotEnabledSuffix,
        toastImportedPartly, toastCopied,
        toastCouldNotOpen, toastFilesUnavailable, toastModsAdded, toastModsRemoved,
        toastModsChanged, toastModsMoved, listSeparator, moreCount
    // MARK: Panel, overlay and previews
    case targetsWithErrors, firstRunHintMac, firstRunHintTouch, fitToWindow, imageUndecodable, itemCount,
        openImageAX, emptyFolder
    // MARK: User agreement (first launch; Settings > About)
    case userAgreement, agreementText, iAgree, decline, acceptedOn, toastAgreementNotSaved
    // MARK: Update (UpdateCheck.swift: the update sheet, Settings › Update Available, the toasts of Settings › Version's
    // check for updates)
    case updateAvailable, getTheUpdate, updateFootnote, updateFootnoteMac, yourVersion, beta, toastUpToDate,
        toastNewVersion, toastUpdateCheckFailed

    /// The text in the manager's language.
    var s: String { L10n.text(self) }

    /// The text with {0}, {1} … replaced by `args`.
    func f(_ args: String...) -> String { L10n.fill(s, args) }

    /// Count-dependent text: `count` is {0}, `args` are {1} …; an English "one|other" text picks its form.
    func n(_ count: Int, _ args: String...) -> String { L.plural(s, count, args) }

    /// The English text, whatever the manager's language: the log is English.
    var en: String { row[0] }

    /// The English text with {0}, {1} … replaced (the log's twin of `f`).
    func fen(_ args: String...) -> String { L10n.fill(en, args) }

    /// The English count-dependent text (the log's twin of `n`).
    func nen(_ count: Int, _ args: String...) -> String { L.plural(en, count, args) }

    private static func plural(_ text: String, _ count: Int, _ args: [String]) -> String {
        var t = text
        if let bar = t.firstIndex(of: "|") { t = count == 1 ? String(t[..<bar]) : String(t[t.index(after: bar)...]) }
        return L10n.fill(t, ["\(count)"] + args)
    }
}

extension L {
    /// en, kr, jp, cn, tw
    fileprivate var row: [String] {
        switch self {
        // MARK: General
        case .close: return ["Close", "닫기", "閉じる", "关闭", "關閉"]
        case .cancel: return ["Cancel", "취소", "キャンセル", "取消", "取消"]
        case .ok: return ["OK", "확인", "OK", "好", "好"]
        case .done: return ["Done", "완료", "完了", "完成", "完成"]
        case .save: return ["Save", "저장", "保存", "保存", "儲存"]
        case .search: return ["Search", "검색", "検索", "搜索", "搜尋"]
        case .refresh: return ["Refresh", "새로 고침", "更新", "刷新", "重新整理"]
        case .copy: return ["Copy", "복사", "コピー", "复制", "複製"]
        case .more: return ["More", "더 보기", "その他", "更多", "更多"]
        case .filter: return ["Filter", "필터", "フィルタ", "筛选", "篩選"]
        case .options: return ["Options", "옵션", "オプション", "选项", "選項"]
        case .yes: return ["Yes", "예", "はい", "是", "是"]
        case .no: return ["No", "아니요", "いいえ", "否", "否"]
        case .unknown: return ["Unknown", "알 수 없음", "不明", "未知", "未知"]
        case .notYet: return ["Not yet", "아직", "まだ", "尚未", "尚未"]
        case .off: return ["Off", "끔", "オフ", "关闭", "關閉"]
        case .use: return ["Use", "사용", "使う", "使用", "使用"]
        case .delete: return ["Delete", "삭제", "削除", "删除", "刪除"]
        case .details: return ["Details", "세부 정보", "詳細", "详细信息", "詳細資訊"]
        case .detailsFor: return ["Details for {0}", "{0} 세부 정보", "{0} の詳細", "{0} 的详细信息", "{0} 的詳細資訊"]
        case .deleteEllipsis: return ["Delete…", "삭제…", "削除…", "删除…", "刪除…"]
        case .renameEllipsis: return ["Rename…", "이름 변경…", "名前を変更…", "重命名…", "重新命名…"]
        case .copyPath: return ["Copy Path", "경로 복사", "パスをコピー", "复制路径", "複製路徑"]
        case .copyTargetName: return ["Copy Target Name", "대상 이름 복사", "対象名をコピー", "复制目标名称", "複製目標名稱"]
        case .copyName: return ["Copy {0}", "{0} 복사", "{0} をコピー", "复制 {0}", "複製 {0}"]
        case .copyNamePlain: return ["Copy Name", "이름 복사", "名前をコピー", "复制名称", "複製名稱"]
        case .showInFinder: return ["Show in Finder", "Finder에서 보기", "Finderで表示", "在访达中显示", "在 Finder 中顯示"]
        case .showModsFolderInFinder: return ["Show Mods Folder in Finder", "Finder에서 모드 폴더 보기", "MODフォルダをFinderで表示", "在访达中显示模组文件夹", "在 Finder 中顯示模組資料夾"]
        case .rescanFolder: return ["Rescan Folder", "폴더 다시 검색", "フォルダを再スキャン", "重新扫描文件夹", "重新掃描資料夾"]
        case .previewImage: return ["Preview image", "미리보기 이미지", "プレビュー画像", "预览图", "預覽圖"]
        case .noResults: return ["No Results", "결과 없음", "結果なし", "无结果", "沒有結果"]
        // MARK: Tabs
        case .tabMods: return ["Mods", "모드", "MOD", "模组", "模組"]
        case .tabCharacters: return ["Characters", "캐릭터", "キャラクター", "角色", "角色"]
        case .logs: return ["Logs", "로그", "ログ", "日志", "日誌"]
        case .supportPromptTitle: return ["Enjoying iBD2ModManager?", "iBD2ModManager가 마음에 드시나요?", "iBD2ModManagerを楽しんでいますか？", "喜欢 iBD2ModManager 吗？", "喜歡 iBD2ModManager 嗎？"]
        case .supportPromptMessage: return ["iBD2ModManager is free and built in spare time. If it makes your game better, a coffee helps keep it going. You will not be asked again. The page stays in Settings › About.", "iBD2ModManager는 무료이며 여가 시간에 만들어지고 있습니다. 게임이 더 즐거워졌다면 커피 한 잔이 큰 힘이 됩니다. 다시 묻지 않습니다. 설정 › 정보에서 언제든 열 수 있습니다.", "iBD2ModManagerは無料で、空いた時間に作られています。ゲームがより楽しくなったなら、コーヒー1杯の支援が励みになります。今後このお知らせは表示されません。設定 › 情報 からいつでも開けます。", "iBD2ModManager 免费，利用业余时间开发。如果它让你的游戏更有趣，请我喝杯咖啡就是最好的支持。此提示不会再出现，之后可在“设置 › 关于”中找到。", "iBD2ModManager 免費，利用業餘時間開發。如果它讓你的遊戲更有趣，請我喝杯咖啡就是最好的支持。此提示不會再出現，之後可在「設定 › 關於」中找到。"]
        case .noThanks: return ["No Thanks", "괜찮습니다", "結構です", "不用了", "不用了"]
        case .tabSettings: return ["Settings", "설정", "設定", "设置", "設定"]
        // MARK: Mod types and kinds
        case .typeStanding: return ["Standing", "스탠딩", "立ち絵", "立绘", "立繪"]
        case .typeCutscene: return ["Cutscene", "컷신", "カットシーン", "过场动画", "過場動畫"]
        case .typeDating: return ["Secret Event", "시크릿 이벤트", "シークレットイベント", "心契之约", "私密時刻"]
        case .typeScene: return ["Scene", "씬", "シーン", "场景", "場景"]
        case .typeNPC: return ["NPC", "NPC", "NPC", "NPC", "NPC"]
        case .typeMinigame: return ["Minigame", "미니게임", "ミニゲーム", "小游戏", "小遊戲"]
        case .typeOther: return ["Other", "기타", "その他", "其他", "其他"]
        case .idxStanding: return ["Stand", "스탠딩", "立ち", "立绘", "立繪"]
        case .idxCutscene: return ["Cut", "컷신", "カット", "过场", "過場"]
        case .idxDating: return ["Secret", "시크릿", "シークレット", "心契", "私密"]
        case .idxScene: return ["Scene", "씬", "シーン", "场景", "場景"]
        case .idxNPC: return ["NPC", "NPC", "NPC", "NPC", "NPC"]
        case .idxMinigame: return ["Game", "게임", "ゲーム", "游戏", "遊戲"]
        case .idxOther: return ["Other", "기타", "他", "其他", "其他"]
        case .kindTextures: return ["{0} · textures", "{0} · 텍스처", "{0} · テクスチャ", "{0} · 纹理", "{0} · 紋理"]
        case .kindRulesOnly: return ["{0} · rules only", "{0} · 규칙만", "{0} · ルールのみ", "{0} · 仅规则", "{0} · 僅規則"]
        // MARK: Mods tab filter
        case .filterAll: return ["All", "전체", "すべて", "全部", "全部"]
        case .filterInUse: return ["In Use", "사용 중", "使用中", "使用中", "使用中"]
        case .filterOff: return ["Off", "꺼짐", "オフ", "已关闭", "已關閉"]
        case .filterProblems: return ["Errors", "오류", "エラー", "错误", "錯誤"]
        case .filterCompat: return ["Compat", "호환", "互換", "兼容", "相容"]
        case .allTypes: return ["All Types", "모든 유형", "すべての種類", "所有类型", "所有類型"]
        case .menuShow: return ["Show", "표시", "表示", "显示", "顯示"]
        case .menuType: return ["Type", "유형", "種類", "类型", "類型"]
        case .clearFilters: return ["Clear Filters", "필터 지우기", "フィルタを解除", "清除筛选", "清除篩選"]
        // MARK: Health and loader state
        case .status: return ["Status", "상태", "状態", "状态", "狀態"]
        case .healthStarting: return ["Starting…", "시작 중…", "起動中…", "正在启动…", "正在啟動…"]
        case .healthActive: return ["Active", "작동 중", "有効", "运行中", "運作中"]
        case .healthPartial: return ["Some hooks failed ({0})", "일부 후크 실패 ({0})", "一部のフックが失敗 ({0})", "部分钩子失败（{0}）", "部分掛鉤失敗（{0}）"]
        case .healthFailed: return ["Failed", "실패", "失敗", "失败", "失敗"]
        case .stateWaiting: return ["Starting", "시작 중", "起動中", "正在启动", "正在啟動"]
        case .statePaused: return ["Paused", "일시 정지됨", "一時停止中", "已暂停", "已暫停"]
        case .stateHooksFailed: return ["Some Hooks Failed", "일부 후크 실패", "一部のフックが失敗", "部分钩子失败", "部分掛鉤失敗"]
        case .stateWaitingMsg: return ["Waiting for the game runtime. Mods apply as soon as the hooks are in.", "게임 런타임을 기다리는 중입니다. 후크가 설치되면 바로 모드가 적용됩니다.", "ゲームのランタイムを待っています。フックが入るとすぐにMODが適用されます。", "正在等待游戏运行时。钩子就绪后即应用模组。", "正在等待遊戲執行環境。掛鉤就緒後即套用模組。"]
        case .stateActiveMsg: return ["Mods are applied whenever the game loads their art.", "게임이 해당 아트를 불러올 때마다 모드가 적용됩니다.", "ゲームがアートを読み込むたびにMODが適用されます。", "游戏每次加载对应美术资源时都会应用模组。", "遊戲每次載入對應美術資源時都會套用模組。"]
        case .statePausedMsg: return ["Mods stay paused until you resume them, also after the game restarts. The game shows its own art.", "재개할 때까지 게임을 다시 시작해도 모드는 일시 정지 상태로 유지됩니다. 게임 본래의 아트가 표시됩니다.", "再開するまで、ゲームを再起動してもMODは一時停止のままです。ゲーム本来のアートが表示されます。", "恢复之前，模组会保持暂停，游戏重启后也是如此。游戏显示原版美术。", "恢復之前，模組會保持暫停，遊戲重新啟動後也是如此。遊戲顯示原版美術。"]
        case .stateHooksFailedMsg: return ["The game runtime is up but some hooks could not be installed. See Log and Diagnostics.", "게임 런타임은 시작되었지만 일부 후크를 설치하지 못했습니다. 로그와 진단을 확인하세요.", "ゲームのランタイムは起動しましたが、一部のフックをインストールできませんでした。ログと診断を確認してください。", "游戏运行时已启动，但部分钩子未能安装。请查看日志和诊断信息。", "遊戲執行環境已啟動，但部分掛鉤未能安裝。請查看日誌和診斷資訊。"]
        case .stateFailedMsg: return ["The loader could not start. Settings › Status shows the diagnostics.", "로더를 시작하지 못했습니다. 설정 › 상태에서 진단을 확인하세요.", "ローダーを起動できませんでした。設定 › 状態 で診断を確認できます。", "加载器未能启动。可在 设置 › 状态 中查看诊断信息。", "載入器未能啟動。可在 設定 › 狀態 中查看診斷資訊。"]
        case .resumeMods: return ["Resume Mods", "모드 재개", "MODを再開", "恢复模组", "恢復模組"]
        // MARK: Settings
        case .modManager: return ["Mod Manager", "모드 관리자", "MODマネージャー", "模组管理器", "模組管理器"]
        case .language: return ["Language", "언어", "言語", "语言", "語言"]
        case .manageModsStorage: return ["Manage Mods Storage", "모드 저장 공간 관리", "MODのストレージを管理", "管理模组存储空间", "管理模組儲存空間"]
        case .pullToRescan: return ["Pull to rescan mods folder", "당겨서 모드 폴더 다시 검색", "引っ張ってMODフォルダを再スキャン", "下拉重新扫描模组文件夹", "下拉重新掃描模組資料夾"]
        case .pauseMods: return ["Pause Mods", "모드 일시 정지", "MODを一時停止", "暂停模组", "暫停模組"]
        case .secOverlay: return ["Overlay", "오버레이", "オーバーレイ", "悬浮层", "浮動層"]
        case .showFloatingButton: return ["Show Floating Button", "플로팅 버튼 표시", "フローティングボタンを表示", "显示悬浮按钮", "顯示浮動按鈕"]
        case .resetButtonPosition: return ["Reset Button Position", "버튼 위치 초기화", "ボタンの位置をリセット", "重置按钮位置", "重設按鈕位置"]
        case .keyboardShortcut: return ["Keyboard Shortcut", "키보드 단축키", "キーボードショートカット", "键盘快捷键", "鍵盤快速鍵"]
        case .gesture: return ["Gesture", "제스처", "ジェスチャ", "手势", "手勢"]
        case .overlayFooter: return ["Drag the button to move it. To change the shortcut, tap it and press the new keys. Esc cancels.", "버튼은 드래그해서 옮길 수 있습니다. 단축키를 바꾸려면 탭한 뒤 새 키를 누르세요(Esc는 취소).", "ボタンはドラッグで移動できます。ショートカットを変えるにはタップして新しいキーを押します（Escで取り消し）。", "拖动按钮即可移动。要更改快捷键，请轻点它并按下新的组合键（Esc 取消）。", "拖曳按鈕即可移動。要變更快速鍵，請點一下它並按下新的組合鍵（Esc 取消）。"]
        case .overlayFooterHidden: return ["The button is hidden: open the manager with {0} or a {1}.", "버튼이 숨겨져 있습니다. 관리자는 {0} 키 또는 '{1}' 제스처로 열 수 있습니다.", "ボタンは非表示です。{0} または「{1}」でマネージャーを開けます。", "按钮已隐藏。可用 {0} 或“{1}”手势打开管理器。", "按鈕已隱藏。可用 {0} 或「{1}」手勢開啟管理器。"]
        case .shortcutRecording: return ["Press the new shortcut…", "새 단축키를 누르세요…", "新しいショートカットを押してください…", "请按下新的快捷键…", "請按下新的快速鍵…"]
        case .shortcutNeedsModifier: return ["Include ⌘, ⌃ or ⌥", "⌘, ⌃, ⌥ 중 하나와 함께 누르세요", "⌘・⌃・⌥ のいずれかと一緒に押してください", "请同时按住 ⌘、⌃ 或 ⌥", "請同時按住 ⌘、⌃ 或 ⌥"]
        case .reset: return ["Reset", "재설정", "リセット", "重置", "重設"]
        case .resetToDefault: return ["Reset to Default", "기본값으로 재설정", "デフォルトに戻す", "恢复默认", "恢復預設值"]
        case .resetShortcutAX: return ["Reset the shortcut to {0}", "단축키를 기본값({0})으로 재설정", "ショートカットを {0} に戻す", "将快捷键恢复为 {0}", "將快速鍵恢復為 {0}"]
        case .gestureDoubleTap: return ["Three-finger double tap", "세 손가락 두 번 탭", "3本指でダブルタップ", "三指轻点两下", "三指點兩下"]
        case .gestureSwipeUp: return ["Three-finger swipe up", "세 손가락 위로 쓸기", "3本指で上にスワイプ", "三指向上轻扫", "三指向上滑動"]
        case .gestureSwipeDown: return ["Three-finger swipe down", "세 손가락 아래로 쓸기", "3本指で下にスワイプ", "三指向下轻扫", "三指向下滑動"]
        case .gestureSwipeLeft: return ["Three-finger swipe left", "세 손가락 왼쪽으로 쓸기", "3本指で左にスワイプ", "三指向左轻扫", "三指向左滑動"]
        case .gestureSwipeRight: return ["Three-finger swipe right", "세 손가락 오른쪽으로 쓸기", "3本指で右にスワイプ", "三指向右轻扫", "三指向右滑動"]
        case .gestureFooter: return ["Works anywhere on the screen, with the manager open or closed.", "관리자가 열려 있든 닫혀 있든 화면 어디에서나 작동합니다.", "マネージャーの開閉にかかわらず、画面のどこでも使えます。", "无论管理器是否打开，在屏幕任意位置均可使用。", "無論管理器是否開啟，在螢幕任何位置皆可使用。"]
        case .defaultChoice: return ["Default", "기본값", "デフォルト", "默认", "預設"]
        case .automatic: return ["Automatic", "자동", "自動", "自动", "自動"]
        case .automaticValue: return ["Automatic ({0})", "자동 ({0})", "自動（{0}）", "自动（{0}）", "自動（{0}）"]
        case .modsFolder: return ["Mods Folder", "모드 폴더", "MODフォルダ", "模组文件夹", "模組資料夾"]
        case .secAbout: return ["About", "정보", "情報", "关于", "關於"]
        case .version: return ["Version", "버전", "バージョン", "版本", "版本"]
        case .versionWithLoader: return ["{0} (loader {1})", "{0} (로더 {1})", "{0}（ローダー {1}）", "{0}（加载器 {1}）", "{0}（載入器 {1}）"]
        case .gameVersion: return ["Game Version", "게임 버전", "ゲームのバージョン", "游戏版本", "遊戲版本"]
        case .acknowledgements: return ["Acknowledgements", "감사의 글", "謝辞", "致谢", "致謝"]
        // MARK: Game Tweaks
        case .gameTweaks: return ["Game Tweaks", "게임 조정", "ゲーム調整", "游戏调整", "遊戲調整"]
        case .nOn: return ["{0} on", "{0}개 켬", "{0} 件オン", "已开启 {0} 项", "已開啟 {0} 項"]
        case .tweaksLocalFooter: return ["These settings apply only on this device.", "이 설정은 이 기기에만 적용됩니다.", "この設定はこの端末にのみ適用されます。", "这些设置仅在本机生效。", "這些設定僅在本機生效。"]
        case .tweaksWriteFailedTitle: return ["Could not save the change", "변경 사항을 저장하지 못했습니다", "変更を保存できませんでした", "无法保存更改", "無法儲存變更"]
        case .tweaksWriteFailedMessage: return ["The previous settings stay in effect. Logs in Settings shows the reason.", "이전 설정이 그대로 유지됩니다. 이유는 설정의 로그에서 확인하세요.", "以前の設定のままです。理由は設定の「ログ」で確認できます。", "仍沿用之前的设置。原因可在“设置”中的“日志”查看。", "仍沿用之前的設定。原因可在「設定」中的「日誌」查看。"]
        case .secLevel: return ["Level of Expression", "표현 수위", "表現レベル", "内容表现尺度", "內容表現尺度"]
        case .level: return ["Level", "수위", "レベル", "尺度", "尺度"]
        case .levelDefault: return ["Default", "기본", "デフォルト", "默认", "預設"]
        case .levelFooter: return ["Applies to both art and voice.", "일러스트와 보이스에 모두 적용됩니다.", "イラストとボイスの両方に適用されます。", "同时应用于立绘与语音。", "同時套用於立繪與語音。"]
        case .levelPendingFooter: return ["Applies at the title screen.", "타이틀 화면에서 적용됩니다.", "タイトル画面で適用されます。", "将在标题画面生效。", "將在標題畫面生效。"]
        case .levelUnavailableFooter: return ["Not available in this game version.", "이 게임 버전에서는 사용할 수 없습니다.", "このバージョンのゲームでは使えません。", "此游戏版本无法使用。", "此遊戲版本無法使用。"]
        case .returnToTitleTitle: return ["Return to Title Screen?", "타이틀 화면으로 돌아갈까요?", "タイトル画面に戻りますか？", "要返回标题画面吗？", "要返回標題畫面嗎？"]
        case .returnToTitleMessage: return ["The new level applies there.", "새 수위는 타이틀 화면에서 적용됩니다.", "新しいレベルはタイトル画面で適用されます。", "新的尺度会在标题画面生效。", "新的尺度會在標題畫面生效。"]
        case .returnNow: return ["Return Now", "지금 돌아가기", "今すぐ戻る", "立即返回", "立即返回"]
        case .later: return ["Later", "나중에", "あとで", "稍后", "稍後"]
        case .returnToTitle: return ["Return to Title Screen", "타이틀 화면으로 돌아가기", "タイトル画面に戻る", "返回标题画面", "返回標題畫面"]
        case .showVoiceActors: return ["Show Voice Actor Names", "성우 이름 표시", "声優名を表示", "显示声优姓名", "顯示聲優姓名"]
        case .voiceActorsFooter: return ["Show the usual voice credits even when R18 is selected.", "R18에서도 기존 성우 이름을 표시합니다.", "R18 でも通常の声優名を表示します。", "选择 R18 时也显示原版声优姓名。", "選擇 R18 時也顯示原版聲優姓名。"]

        // MARK: Memory
        case .secMemory: return ["Memory", "메모리", "メモリ", "内存", "記憶體"]
        case .memoryLimit: return ["Memory Limit", "메모리 한도", "メモリ上限", "内存上限", "記憶體上限"]
        case .memoryLimitFooter: return ["Headroom is what is left under the usable limit. The memory limit is the lower of what the system allows and half of this device's memory, which leaves room for the system and other apps. When the system warns that memory is low, the limit drops for a while and then grows back gradually.", "여유 메모리는 사용 가능 한도까지 남은 양입니다. 메모리 한도는 시스템이 허용하는 양과 이 기기 메모리의 절반 중 작은 쪽이며, 시스템과 다른 앱이 쓸 공간을 남깁니다. 시스템이 메모리 부족을 알리면 한도가 잠시 낮아졌다가 서서히 다시 올라갑니다.", "空きメモリは使用可能な上限までの残りです。メモリ上限は、システムが許す量とこのデバイスのメモリの半分のうち小さい方で、システムとほかのアプリの分を残します。システムがメモリ不足を知らせると、上限はしばらく下がり、その後少しずつ戻ります。", "剩余可用是距可用上限还剩的内存。内存上限取系统允许的量与本设备内存一半中的较小者，为系统和其他 App 留出空间。系统提示内存不足时，上限会暂时降低，随后逐步恢复。", "剩餘可用是距可用上限還剩的記憶體。記憶體上限取系統允許的量與本裝置記憶體一半中的較小者，為系統和其他 App 留出空間。系統提示記憶體不足時，上限會暫時降低，隨後逐步恢復。"]
        case .memLimitLoweredValue: return ["{0} of {1}, lowered", "{1} 중 {0}, 낮아짐", "{1} 中 {0}（引き下げ中）", "{0} / {1}，已降低", "{0} / {1}，已降低"]
        case .memTimeline: return ["Footprint and Limit", "사용량과 한도", "使用量と上限", "占用与上限", "佔用與上限"]
        case .memTimelineSpan: return ["Last {0} min", "최근 {0}분", "直近 {0} 分", "最近 {0} 分钟", "最近 {0} 分鐘"]
        case .memTimelineEmpty: return ["Fills in as the game runs.", "게임이 실행되는 동안 채워집니다.", "ゲームの実行中に記録されていきます。", "游戏运行时会逐步记录。", "遊戲執行時會逐步記錄。"]
        case .memTimelineNow: return ["Now", "지금", "現在", "现在", "現在"]
        case .memEventWarning: return ["Warning", "경고", "警告", "警告", "警告"]
        case .memEventCritical: return ["Critical", "위험", "危険", "严重", "嚴重"]
        case .memEventAppWarning: return ["App Warning", "앱 경고", "アプリへの警告", "应用警告", "應用程式警告"]
        case .memEventEvicted: return ["Evicted", "해제", "解放", "释放", "釋放"]
        case .memSeriesGame: return ["Game", "게임", "ゲーム", "游戏", "遊戲"]
        case .memSeriesMods: return ["Mods", "모드", "MOD", "模组", "模組"]
        case .memUsableLimit: return ["Usable Limit", "사용 가능 한도", "使用可能な上限", "可用上限", "可用上限"]
        case .memTimelineAX: return ["{0}, last {1} min. Footprint {2} now, mods {3} of it, highest {4}. {5}Phone warnings {6}, critical {7}, back to normal {8}. App warnings {9}. Mod textures evicted {10}.", "{0}, 최근 {1}분. 사용량 현재 {2}, 그중 모드 {3}, 최고 {4}. {5}기기 경고 {6}, 위험 {7}, 정상 복귀 {8}. 앱 경고 {9}. 해제된 모드 텍스처 {10}.", "{0}、直近 {1} 分。使用量は現在 {2}（うち MOD {3}）、最大 {4}。{5}端末の警告 {6}、危険 {7}、正常に戻る {8}。アプリへの警告 {9}。解放した MOD テクスチャ {10}。", "{0}，最近 {1} 分钟。占用当前 {2}（其中模组 {3}），最高 {4}。{5}设备警告 {6}，严重 {7}，恢复正常 {8}。应用警告 {9}。已释放模组纹理 {10}。", "{0}，最近 {1} 分鐘。佔用目前 {2}（其中模組 {3}），最高 {4}。{5}裝置警告 {6}，嚴重 {7}，恢復正常 {8}。應用程式警告 {9}。已釋放模組紋理 {10}。"]
        case .memTimelineAXLimit: return ["Usable limit {0} now, lowest {1}. ", "사용 가능 한도 현재 {0}, 최저 {1}. ", "使用可能な上限は現在 {0}、最小 {1}。", "可用上限当前 {0}，最低 {1}。", "可用上限目前 {0}，最低 {1}。"]
        case .memIOSLimit: return ["iOS Limit", "iOS 한도", "iOS の上限", "iOS 上限", "iOS 上限"]
        case .memFootprint: return ["Footprint", "메모리 사용량", "メモリ使用量", "内存占用", "記憶體佔用"]
        case .memWarnings: return ["Memory Warnings", "메모리 경고", "メモリ警告", "内存警告", "記憶體警告"]
        case .memEvicted: return ["Evicted This Session", "이번 세션에 해제됨", "このセッションで解放", "本次运行已释放", "本次執行已釋放"]
        case .memNotReported: return ["Not reported yet", "아직 보고되지 않음", "まだ報告されていません", "尚未报告", "尚未回報"]
        case .mib: return ["{0} MiB", "{0} MiB", "{0} MiB", "{0} MiB", "{0} MiB"]
        case .memPeak: return ["Peak Footprint", "최대 사용량", "ピーク使用量", "峰值占用", "峰值佔用"]
        case .memModTextures: return ["Mod Textures in Memory", "메모리의 모드 텍스처", "メモリ上のMODテクスチャ", "内存中的模组纹理", "記憶體中的模組紋理"]
        case .memOfBudget: return ["{0} of {1}", "{0} / {1}", "{0} / {1}", "{0} / {1}", "{0} / {1}"]
        case .memFreeMemory: return ["Free Memory", "사용 가능한 메모리", "使用可能なメモリ", "可用内存", "可用記憶體"]
        case .gib: return ["{0} GiB", "{0} GiB", "{0} GiB", "{0} GiB", "{0} GiB"]
        case .memHeadroom: return ["Headroom", "여유 메모리", "空きメモリ", "剩余可用", "剩餘可用"]
        case .memLimitEntitled: return ["Increased Memory Limit", "메모리 한도 증가", "メモリ上限の引き上げ", "提高内存限制", "提高記憶體限制"]
        case .exportDiagnostics: return ["Export Diagnostics", "진단 정보 내보내기", "診断情報を書き出す", "导出诊断信息", "匯出診斷資訊"]
        case .exportDiagnosticsFooter: return ["Export Diagnostics shares a zip of the log, memory figures, settings and mod list, with no game files or account data.", "진단 정보 내보내기는 로그, 메모리 기록, 설정, 모드 목록을 zip 파일로 공유하며 게임 파일이나 계정 정보는 담지 않습니다.", "「診断情報を書き出す」はログ・メモリの記録・設定・MOD一覧をzipで共有します。ゲームのファイルやアカウント情報は含みません。", "“导出诊断信息”会把日志、内存记录、设置和模组列表打包为 zip 分享，不含游戏文件或账号信息。", "「匯出診斷資訊」會把日誌、記憶體記錄、設定和模組列表打包成 zip 分享，不含遊戲檔案或帳號資訊。"]
        case .toastExportFailed: return ["Could not create the diagnostics file — see Logs in Settings", "진단 파일을 만들지 못했습니다 — 설정의 로그를 확인하세요", "診断ファイルを作成できませんでした — 設定の「ログ」を確認してください", "无法创建诊断文件 — 请查看“设置”中的“日志”", "無法建立診斷檔案 — 請查看「設定」中的「日誌」"]
        // MARK: Manage Mods Storage
        case .storageInUseCount: return ["{0} in use", "사용 중 {0}개", "使用中 {0} 件", "使用中 {0} 个", "使用中 {0} 個"]
        case .storageNotInUseCount: return ["{0} not in use", "사용 안 함 {0}개", "未使用 {0} 件", "未使用 {0} 个", "未使用 {0} 個"]
        case .storageModsBytes: return ["{0} mods", "모드 {0}", "MOD {0}", "模组 {0}", "模組 {0}"]
        case .storageCacheBytes: return ["{0} cache", "캐시 {0}", "キャッシュ {0}", "缓存 {0}", "快取 {0}"]
        case .storageSelectedBytes: return ["{0} Selected", "{0} 선택됨", "{0} 選択中", "已选择 {0}", "已選擇 {0}"]
        case .storageCalculating: return ["Calculating…", "계산 중…", "計算中…", "正在计算…", "正在計算…"]
        case .storageModSize: return ["{0} ({1} cache)", "{0} (캐시 {1})", "{0}（キャッシュ {1}）", "{0}（缓存 {1}）", "{0}（快取 {1}）"]
        case .storageAllInUse: return ["All mods are in use", "모든 모드가 사용 중입니다", "すべてのMODが使用中です", "所有模组都在使用中", "所有模組都在使用中"]
        case .storageEmptyFooter: return ["Mods that are off or replaced by another version show here.", "꺼져 있거나 다른 버전으로 바뀐 모드가 여기에 표시됩니다.", "オフのMODや、別のバージョンに切り替えたMODがここに表示されます。", "已关闭或被其他版本替换的模组会显示在这里。", "已關閉或被其他版本取代的模組會顯示在這裡。"]
        case .clearUnusedCache: return ["Clear Unused Cache", "사용하지 않는 캐시 지우기", "未使用のキャッシュを消去", "清理未使用的缓存", "清理未使用的快取"]
        case .clearUnusedCacheFooter: return ["Mods in use keep their cache.", "사용 중인 모드의 캐시는 유지됩니다.", "使用中のMODのキャッシュは残ります。", "正在使用的模组会保留缓存。", "正在使用的模組會保留快取。"]
        case .clearUnusedCacheTitle: return ["Clear Unused Cache?", "사용하지 않는 캐시를 지울까요?", "未使用のキャッシュを消去しますか？", "要清理未使用的缓存吗？", "要清理未使用的快取嗎？"]
        case .clearUnusedCacheMessage: return ["This frees {0}.", "{0}의 공간이 확보됩니다.", "{0} を解放します。", "将释放 {0}。", "將釋放 {0}。"]
        case .storageDeleteTitle: return ["Delete {0} mod?|Delete {0} mods?", "모드 {0}개를 삭제할까요?", "{0} 件のMODを削除しますか？", "要删除 {0} 个模组吗？", "要刪除 {0} 個模組嗎？"]
        case .storageDeleteMessage: return ["This frees {0} and cannot be undone.", "{0}의 공간이 확보되며 되돌릴 수 없습니다.", "{0} を解放します。元に戻せません。", "将释放 {0}，且无法撤销。", "將釋放 {0}，且無法復原。"]
        case .storageDeleteNoSize: return ["This cannot be undone.", "되돌릴 수 없습니다.", "元に戻せません。", "此操作无法撤销。", "此操作無法復原。"]
        // MARK: Character data
        case .charDataBuilding: return ["Reading the game's data…", "게임 데이터를 읽는 중…", "ゲームのデータを読み込み中…", "正在读取游戏数据…", "正在讀取遊戲資料…"]
        case .charDataNotLoaded: return ["Character Data Hasn't Been Loaded", "캐릭터 데이터를 아직 불러오지 않았습니다", "キャラクターデータはまだ読み込まれていません", "尚未加载角色数据", "尚未載入角色資料"]
        case .charDataFirstInstall: return ["If this is your first installation, character data loads only after the game has downloaded its assets and is ready to start. You can already add your mods in the meantime.", "처음 설치했다면 게임이 리소스 다운로드를 마치고 시작할 준비가 된 뒤에야 캐릭터 데이터를 불러옵니다. 그동안에도 모드는 미리 추가할 수 있습니다.", "初めてインストールした場合、キャラクターデータはゲームがアセットのダウンロードを終えて起動の準備ができてから読み込まれます。その間にもMODは追加できます。", "如果是首次安装，角色数据要等游戏下载完资源、准备好启动后才会加载。在此期间你已经可以先添加模组。", "如果是首次安裝，角色資料要等遊戲下載完資源、準備好啟動後才會載入。在這段期間你已經可以先加入模組。"]
        case .diagnostics: return ["Diagnostics", "진단", "診断", "诊断", "診斷"]
        case .creditBrownDustX: return ["The mod format and folder rules this loader reads, so PC mods work unchanged.", "이 로더가 읽는 모드 형식과 폴더 규칙으로, PC용 모드를 그대로 쓸 수 있습니다.", "このローダーが読み込むMOD形式とフォルダのルール。PC用のMODをそのまま使えます。", "本加载器读取的模组格式与文件夹规则，PC 模组无需改动即可使用。", "本載入器讀取的模組格式與資料夾規則，PC 模組無需改動即可使用。"]
        case .creditSpine: return ["The game's own runtime. Mods use its .skel/.json and .atlas formats.", "게임 자체 런타임이며 모드는 .skel/.json 및 .atlas 형식을 사용합니다.", "ゲーム自身のランタイム。MODはその .skel/.json と .atlas 形式を使います。", "游戏自带的运行库。模组使用其 .skel/.json 和 .atlas 格式。", "遊戲內建的執行庫。模組使用其 .skel/.json 和 .atlas 格式。"]
        case .officialRepository: return ["Official Repository", "공식 저장소", "公式リポジトリ", "官方仓库", "官方儲存庫"]
        case .buyMeACoffee: return ["Buy Me a Coffee", "Buy Me a Coffee", "Buy Me a Coffee", "Buy Me a Coffee", "Buy Me a Coffee"]
        case .supportProject: return ["Support the project", "프로젝트 후원하기", "プロジェクトを支援する", "支持本项目", "支持本專案"]
        // MARK: Language page
        case .languageFooter: return ["Sets the manager's text and the character and costume names. Automatic follows the game's language (the system's until the manager has read it from the game once).", "관리자 화면의 텍스트와 캐릭터·코스튬 이름에 적용됩니다. 자동은 게임 언어를 따릅니다(관리자가 게임에서 한 번 읽어 오기 전에는 시스템 언어).", "マネージャーの表示とキャラクター・コスチューム名の言語です。自動はゲームの言語に従います（マネージャーがゲームから一度読み取るまではシステムの言語）。", "用于管理器界面文字以及角色和服装名称。“自动”跟随游戏语言（管理器首次从游戏读取之前使用系统语言）。", "用於管理器介面文字以及角色和服裝名稱。「自動」跟隨遊戲語言（管理器首次從遊戲讀取之前使用系統語言）。"]
        case .langAutoGame: return ["{0} — the game's language", "{0} — 게임 언어", "{0} — ゲームの言語", "{0} — 游戏语言", "{0} — 遊戲語言"]
        case .langAutoSystem: return ["{0} — the system language", "{0} — 시스템 언어", "{0} — システムの言語", "{0} — 系统语言", "{0} — 系統語言"]
        case .langEnglish: return ["English", "영어", "英語", "英语", "英文"]
        case .langKorean: return ["Korean", "한국어", "韓国語", "韩语", "韓文"]
        case .langJapanese: return ["Japanese", "일본어", "日本語", "日语", "日文"]
        case .langSimplifiedChinese: return ["Simplified Chinese", "중국어(간체)", "中国語（簡体字）", "简体中文", "簡體中文"]
        case .langTraditionalChinese: return ["Traditional Chinese", "중국어(번체)", "中国語（繁体字）", "繁体中文", "繁體中文"]
        // MARK: Mods tab
        case .modsSearchPlaceholder: return ["Targets, characters or mod folders", "대상, 캐릭터 또는 모드 폴더", "対象、キャラクター、MODフォルダ", "目标、角色或模组文件夹", "目標、角色或模組資料夾"]
        case .importMods: return ["Import Mods", "모드 가져오기", "MODを読み込む", "导入模组", "匯入模組"]
        case .variantCount: return ["{0} version|{0} versions", "버전 {0}개", "{0} バージョン", "{0} 个版本", "{0} 個版本"]
        case .inUseAX: return ["In use: {0}", "사용 중: {0}", "使用中：{0}", "使用中：{0}", "使用中：{0}"]
        case .offOriginalArt: return ["Off — original art", "꺼짐 — 원본 아트", "オフ — 元のアート", "关闭 — 原版美术", "關閉 — 原版美術"]
        case .badgeError: return ["Error", "오류", "エラー", "错误", "錯誤"]
        case .badgeFileIssue: return ["File issue", "파일 문제", "ファイルの問題", "文件问题", "檔案問題"]
        case .badgeCompat: return ["Compat", "호환", "互換", "兼容", "相容"]
        case .needsAttention: return ["needs attention", "확인 필요", "要確認", "需要处理", "需要處理"]
        case .noModsTitle: return ["No Mods Yet", "아직 모드가 없습니다", "MODがまだありません", "还没有模组", "還沒有模組"]
        case .noModsMessage: return ["Import a .zip, .7z, .rar or folder, or put mod folders or archives into the {0} in the app's Documents.", ".zip·.7z·.rar 파일이나 폴더를 가져오거나 앱 Documents의 {0}에 모드 폴더나 압축 파일을 넣으세요.", ".zip・.7z・.rar かフォルダを読み込むか、アプリのDocuments内の{0}にMODフォルダやアーカイブを入れてください。", "导入 .zip、.7z、.rar 或文件夹，或把模组文件夹或压缩包放进应用 Documents 中的{0}。", "匯入 .zip、.7z、.rar 或資料夾，或把模組資料夾或壓縮檔放進 App 的 Documents 中的{0}。"]
        case .noResultsFiltered: return ["No targets match the search and the current filter.", "검색어와 현재 필터에 맞는 대상이 없습니다.", "検索と現在のフィルタに一致する対象はありません。", "没有符合搜索和当前筛选条件的目标。", "沒有符合搜尋和目前篩選條件的目標。"]
        case .noModsFiltered: return ["No mods match the search and the current filter.", "검색어와 현재 필터에 맞는 모드가 없습니다.", "検索と現在のフィルタに一致するMODはありません。", "没有符合搜索和当前筛选条件的模组。", "沒有符合搜尋和目前篩選條件的模組。"]
        case .noModsQuery: return ["No mods match “{0}”.", "“{0}”와(과) 일치하는 모드가 없습니다.", "「{0}」に一致するMODはありません。", "没有与“{0}”匹配的模组。", "沒有與「{0}」相符的模組。"]
        case .noResultsQuery: return ["No targets match “{0}”.", "“{0}”와(과) 일치하는 대상이 없습니다.", "「{0}」に一致する対象はありません。", "没有与“{0}”匹配的目标。", "沒有與「{0}」相符的目標。"]
        case .useVersion: return ["Use Version", "버전 선택", "使うバージョン", "使用版本", "使用版本"]
        case .turnOffOriginal: return ["Turn Off (Original Art)", "끄기(원본 아트)", "オフ（元のアート）", "关闭（原版美术）", "關閉（原版美術）"]
        case .turnOn: return ["Turn On", "켜기", "オン", "开启", "開啟"]
        case .turnOff: return ["Turn Off", "끄기", "オフ", "关闭", "關閉"]
        case .edit: return ["Edit", "편집", "編集", "编辑", "編輯"]
        case .selectAll: return ["Select All", "모두 선택", "すべて選択", "全选", "全選"]
        case .deselectAll: return ["Deselect All", "모두 선택 해제", "すべて選択解除", "取消全选", "取消全選"]
        case .selectMods: return ["Select Mods", "모드 선택", "MODを選択", "选择模组", "選擇模組"]
        case .selectedCount: return ["{0} Selected", "{0}개 선택됨", "{0} 件選択中", "已选择 {0} 项", "已選擇 {0} 項"]
        case .deleteTargetsTitle: return ["Delete {0} target?|Delete {0} targets?", "대상 {0}개를 삭제할까요?", "{0} 件の対象を削除しますか？", "要删除 {0} 个目标吗？", "要刪除 {0} 個目標嗎？"]
        case .deleteTargetsMessage: return ["Every version of them is removed from the Mods folder, {0} folder in all. They show their original art the next time they load. This cannot be undone.|Every version of them is removed from the Mods folder, {0} folders in all. They show their original art the next time they load. This cannot be undone.", "모든 버전이 Mods 폴더에서 삭제됩니다(폴더 {0}개). 다음에 불러올 때 원본 아트로 표시됩니다. 되돌릴 수 없습니다.", "すべてのバージョンがModsフォルダから削除されます（{0} フォルダ）。次に読み込んだときから元のアートで表示されます。元に戻せません。", "它们的所有版本都将从 Mods 文件夹中删除（共 {0} 个文件夹）。下次加载时会显示原版美术。此操作无法撤销。", "它們的所有版本都將從 Mods 資料夾中刪除（共 {0} 個資料夾）。下次載入時會顯示原版美術。此操作無法復原。"]
        case .toastDeletedFolders: return ["Deleted {0} mod folder|Deleted {0} mod folders", "모드 폴더 {0}개를 삭제했습니다", "{0} 件のMODフォルダを削除しました", "已删除 {0} 个模组文件夹", "已刪除 {0} 個模組資料夾"]
        case .modsViewTypes: return ["Types", "유형", "種類", "类型", "類型"]
        case .modsViewFolders: return ["Folders", "폴더", "フォルダ", "文件夹", "資料夾"]
        // MARK: Variant chooser
        case .noModsShort: return ["No Mods", "모드 없음", "MODなし", "无模组", "無模組"]
        case .noModReplaces: return ["No mod folder replaces {0} any more.", "{0}을(를) 교체하는 모드 폴더가 더 이상 없습니다.", "{0} を置き換えるMODフォルダはもうありません。", "已没有替换 {0} 的模组文件夹。", "已沒有替換 {0} 的模組資料夾。"]
        case .noModsInstalled: return ["No mods installed", "설치된 모드 없음", "インストール済みのMODなし", "未安装模组", "未安裝模組"]
        case .noModsInstalledHint: return ["A mod for this target needs “{0}”. Tap to copy the name.", "이 대상의 모드에는 “{0}” 파일이 필요합니다. 탭하면 이름을 복사합니다.", "この対象のMODには「{0}」が必要です。タップで名前をコピーします。", "此目标的模组需要“{0}”。轻点可复制名称。", "此目標的模組需要「{0}」。點一下可複製名稱。"]
        case .originalArt: return ["The game's original art", "게임 원본 아트", "ゲーム本来のアート", "游戏原版美术", "遊戲原版美術"]
        case .offAX: return ["Off, original art for {0}", "끔, {0} 원본 아트", "オフ、{0} の元のアート", "关闭，{0} 使用原版美术", "關閉，{0} 使用原版美術"]
        case .inUse: return ["In use", "사용 중", "使用中", "使用中", "使用中"]
        case .inUseLoaded: return ["In use · loaded", "사용 중 · 불러옴", "使用中 · 読み込み済み", "使用中 · 已加载", "使用中 · 已載入"]
        case .loadErrorSeeLog: return ["Load error — see Log", "불러오기 오류 — 로그 확인", "読み込みエラー — ログを確認", "加载出错 — 请看日志", "載入出錯 — 請看日誌"]
        case .fileIssueCount: return ["{0} file issue|{0} file issues", "파일 문제 {0}개", "ファイルの問題 {0} 件", "{0} 个文件问题", "{0} 個檔案問題"]
        case .targetFooter: return ["Tap a version to use it, and ⓘ for more details.", "버전을 탭하면 사용하고, ⓘ에서 자세한 내용을 볼 수 있습니다.", "バージョンをタップすると使用し、ⓘ で詳細を表示します。", "轻点某个版本即可使用，轻点 ⓘ 查看详情。", "點一下某個版本即可使用，點一下 ⓘ 查看詳情。"]
        case .target: return ["Target", "대상", "対象", "目标", "目標"]
        case .type: return ["Type", "유형", "種類", "类型", "類型"]
        case .character: return ["Character", "캐릭터", "キャラクター", "角色", "角色"]
        case .costume: return ["Costume", "코스튬", "コスチューム", "服装", "服裝"]
        case .seenThisSession: return ["Seen This Session", "이번 세션에서 확인", "このセッションで検出", "本次运行已出现", "本次執行已出現"]
        case .costumeID: return ["Costume ID", "코스튬 ID", "コスチュームID", "服装 ID", "服裝 ID"]
        case .grade: return ["Grade", "등급", "レアリティ", "星级", "星級"]
        case .element: return ["Element", "속성", "属性", "属性", "屬性"]
        case .standingCutscene: return ["Standing / Cutscene", "스탠딩 / 컷신", "立ち絵 / カットシーン", "立绘 / 过场动画", "立繪 / 過場動畫"]
        case .names: return ["Names", "이름", "名前", "名称", "名稱"]
        case .elementFire: return ["Fire", "불", "火", "火", "火"]
        case .elementWater: return ["Water", "물", "水", "水", "水"]
        case .elementWind: return ["Wind", "바람", "風", "风", "風"]
        case .elementLight: return ["Light", "빛", "光", "光", "光"]
        case .elementDark: return ["Dark", "어둠", "闇", "暗", "暗"]
        case .useThisVersion: return ["Use This Version", "이 버전 사용", "このバージョンを使う", "使用此版本", "使用此版本"]
        case .deleteTitle: return ["Delete “{0}”?", "“{0}”을(를) 삭제할까요?", "「{0}」を削除しますか？", "要删除“{0}”吗？", "要刪除「{0}」嗎？"]
        case .deleteMessage: return ["The folder mods/{0} is removed. This cannot be undone.", "mods/{0} 폴더가 삭제됩니다. 되돌릴 수 없습니다.", "フォルダ mods/{0} が削除されます。元に戻せません。", "将删除文件夹 mods/{0}。此操作无法撤销。", "將刪除資料夾 mods/{0}。此操作無法復原。"]
        case .deleteMod: return ["Delete Mod", "모드 삭제", "MODを削除", "删除模组", "刪除模組"]
        case .deleteModEllipsis: return ["Delete Mod…", "모드 삭제…", "MODを削除…", "删除模组…", "刪除模組…"]
        // MARK: Mod detail and rename
        case .modTitle: return ["Mod", "모드", "MOD", "模组", "模組"]
        case .modNotFound: return ["Mod Not Found", "모드를 찾을 수 없음", "MODが見つかりません", "找不到模组", "找不到模組"]
        case .modNotFoundMessage: return ["This mod was renamed or removed.", "이 모드는 이름이 바뀌었거나 삭제되었습니다.", "このMODは名前が変更されたか削除されました。", "此模组已被重命名或删除。", "此模組已被重新命名或刪除。"]
        case .detailUseFooter: return ["Only one version of {1} can be on: turning this one on switches the other one off.|Only one version of {1} can be on: turning this one on switches the other {0} off.", "{1}은(는) 한 번에 한 버전만 켤 수 있습니다. 이 버전을 켜면 나머지 {0}개는 꺼집니다.", "{1} でオンにできるのは1つだけです。これをオンにすると、ほかの {0} 個はオフになります。", "{1} 同时只能开启一个版本：开启此版本会关闭其余 {0} 个。", "{1} 同時只能開啟一個版本：開啟此版本會關閉其餘 {0} 個。"]
        case .lastLoadFailed: return ["The last load failed. Logs in Settings has the details.", "마지막 불러오기에 실패했습니다. 자세한 내용은 설정의 로그에 있습니다.", "前回の読み込みに失敗しました。詳細は設定の「ログ」にあります。", "上次加载失败，详情见“设置”中的“日志”。", "上次載入失敗，詳情見「設定」中的「日誌」。"]
        case .compatNote: return ["Made for an older game version. Ask its creator for an update if it looks wrong.", "이전 게임 버전용으로 만들어졌습니다. 이상하게 보이면 제작자에게 업데이트를 요청하세요.", "以前のバージョンのゲーム向けに作られています。表示がおかしい場合は、作者に更新を依頼してください。", "为旧版游戏制作。如果显示异常，请向作者索取更新。", "為舊版遊戲製作。如果顯示異常，請向作者索取更新。"]
        case .compatNoteVersions: return ["Made for Spine {0}. The game now uses Spine {1}. Ask its creator for an update if it looks wrong.", "Spine {0} 버전용으로 만들어졌습니다. 지금 게임은 Spine {1} 버전을 사용합니다. 이상하게 보이면 제작자에게 업데이트를 요청하세요.", "Spine {0} 向けに作られています。現在のゲームは Spine {1} を使用しています。表示がおかしい場合は、作者に更新を依頼してください。", "为 Spine {0} 制作。游戏现在使用 Spine {1}。如果显示异常，请向作者索取更新。", "為 Spine {0} 製作。遊戲現在使用 Spine {1}。如果顯示異常，請向作者索取更新。"]
        case .problems: return ["Problems", "문제", "問題", "问题", "問題"]
        case .replaces: return ["Replaces", "교체 대상", "置き換え対象", "替换", "替換"]
        case .loaded: return ["Loaded", "불러옴", "読み込み済み", "已加载", "已載入"]
        case .cachedNotInUse: return ["Cached (not in use)", "캐시됨(사용 안 함)", "キャッシュ済み（未使用）", "已缓存（未使用）", "已快取（未使用）"]
        case .location: return ["Location", "위치", "場所", "位置", "位置"]
        case .files: return ["Files", "파일", "ファイル", "文件", "檔案"]
        case .filesFooter: return ["Tap Location to copy the folder's path, or an image to view it full size.", "위치를 탭하면 폴더 경로가 복사되고, 이미지를 탭하면 원래 크기로 볼 수 있습니다.", "「場所」をタップするとフォルダのパスをコピーし、画像をタップすると原寸で表示します。", "轻点“位置”可复制文件夹路径，轻点图片可查看原图。", "點一下「位置」可複製資料夾路徑，點一下圖片可查看原圖。"]
        case .replacesFooter: return ["Tap Replaces to copy the target name.", "교체 대상을 탭하면 대상 이름이 복사됩니다.", "「置き換え対象」をタップすると対象名をコピーします。", "轻点“替换”可复制目标名称。", "點一下「替換」可複製目標名稱。"]
        case .renameMod: return ["Rename Mod", "모드 이름 변경", "MODの名前を変更", "重命名模组", "重新命名模組"]
        case .folderName: return ["Folder name", "폴더 이름", "フォルダ名", "文件夹名称", "資料夾名稱"]
        case .folderNameHeader: return ["Folder Name", "폴더 이름", "フォルダ名", "文件夹名称", "資料夾名稱"]
        case .renameFooter: return ["Renames the folder mods/{0}. A mod that is off stays off.", "mods/{0} 폴더의 이름을 바꿉니다. 꺼져 있던 모드는 꺼진 채로 유지됩니다.", "フォルダ mods/{0} の名前を変更します。オフのMODはオフのままです。", "重命名文件夹 mods/{0}。已关闭的模组保持关闭。", "重新命名資料夾 mods/{0}。已關閉的模組保持關閉。"]
        // MARK: Live preview (mod detail)
        case .livePreview: return ["Live Preview", "실시간 미리보기", "ライブプレビュー", "实时预览", "即時預覽"]
        case .tryAgain: return ["Try Again", "다시 시도", "再試行", "重试", "重試"]
        case .previewRendering: return ["Rendering with the game…", "게임으로 그리는 중…", "ゲームで描画しています…", "正在由游戏绘制…", "正在由遊戲繪製…"]
        case .previewWaiting: return ["Waiting for the game…", "게임을 기다리는 중…", "ゲームを待っています…", "正在等待游戏…", "正在等待遊戲…"]
        case .previewNoEngine: return ["Not available without the game", "게임 없이는 사용할 수 없습니다", "ゲームなしでは利用できません", "没有游戏时不可用", "沒有遊戲時無法使用"]
        case .previewNothing: return ["Nothing to animate in this mod", "이 모드에는 움직일 것이 없습니다", "このMODにはアニメーションするものがありません", "此模组没有可播放的动画", "此模組沒有可播放的動畫"]
        case .previewFailed: return ["The game could not draw this mod", "게임이 이 모드를 그리지 못했습니다", "ゲームはこのMODを描画できませんでした", "游戏无法绘制此模组", "遊戲無法繪製此模組"]
        case .fullScreen: return ["Full Screen", "전체 화면", "フルスクリーン", "全屏", "全螢幕"]
        case .previewAnimation: return ["Animation: {0}", "애니메이션: {0}", "アニメーション：{0}", "动画：{0}", "動畫：{0}"]
        case .previewSetupPose: return ["Setup pose (no animation)", "기본 포즈 (애니메이션 없음)", "セットアップポーズ（アニメーションなし）", "初始姿势（无动画）", "初始姿勢（無動畫）"]
        case .previewZoomHint: return ["Pinch or double-tap to zoom, drag to move", "핀치하거나 두 번 탭해 확대하고, 드래그해 이동합니다", "ピンチまたはダブルタップで拡大、ドラッグで移動", "双指捏合或轻点两下缩放，拖移以移动", "雙指撥動或點兩下縮放，拖移以移動"]
        case .previewPlay: return ["Play", "재생", "再生", "播放", "播放"]
        case .previewPause: return ["Pause", "일시 정지", "一時停止", "暂停", "暫停"]
        case .previewTimeline: return ["Timeline", "타임라인", "タイムライン", "时间轴", "時間軸"]
        case .previewTimeValue: return ["{0} of {1}", "{1} 중 {0}", "{1}中{0}", "{0}，共{1}", "{0}，共{1}"]
        case .previewSeconds: return ["{0} s", "{0}초", "{0}秒", "{0}秒", "{0}秒"]
        case .previewAnimationMenu: return ["Animation", "애니메이션", "アニメーション", "动画", "動畫"]
        case .previewSetupPoseItem: return ["Setup Pose", "기본 포즈", "セットアップポーズ", "初始姿势", "初始姿勢"]
        // MARK: Characters tab
        case .charactersSearchPlaceholder: return ["Character, costume or ID", "캐릭터, 코스튬 또는 ID", "キャラクター、コスチューム、ID", "角色、服装或 ID", "角色、服裝或 ID"]
        case .onlyCostumesWithMods: return ["Only Costumes With Mods", "모드가 있는 코스튬만", "MODのあるコスチュームのみ", "仅显示有模组的服装", "僅顯示有模組的服裝"]
        case .modCount: return ["{0} mod|{0} mods", "모드 {0}개", "MOD {0} 件", "{0} 个模组", "{0} 個模組"]
        case .oneIsOn: return ["one is on", "하나 사용 중", "1つ使用中", "有一个已开启", "有一個已開啟"]
        case .allOff: return ["all off", "모두 꺼짐", "すべてオフ", "全部关闭", "全部關閉"]
        case .noCharacterData: return ["No Character Data", "캐릭터 데이터 없음", "キャラクターデータがありません", "没有角色数据", "沒有角色資料"]
        case .noCharacterDataMessage: return ["The game's character data could not be read. See Logs in Settings.", "게임의 캐릭터 데이터를 읽지 못했습니다. 설정의 로그를 확인하세요.", "ゲームのキャラクターデータを読み込めませんでした。設定の「ログ」を確認してください。", "无法读取游戏的角色数据，请查看“设置”中的“日志”。", "無法讀取遊戲的角色資料，請查看「設定」中的「日誌」。"]
        case .noModdedCharacters: return ["No Modded Characters", "모드가 있는 캐릭터 없음", "MODのあるキャラクターはいません", "没有已加模组的角色", "沒有已加模組的角色"]
        case .noModdedCharactersMessage: return ["None of your mods replaces a known costume yet.", "아직 알려진 코스튬을 교체하는 모드가 없습니다.", "既知のコスチュームを置き換えるMODはまだありません。", "你的模组中还没有替换已知服装的。", "你的模組中還沒有替換已知服裝的。"]
        case .nothingMatches: return ["Nothing matches “{0}”.", "“{0}”와(과) 일치하는 항목이 없습니다.", "「{0}」に一致するものはありません。", "没有与“{0}”匹配的内容。", "沒有與「{0}」相符的內容。"]
        case .showAllCharacters: return ["Show All Characters", "모든 캐릭터 보기", "すべてのキャラクターを表示", "显示全部角色", "顯示全部角色"]
        // MARK: Import
        case .chooseFiles: return ["Choose Files…", "파일 선택…", "ファイルを選択…", "选择文件…", "選擇檔案…"]
        case .chooseFolder: return ["Choose Folder…", "폴더 선택…", "フォルダを選択…", "选择文件夹…", "選擇資料夾…"]
        case .folderIsModsTitle: return ["Choose Another Folder", "다른 폴더를 선택하세요", "別のフォルダを選択してください", "请选择其他文件夹", "請選擇其他資料夾"]
        case .folderIsModsMessage: return ["This is the Mods folder or a folder that holds it. Its mods are already installed. Choose a folder outside it.", "Mods 폴더이거나 Mods 폴더를 담고 있는 폴더입니다. 그 안의 모드는 이미 설치되어 있습니다. 그 밖의 폴더를 선택하세요.", "Modsフォルダ、またはそれを含むフォルダです。その中のMODはすでにインストールされています。それ以外のフォルダを選択してください。", "这是 Mods 文件夹或包含它的文件夹，其中的模组已经安装。请选择它之外的文件夹。", "這是 Mods 資料夾或包含它的資料夾，其中的模組已經安裝。請選擇它之外的資料夾。"]
        case .clear: return ["Clear", "지우기", "クリア", "清除", "清除"]
        case .clearResults: return ["Clear Results", "결과 지우기", "結果をクリア", "清除结果", "清除結果"]
        case .addMods: return ["Add Mods", "모드 추가", "MODを追加", "添加模组", "加入模組"]
        case .addModsFooter: return ["Choose one or more files. Mods are installed into the {0} in the app's Documents.", "파일을 하나 이상 선택하세요. 모드는 앱 Documents의 {0}에 설치됩니다.", "ファイルを1つ以上選択します。MODはアプリのDocuments内の{0}にインストールされます。", "选择一个或多个文件。模组会安装到应用 Documents 中的{0}。", "選擇一個或多個檔案。模組會安裝到 App 的 Documents 中的{0}。"]
        case .modsFolderLink: return ["mods folder", "mods 폴더", "modsフォルダ", "mods 文件夹", "mods 資料夾"]
        case .modsFolderNote: return ["Drop your mods here!\n\nEach mod goes in a folder of its own. Sort them into folders any way you like. Archives (.zip, .7z, .rar) unpack by themselves when you return to the game or pull to refresh the Mods tab.\n", "여기에 모드를 넣으세요!\n\n모드마다 폴더 하나씩 넣으면 됩니다. 폴더 안에 폴더를 만들어 원하는 대로 정리해도 됩니다. 압축 파일(.zip, .7z, .rar)은 게임으로 돌아가거나 모드 탭을 아래로 당겨 새로 고치면 자동으로 풀립니다.\n", "ここにMODを入れてください！\n\nMODはそれぞれ1つのフォルダに入れます。フォルダの中にフォルダを作って、好きなように整理できます。アーカイブ（.zip、.7z、.rar）は、ゲームに戻ったときか、MODタブを引っ張って更新したときに自動で展開されます。\n", "把模组放在这里！\n\n每个模组放在单独的文件夹里。可以用多层文件夹随意整理。压缩包（.zip、.7z、.rar）会在你回到游戏或在模组标签页下拉刷新时自动解压。\n", "把模組放在這裡！\n\n每個模組放在單獨的資料夾裡。可以用多層資料夾隨意整理。壓縮檔（.zip、.7z、.rar）會在你回到遊戲或在模組分頁下拉重新整理時自動解壓縮。\n"]
        case .chooseFolderFooter: return ["For a folder of mods. Each one can be a .zip, .7z or .rar, or an unpacked mod folder. The easiest way to bring over the mods you already have: zip your whole mods folder, send it to this device, unpack it in Files, then choose it here.", "모드 폴더를 가져옵니다. 각 모드는 .zip, .7z, .rar 파일이거나 압축을 푼 모드 폴더일 수 있습니다. 이미 가진 모드를 옮기는 가장 쉬운 방법: 모드 폴더 전체를 압축해 이 기기로 보내고, 파일 앱에서 압축을 푼 다음 여기서 선택하세요.", "MODのフォルダを読み込みます。各MODは .zip、.7z、.rar のファイル、または展開済みのMODフォルダです。手持ちのMODを移すいちばん簡単な方法：MODフォルダ全体をZIPにしてこのデバイスに送り、「ファイル」アプリで展開してから、ここで選択します。", "导入一个模组文件夹。其中每个模组可以是 .zip、.7z、.rar 文件，也可以是解压后的模组文件夹。迁移已有模组最简单的方法：把整个模组文件夹压缩，传到这台设备，在“文件”App 中解压，然后在这里选择它。", "匯入一個模組資料夾。其中每個模組可以是 .zip、.7z、.rar 檔，也可以是解壓縮後的模組資料夾。移轉現有模組最簡單的方法：把整個模組資料夾壓縮，傳到這台裝置，在「檔案」App 中解壓縮，然後在這裡選擇它。"]
        case .chooseFolderFooterMac: return ["For a folder of mods. Each one can be a .zip, .7z or .rar, or an unpacked mod folder. To bring over the mods you already have, copy your whole mods folder to this Mac, then choose it here.", "모드 폴더를 가져옵니다. 각 모드는 .zip, .7z, .rar 파일이거나 압축을 푼 모드 폴더일 수 있습니다. 이미 가진 모드를 옮기려면 모드 폴더 전체를 이 Mac에 복사한 다음 여기서 선택하세요.", "MODのフォルダを読み込みます。各MODは .zip、.7z、.rar のファイル、または展開済みのMODフォルダです。手持ちのMODを移すには、MODフォルダ全体をこのMacにコピーしてから、ここで選択します。", "导入一个模组文件夹。其中每个模组可以是 .zip、.7z、.rar 文件，也可以是解压后的模组文件夹。要迁移已有模组，把整个模组文件夹复制到这台 Mac，然后在这里选择它。", "匯入一個模組資料夾。其中每個模組可以是 .zip、.7z、.rar 檔，也可以是解壓縮後的模組資料夾。要移轉現有模組，把整個模組資料夾複製到這台 Mac，然後在這裡選擇它。"]
        case .replacesList: return ["Replaces: {0}", "교체: {0}", "置き換え：{0}", "替换：{0}", "替換：{0}"]
        case .results: return ["Results", "결과", "結果", "结果", "結果"]
        case .errNoModfile: return ["No .modfile found — this doesn't look like a Brown Dust 2 mod.", ".modfile이 없습니다. 브라운더스트2 모드가 아닌 것 같습니다.", ".modfile が見つかりません。ブラウンダスト2のMODではないようです。", "未找到 .modfile — 这看起来不是《棕色尘埃2》的模组。", "找不到 .modfile — 這看起來不是《棕色塵埃2》的模組。"]
        case .errUnsupportedArchive: return [".{0} archives can't be opened here. Extract it with another app (Files, The Unarchiver, 7-Zip), then import the folder or re-pack it as .zip.", ".{0} 압축 파일은 여기서 열 수 없습니다. 다른 앱(파일, The Unarchiver, 7-Zip)으로 압축을 푼 뒤 폴더를 가져오거나 .zip으로 다시 압축하세요.", ".{0} アーカイブはここでは開けません。別のアプリ（ファイル、The Unarchiver、7-Zip）で展開してからフォルダを読み込むか、.zip に圧縮し直してください。", "这里无法打开 .{0} 压缩包。请先用其他 App（文件、The Unarchiver、7-Zip）解压，再导入文件夹，或重新打包为 .zip。", "這裡無法開啟 .{0} 壓縮檔。請先用其他 App（檔案、The Unarchiver、7-Zip）解壓縮，再匯入資料夾，或重新壓縮為 .zip。"]
        case .errNotAnArchive: return ["Not a .zip, .7z or .rar archive.", ".zip·.7z·.rar 파일이 아닙니다.", ".zip・.7z・.rar アーカイブではありません。", "不是 .zip、.7z 或 .rar 压缩包。", "不是 .zip、.7z 或 .rar 壓縮檔。"]
        case .errNotAccessible: return ["The file is not accessible.", "파일에 접근할 수 없습니다.", "ファイルにアクセスできません。", "无法访问该文件。", "無法存取該檔案。"]
        case .warnSeveralModfiles: return ["“{0}” has {1} .modfile files. The loader only accepts folders with exactly one.", "“{0}”에 .modfile이 {1}개 있습니다. 로더는 .modfile이 정확히 하나인 폴더만 받습니다.", "「{0}」に .modfile が {1} 個あります。ローダーは .modfile がちょうど1つのフォルダだけを扱います。", "“{0}”含有 {1} 个 .modfile。加载器只接受恰好含一个的文件夹。", "「{0}」含有 {1} 個 .modfile。載入器只接受恰好含一個的資料夾。"]
        case .topLevel: return ["(top level)", "(최상위)", "（最上位）", "（顶层）", "（最上層）"]
        case .reportImported: return ["Imported {0}", "{0} 가져옴", "{0} を読み込みました", "已导入 {0}", "已匯入 {0}"]
        case .fileCount: return ["{0} file|{0} files", "파일 {0}개", "{0} ファイル", "{0} 个文件", "{0} 個檔案"]
        case .warnSymlinks: return ["Skipped {0} symbolic link in the archive.|Skipped {0} symbolic links in the archive.", "압축 파일의 심볼릭 링크 {0}개를 건너뛰었습니다.", "アーカイブ内のシンボリックリンク {0} 個をスキップしました。", "已跳过压缩包中的 {0} 个符号链接。", "已略過壓縮檔中的 {0} 個符號連結。"]
        case .zipNotAZip: return ["Not a ZIP archive (or it is truncated).", "ZIP 파일이 아니거나 잘려 있습니다.", "ZIPアーカイブではないか、途中で切れています。", "不是 ZIP 压缩包（或文件不完整）。", "不是 ZIP 壓縮檔（或檔案不完整）。"]
        case .zipCorrupt: return ["The archive is damaged: {0}.", "압축 파일이 손상되었습니다: {0}.", "アーカイブが破損しています：{0}。", "压缩包已损坏：{0}。", "壓縮檔已損毀：{0}。"]
        case .zipEncrypted: return ["“{0}” is password-protected. Extract it with another tool first.", "“{0}”은(는) 암호로 보호되어 있습니다. 먼저 다른 도구로 압축을 푸세요.", "「{0}」はパスワードで保護されています。先に別のツールで展開してください。", "“{0}”受密码保护。请先用其他工具解压。", "「{0}」受密碼保護。請先用其他工具解壓縮。"]
        case .zipMethod: return ["“{0}” uses compression method {1}, which is not supported (only stored and deflate).", "“{0}”은(는) 지원하지 않는 압축 방식 {1}을(를) 사용합니다(stored와 deflate만 지원).", "「{0}」は未対応の圧縮方式 {1} を使っています（対応は stored と deflate のみ）。", "“{0}”使用了不支持的压缩方式 {1}（仅支持 stored 和 deflate）。", "「{0}」使用了不支援的壓縮方式 {1}（僅支援 stored 和 deflate）。"]
        case .zipCRC: return ["Checksum mismatch in “{0}”. The archive is damaged.", "“{0}”의 체크섬이 맞지 않습니다. 압축 파일이 손상되었습니다.", "「{0}」のチェックサムが一致しません。アーカイブが破損しています。", "“{0}”校验和不匹配。压缩包已损坏。", "「{0}」校驗和不符。壓縮檔已損毀。"]
        case .zipUnsafePath: return ["Refusing an entry with an unsafe path: {0}", "안전하지 않은 경로의 항목은 거부합니다: {0}", "安全でないパスの項目は扱いません：{0}", "拒绝路径不安全的条目：{0}", "拒絕路徑不安全的項目：{0}"]
        case .zipTooLarge: return ["The archive expands to more than 2 GB, so it is not extracted.", "압축을 풀면 2GB가 넘어 풀지 않습니다.", "展開すると2GBを超えるため、展開しません。", "压缩包解压后超过 2 GB，拒绝解压。", "壓縮檔解壓縮後超過 2 GB，拒絕解壓縮。"]
        case .archiveOpen: return ["Could not open the archive: {0}", "압축 파일을 열 수 없습니다: {0}", "アーカイブを開けませんでした：{0}", "无法打开压缩包：{0}", "無法開啟壓縮檔：{0}"]
        case .sevenZipNotA7z: return ["Not a 7z archive (or it is truncated).", "7z 파일이 아니거나 잘려 있습니다.", "7zアーカイブではないか、途中で切れています。", "不是 7z 压缩包（或文件不完整）。", "不是 7z 壓縮檔（或檔案不完整）。"]
        case .sevenZipUnsupported: return ["The archive is password-protected or uses a compression method that can't be unpacked here. Extract it with another tool first, or re-pack it as .zip.", "압축 파일이 암호로 보호되어 있거나 여기서 풀 수 없는 압축 방식을 사용합니다. 먼저 다른 도구로 압축을 푸세요(또는 .zip으로 다시 압축하세요).", "アーカイブがパスワードで保護されているか、ここでは展開できない圧縮方式を使っています。先に別のツールで展開してください（または .zip に圧縮し直してください）。", "压缩包受密码保护，或使用了此处无法解压的压缩方式。请先用其他工具解压（或重新打包为 .zip）。", "壓縮檔受密碼保護，或使用了此處無法解壓縮的壓縮方式。請先用其他工具解壓縮（或重新壓縮為 .zip）。"]
        case .sevenZipTooLarge: return ["Part of the archive is too large to unpack here (a solid block over 512 MB). Re-pack it with smaller solid blocks (7-Zip: -ms=64m) or as .zip.", "압축 파일의 일부가 너무 커서 여기서 풀 수 없습니다(512MB를 넘는 솔리드 블록). 더 작은 솔리드 블록(7-Zip: -ms=64m)이나 .zip으로 다시 압축하세요.", "アーカイブの一部が大きすぎてここでは展開できません（512 MB を超えるソリッドブロック）。より小さいソリッドブロック（7-Zip：-ms=64m）か .zip で圧縮し直してください。", "压缩包中有部分过大，无法在此解压（超过 512 MB 的固实块）。请用更小的固实块（7-Zip：-ms=64m）或 .zip 重新打包。", "壓縮檔中有部分過大，無法在此解壓縮（超過 512 MB 的固實區塊）。請用更小的固實區塊（7-Zip：-ms=64m）或 .zip 重新壓縮。"]
        case .archiveDamaged: return ["The archive is damaged (“{0}” cannot be unpacked). Download it again.", "압축 파일이 손상되었습니다(“{0}”을(를) 풀 수 없음). 다시 다운로드하세요.", "アーカイブが破損しています（「{0}」を展開できません）。もう一度ダウンロードしてください。", "压缩包已损坏（无法解压“{0}”）。请重新下载。", "壓縮檔已損毀（無法解壓縮「{0}」）。請重新下載。"]
        case .archiveIO: return ["Could not unpack the archive: {0}", "압축을 풀 수 없습니다: {0}", "アーカイブを展開できませんでした：{0}", "无法解压压缩包：{0}", "無法解壓縮壓縮檔：{0}"]
        case .archiveMemory: return ["Not enough memory to unpack the archive. Re-pack it with smaller solid blocks (7-Zip: -ms=64m) or as .zip.", "메모리가 부족해 압축을 풀 수 없습니다. 더 작은 솔리드 블록(7-Zip: -ms=64m)이나 .zip으로 다시 압축하세요.", "メモリが足りずアーカイブを展開できません。より小さいソリッドブロック（7-Zip：-ms=64m）か .zip で圧縮し直してください。", "内存不足，无法解压。请用更小的固实块（7-Zip：-ms=64m）或 .zip 重新打包。", "記憶體不足，無法解壓縮。請用更小的固實區塊（7-Zip：-ms=64m）或 .zip 重新壓縮。"]
        case .rarNotARar: return ["Not a RAR archive (or it is truncated).", "RAR 파일이 아니거나 잘려 있습니다.", "RARアーカイブではないか、途中で切れています。", "不是 RAR 压缩包（或文件不完整）。", "不是 RAR 壓縮檔（或檔案不完整）。"]
        case .rarUnsupported: return ["Multi-volume RAR sets and RAR file references can't be unpacked here. Extract it with another tool first, or re-pack it as a single archive.", "분할 RAR와 RAR 파일 참조는 여기서 풀 수 없습니다. 먼저 다른 도구로 압축을 푸세요(또는 하나의 압축 파일로 다시 압축하세요).", "分割RARとRARのファイル参照はここでは展開できません。先に別のツールで展開してください（または1つのアーカイブに圧縮し直してください）。", "这里无法解压分卷 RAR 和 RAR 文件引用。请先用其他工具解压（或重新打包为单个压缩包）。", "這裡無法解壓縮分割 RAR 和 RAR 檔案參照。請先用其他工具解壓縮（或重新壓縮為單一壓縮檔）。"]
        case .rarTooLarge: return ["The archive needs a dictionary over 768 MB to unpack, more than the game can spare. Re-pack it with a smaller dictionary (RAR: -md=256m) or as .zip.", "압축을 풀려면 768MB가 넘는 사전이 필요해 게임에서 감당할 수 없습니다. 더 작은 사전(RAR: -md=256m)이나 .zip으로 다시 압축하세요.", "展開に768 MBを超える辞書が必要で、ゲームでは扱えません。より小さい辞書（RAR：-md=256m）か .zip で圧縮し直してください。", "解压需要超过 768 MB 的字典，游戏无法承受。请用更小的字典（RAR：-md=256m）或 .zip 重新打包。", "解壓縮需要超過 768 MB 的字典，遊戲無法承受。請用更小的字典（RAR：-md=256m）或 .zip 重新壓縮。"]
        case .toastModImported: return ["Mod imported: {0}", "모드를 가져왔습니다: {0}", "MODを読み込みました：{0}", "已导入模组：{0}", "已匯入模組：{0}"]
        case .toastModsImported: return ["{0} mod imported: {1}|{0} mods imported: {1}", "모드 {0}개를 가져왔습니다: {1}", "{0} 件のMODを読み込みました：{1}", "已导入 {0} 个模组：{1}", "已匯入 {0} 個模組：{1}"]
        case .toastImportFailedNamed: return ["Could not import {0}: {1}", "{0}을(를) 가져오지 못했습니다: {1}", "{0} を読み込めませんでした：{1}", "无法导入 {0}：{1}", "無法匯入 {0}：{1}"]
        case .dupSkipped: return ["skipped {0} duplicate of {1}|skipped {0} duplicates of {1}", "{1}의 중복 {0}개 건너뜀", "{1} の重複 {0} 件をスキップ", "跳过了 {0} 个与 {1} 重复的模组", "略過了 {0} 個與 {1} 重複的模組"]
        case .dupAllSkipped: return ["Already installed: skipped {0} duplicate of {1}|Already installed: skipped {0} duplicates of {1}", "이미 설치됨: {1}의 중복 {0}개 건너뜀", "インストール済み：{1} の重複 {0} 件をスキップ", "已安装：跳过了 {0} 个与 {1} 重复的模组", "已安裝：略過了 {0} 個與 {1} 重複的模組"]
        case .nowInUseReplaced: return ["now in use for {0}, replaced {1}", "이제 {0}에 사용 중, {1} 대체됨", "{0} で使用中、{1} から切り替え", "现已用于 {0}，替换了 {1}", "現已用於 {0}，取代了 {1}"]
        // MARK: Duplicates and import history (Import page)
        case .activateImported: return ["Activate Imported Mods", "가져온 모드 켜기", "読み込んだMODをオンにする", "开启导入的模组", "開啟匯入的模組"]
        case .skipDuplicates: return ["Skip Importing Duplicate Mods", "중복 모드 가져오지 않기", "重複するMODを読み込まない", "不导入重复的模组", "不匯入重複的模組"]
        case .checkDuplicates: return ["Check for Duplicates", "중복 확인", "重複をチェック", "检查重复项", "檢查重複項目"]
        case .checkingDuplicates: return ["Checking…", "확인 중…", "チェック中…", "正在检查…", "正在檢查…"]
        case .checkingDuplicatesProgress: return ["Checking… {0} of {1} mods", "확인 중… 모드 {1}개 중 {0}개", "チェック中… {1} 件中 {0} 件", "正在检查… {0}/{1} 个模组", "正在檢查… {0}/{1} 個模組"]
        case .noDuplicates: return ["No duplicates", "중복 없음", "重複はありません", "没有重复项", "沒有重複項目"]
        case .duplicateSetHeader: return ["Identical · {0}", "동일 · {0}", "同一 · {0}", "完全相同 · {0}", "完全相同 · {0}"]
        case .duplicateRowDetail: return ["mods/{0} · {1} · {2}", "mods/{0} · {1} · {2}", "mods/{0} · {1} · {2}", "mods/{0} · {1} · {2}", "mods/{0} · {1} · {2}"]
        case .duplicateDeleteMessage: return ["The folder mods/{0} is removed. The identical copy at mods/{1} stays. This cannot be undone.", "mods/{0} 폴더가 삭제되고, mods/{1}의 동일한 사본은 남습니다. 되돌릴 수 없습니다.", "フォルダ mods/{0} が削除され、mods/{1} の同一コピーは残ります。元に戻せません。", "将删除文件夹 mods/{0}，mods/{1} 中的相同副本会保留。此操作无法撤销。", "將刪除資料夾 mods/{0}，mods/{1} 中的相同副本會保留。此操作無法復原。"]
        case .duplicatesFooter: return ["Each set holds mod folders with exactly the same files. Deleting the copy in use switches to the one that stays.", "각 묶음에는 파일이 완전히 같은 모드 폴더가 들어 있습니다. 사용 중인 사본을 삭제하면 남는 사본으로 전환됩니다.", "各セットには、ファイルがまったく同じMODフォルダが入っています。使用中のコピーを削除すると、残るほうに切り替わります。", "每组都是文件完全相同的模组文件夹。删除正在使用的副本时，会改用保留的那个。", "每組都是檔案完全相同的模組資料夾。刪除正在使用的副本時，會改用保留的那個。"]
        case .importHistory: return ["Import History", "가져오기 기록", "読み込み履歴", "导入记录", "匯入記錄"]
        case .importHistoryRowAX: return ["{0}, {1}, {2}, {3}", "{0}, {1}, {2}, {3}", "{0}、{1}、{2}、{3}", "{0}，{1}，{2}，{3}", "{0}，{1}，{2}，{3}"]
        case .today: return ["Today", "오늘", "今日", "今天", "今天"]
        case .yesterday: return ["Yesterday", "어제", "昨日", "昨天", "昨天"]
        case .sourcePicker: return ["Import page", "가져오기 화면", "読み込み画面", "导入页面", "匯入頁面"]
        case .sourceShare: return ["Share sheet", "공유 시트", "共有シート", "共享表单", "分享表單"]
        case .sourceSweep: return ["Mods folder", "mods 폴더", "mods フォルダ", "mods 文件夹", "mods 資料夾"]
        case .noImportsTitle: return ["No Imports Yet", "아직 가져온 항목 없음", "まだ読み込んでいません", "尚无导入记录", "尚無匯入記錄"]
        case .noImportsMessage: return ["Mods you import (from this page, the share sheet or archives put into the mods folder) are listed here, newest first.", "이 화면, 공유 시트, mods 폴더에 넣은 압축 파일로 가져온 모드가 최신순으로 여기에 표시됩니다.", "この画面、共有シート、mods フォルダに置いたアーカイブから読み込んだMODが、新しい順にここに表示されます。", "通过此页面、共享表单或放进 mods 文件夹的压缩包导入的模组会按时间倒序显示在这里。", "透過此頁面、分享表單或放進 mods 資料夾的壓縮檔匯入的模組會依時間倒序顯示在這裡。"]
        case .duplicateMods: return ["Duplicate Mods", "중복 모드", "重複MOD", "重复模组", "重複模組"]
        case .duplicateSetCount: return ["{0} set|{0} sets", "{0}묶음", "{0} セット", "{0} 组", "{0} 組"]
        case .duplicatesEmptyFooter: return ["No two installed mods have exactly the same files. Mods whose hash is still being computed are compared once it is done.", "파일이 완전히 같은 설치된 모드가 없습니다. 아직 해시를 계산 중인 모드는 계산이 끝나면 비교됩니다.", "ファイルがまったく同じインストール済みMODはありません。ハッシュを計算中のMODは、計算が終わってから比較されます。", "没有文件完全相同的已安装模组。仍在计算哈希的模组会在计算完成后再比较。", "沒有檔案完全相同的已安裝模組。仍在計算雜湊的模組會在計算完成後再比較。"]
        case .importProgress: return ["Imported {0} of {1}", "{1}개 중 {0}개 가져옴", "{1} 件中 {0} 件を読み込み済み", "已导入 {0}/{1}", "已匯入 {0}/{1}"]
        case .sumImported: return ["{0} imported", "{0}개 가져옴", "{0} 件読み込み", "已导入 {0} 项", "已匯入 {0} 項"]
        case .sumDuplicates: return ["{0} duplicate|{0} duplicates", "중복 {0}개", "重複 {0} 件", "重复 {0} 项", "重複 {0} 項"]
        case .sumFailed: return ["{0} failed", "{0}개 실패", "{0} 件失敗", "{0} 项失败", "{0} 項失敗"]
        // MARK: Mods folder (automatic unpacking, "Unable to Load")
        case .archiveNotDeleted: return ["Imported, but the archive could not be deleted: {0}", "가져왔지만 압축 파일을 삭제할 수 없습니다: {0}", "読み込みましたが、アーカイブを削除できませんでした：{0}", "已导入，但无法删除压缩包：{0}", "已匯入，但無法刪除壓縮檔：{0}"]
        case .toastArchivesUnpacked: return ["{0} archive unpacked|{0} archives unpacked", "압축 파일 {0}개 풀림", "アーカイブ {0} 件を展開", "已解压 {0} 个压缩包", "已解壓縮 {0} 個壓縮檔"]
        case .toastArchivesFailed: return ["{0} archive could not be imported: {1}|{0} archives could not be imported: {1}", "압축 파일 {0}개를 가져오지 못함: {1}", "アーカイブ {0} 件を読み込めませんでした：{1}", "{0} 个压缩包无法导入：{1}", "{0} 個壓縮檔無法匯入：{1}"]
        case .toastJoin: return [", ", ", ", "、", "，", "，"]
        case .unusableHeader: return ["Unable to Load", "불러올 수 없음", "読み込めない項目", "无法加载", "無法載入"]
        case .unusableFooter: return ["The loader can't use these items in the mods folder. Delete them here, or fix them with the Files app or Finder and pull down to rescan.", "로더가 mods 폴더의 이 항목들을 사용할 수 없습니다. 여기서 삭제하거나 파일 앱 또는 Finder로 고친 뒤 아래로 당겨 다시 검색하세요.", "ローダーは mods フォルダのこれらの項目を使えません。ここで削除するか、「ファイル」アプリや Finder で直してから下に引いて再スキャンしてください。", "加载器无法使用 mods 文件夹中的这些项目。可在此删除，或用“文件”App 或访达修正后下拉重新扫描。", "載入器無法使用 mods 資料夾中的這些項目。可在此刪除，或用「檔案」App 或 Finder 修正後下拉重新掃描。"]
        case .unusableNoModfile: return ["No .modfile inside: not a mod, or packed with a different folder layout.", "안에 .modfile이 없습니다. 모드가 아니거나 폴더 구조가 다르게 묶여 있습니다.", "中に .modfile がありません。MODではないか、フォルダ構成が違います。", "里面没有 .modfile：不是模组，或打包的文件夹结构不同。", "裡面沒有 .modfile：不是模組，或打包的資料夾結構不同。"]
        case .unusableEmptyFolder: return ["Empty folder.", "빈 폴더입니다.", "空のフォルダです。", "空文件夹。", "空資料夾。"]
        case .unusableSeveralModfiles: return ["“{0}” holds several .modfiles. Each mod needs a folder of its own.", "“{0}”에 .modfile이 여러 개 있습니다. 모드마다 별도의 폴더가 필요합니다.", "「{0}」に .modfile が複数あります。MODごとに別のフォルダが必要です。", "“{0}”中有多个 .modfile。每个模组需要单独的文件夹。", "「{0}」中有多個 .modfile。每個模組需要單獨的資料夾。"]
        case .unusablePathTooLong: return ["The path of “{0}” is too long for the loader. Shorten the names of its folders, or move it up.", "“{0}”의 경로가 로더가 읽기에 너무 깁니다. 폴더 이름을 줄이거나 위쪽 폴더로 옮기세요.", "「{0}」のパスが長すぎてローダーが読めません。フォルダ名を短くするか、上の階層に移動してください。", "“{0}”的路径太长，加载器无法读取。请缩短文件夹名称，或把它移到上层。", "「{0}」的路徑太長，載入器無法讀取。請縮短資料夾名稱，或把它移到上層。"]
        case .unusableNestedArchive: return ["No .modfile inside, only an archive (“{0}”). Extract it, or move a .zip, .7z or .rar directly into the mods folder.", "안에 .modfile은 없고 압축 파일(“{0}”)만 있습니다. 압축을 풀거나 .zip·.7z·.rar 파일을 mods 폴더로 바로 옮기세요.", "中に .modfile はなく、アーカイブ（「{0}」）だけがあります。展開するか、.zip・.7z・.rar を mods フォルダの直下に移動してください。", "里面没有 .modfile，只有压缩包（“{0}”）。请解压，或把 .zip、.7z、.rar 直接移到 mods 文件夹中。", "裡面沒有 .modfile，只有壓縮檔（「{0}」）。請解壓縮，或把 .zip、.7z、.rar 直接移到 mods 資料夾中。"]
        case .unusableRootModfile: return ["A .modfile directly in the mods folder is ignored. Put it into a folder together with its files.", "mods 폴더에 바로 있는 .modfile은 무시됩니다. 관련 파일과 함께 폴더에 넣으세요.", "mods フォルダ直下の .modfile は無視されます。関連ファイルと一緒にフォルダに入れてください。", "直接位于 mods 文件夹中的 .modfile 会被忽略。请把它和相关文件一起放进一个文件夹。", "直接位於 mods 資料夾中的 .modfile 會被忽略。請把它和相關檔案一起放進一個資料夾。"]
        case .unusableUnsupportedArchive: return [".{0} archives can't be unpacked here. Extract it first.", ".{0} 압축 파일은 여기서 풀 수 없습니다. 먼저 압축을 푸세요.", ".{0} アーカイブはここでは展開できません。先に展開してください。", "这里无法解压 .{0} 压缩包。请先解压。", "這裡無法解壓縮 .{0} 壓縮檔。請先解壓縮。"]
        case .unusableStrayFile: return ["Not a mod: files directly in the mods folder are ignored.", "모드가 아닙니다. mods 폴더에 바로 있는 파일은 무시됩니다.", "MODではありません。mods フォルダ直下のファイルは無視されます。", "不是模组：直接位于 mods 文件夹中的文件会被忽略。", "不是模組：直接位於 mods 資料夾中的檔案會被忽略。"]
        case .unusableDeleteFolderMessage: return ["The folder mods/{0} and everything in it is removed. This cannot be undone.", "mods/{0} 폴더와 그 안의 모든 항목이 삭제됩니다. 되돌릴 수 없습니다.", "フォルダ mods/{0} とその中身がすべて削除されます。元に戻せません。", "将删除文件夹 mods/{0} 及其中的所有内容。此操作无法撤销。", "將刪除資料夾 mods/{0} 及其中的所有內容。此操作無法復原。"]
        case .unusableDeleteFileMessage: return ["The file mods/{0} is removed. This cannot be undone.", "mods/{0} 파일이 삭제됩니다. 되돌릴 수 없습니다.", "ファイル mods/{0} が削除されます。元に戻せません。", "将删除文件 mods/{0}。此操作无法撤销。", "將刪除檔案 mods/{0}。此操作無法復原。"]
        case .deleteNamed: return ["Delete {0}", "{0} 삭제", "{0} を削除", "删除 {0}", "刪除 {0}"]
        // MARK: File checks
        case .issueFolderMissing: return ["Folder is missing", "폴더가 없습니다", "フォルダがありません", "文件夹不存在", "資料夾不存在"]
        // MARK: Logs page
        case .filterLogLines: return ["Filter log lines", "로그 줄 필터", "ログの行を絞り込む", "筛选日志行", "篩選日誌行"]
        case .logEmpty: return ["The log is empty.\nNothing has been written to bd2modloader.log yet.", "로그가 비어 있습니다.\n아직 bd2modloader.log에 기록된 내용이 없습니다.", "ログは空です。\nbd2modloader.log にはまだ何も書き込まれていません。", "日志为空。\nbd2modloader.log 中尚无内容。", "日誌為空。\nbd2modloader.log 中尚無內容。"]
        case .noLogLine: return ["No log line contains “{0}”.", "“{0}”이(가) 포함된 로그 줄이 없습니다.", "「{0}」を含むログの行はありません。", "没有包含“{0}”的日志行。", "沒有包含「{0}」的日誌行。"]
        case .logWarningsErrors: return ["Warnings & Errors", "경고 및 오류", "警告とエラー", "警告和错误", "警告與錯誤"]
        case .noProblemLines: return ["No warnings or errors in the log.", "로그에 경고나 오류가 없습니다.", "ログに警告やエラーはありません。", "日志中没有警告或错误。", "日誌中沒有警告或錯誤。"]
        case .logSessionStarted: return ["Session started {0}", "세션 시작 {0}", "セッション開始 {0}", "会话开始 {0}", "工作階段開始 {0}"]
        case .logLevelWarning: return ["Warning", "경고", "警告", "警告", "警告"]
        case .logLevelError: return ["Error", "오류", "エラー", "错误", "錯誤"]
        case .logArea: return ["Area", "영역", "エリア", "区域", "區域"]
        case .logAllAreas: return ["All Areas", "모든 영역", "すべてのエリア", "所有区域", "所有區域"]
        case .noAreaLines: return ["No {0} lines match.", "일치하는 {0} 줄이 없습니다.", "一致する {0} の行はありません。", "没有匹配的 {0} 行。", "沒有符合的 {0} 行。"]
        // MARK: Toasts
        case .toastRescanned: return ["Rescanned — {0} mod active|Rescanned — {0} mods active", "다시 검색함 — 모드 {0}개 사용 중", "再スキャンしました — {0} 件のMODが有効", "已重新扫描 — {0} 个模组生效", "已重新掃描 — {0} 個模組生效"]
        case .toastCouldNotUpdate: return ["Could not update “{0}”", "“{0}”을(를) 업데이트하지 못했습니다", "「{0}」を更新できませんでした", "无法更新“{0}”", "無法更新「{0}」"]
        case .toastUsing: return ["Using {0} for {1}", "{1}에 {0} 사용", "{1} に {0} を使用", "{1} 改用 {0}", "{1} 改用 {0}"]
        case .toastDisabled: return ["Turned off {0}", "{0} 끔", "{0} をオフにしました", "已关闭 {0}", "已關閉 {0}"]
        case .toastNotInstalled: return ["“{0}” is no longer installed", "“{0}”은(는) 더 이상 설치되어 있지 않습니다", "「{0}」はもうインストールされていません", "“{0}”已不存在", "「{0}」已不存在"]
        case .toastCouldNotSave: return ["Could not save the manager's state (manager.db)", "관리자 데이터(manager.db)를 저장하지 못했습니다", "マネージャーのデータ（manager.db）を保存できませんでした", "无法保存管理器数据（manager.db）", "無法儲存管理器資料（manager.db）"]
        case .toastAlreadyInUse: return ["{0} is already the version in use", "{0}은(는) 이미 사용 중인 버전입니다", "{0} はすでに使用中のバージョンです", "{0} 已是正在使用的版本", "{0} 已是正在使用的版本"]
        case .toastTargetOff: return ["{0} is off", "{0} 끔", "{0} をオフにしました", "{0} 已关闭", "{0} 已關閉"]
        case .toastEnabledN: return ["Turned on {0} mod|Turned on {0} mods", "모드 {0}개를 켰습니다", "{0} 件のMODをオンにしました", "已开启 {0} 个模组", "已開啟 {0} 個模組"]
        case .toastDisabledN: return ["Turned off {0} mod|Turned off {0} mods", "모드 {0}개를 껐습니다", "{0} 件のMODをオフにしました", "已关闭 {0} 个模组", "已關閉 {0} 個模組"]
        case .toastPaused: return ["Mods paused", "모드를 일시 정지했습니다", "MODを一時停止しました", "已暂停模组", "已暫停模組"]
        case .toastPausedRestored: return ["Mods paused — {0} asset restored|Mods paused — {0} assets restored", "모드를 일시 정지했습니다 — 에셋 {0}개 복원", "MODを一時停止しました — {0} 件のアセットを復元", "已暂停模组 — 已恢复 {0} 个资源", "已暫停模組 — 已恢復 {0} 個資源"]
        case .toastResumed: return ["Mods resumed", "모드를 재개했습니다", "MODを再開しました", "已恢复模组", "已恢復模組"]
        case .toastOutsideMods: return ["Refusing to touch a folder outside the mods folder: {0}", "mods 폴더 밖의 폴더는 건드리지 않습니다: {0}", "mods フォルダの外のフォルダは操作しません：{0}", "拒绝操作 mods 文件夹之外的文件夹：{0}", "拒絕操作 mods 資料夾之外的資料夾：{0}"]
        case .toastDeleted: return ["Deleted {0}", "{0} 삭제함", "{0} を削除しました", "已删除 {0}", "已刪除 {0}"]
        case .toastCachePruned: return ["Freed {0}", "{0} 확보함", "{0} を解放しました", "已释放 {0}", "已釋放 {0}"]
        case .toastCacheNothing: return ["No cache to clear", "지울 캐시가 없습니다", "消去するキャッシュはありません", "没有可清理的缓存", "沒有可清理的快取"]
        case .toastCachePruneFailed: return ["Could not clear the cache", "캐시를 지우지 못했습니다", "キャッシュを消去できませんでした", "无法清理缓存", "無法清理快取"]
        case .toastDeleteFailed: return ["Delete failed: {0}", "삭제 실패: {0}", "削除に失敗しました：{0}", "删除失败：{0}", "刪除失敗：{0}"]
        case .toastBadName: return ["Choose a name without “/”, “:” or a leading dot", "“/”, “:” 또는 맨 앞 점이 없는 이름을 사용하세요", "「/」「:」や先頭のドットを含まない名前にしてください", "名称不能包含“/”“:”，也不能以点开头", "名稱不能包含「/」「:」，也不能以點開頭"]
        case .toastNameExists: return ["A folder named “{0}” already exists", "“{0}” 폴더가 이미 있습니다", "「{0}」という名前のフォルダがすでにあります", "已存在名为“{0}”的文件夹", "已存在名為「{0}」的資料夾"]
        case .toastRenameFailed: return ["Rename failed: {0}", "이름 변경 실패: {0}", "名前の変更に失敗しました：{0}", "重命名失败：{0}", "重新命名失敗：{0}"]
        case .toastRenamedButOn: return ["Renamed to {0}, but it is on now", "{0}(으)로 이름을 바꿨지만 지금은 켜져 있습니다", "{0} に名前を変更しましたが、現在オンになっています", "已重命名为 {0}，但现在处于开启状态", "已重新命名為 {0}，但目前為開啟狀態"]
        case .toastRenamed: return ["Renamed to {0}", "{0}(으)로 이름을 바꿨습니다", "{0} に名前を変更しました", "已重命名为 {0}", "已重新命名為 {0}"]
        case .toastImported: return ["Imported {0} item|Imported {0} items", "{0}개 항목을 가져왔습니다", "{0} 件を読み込みました", "已导入 {0} 项", "已匯入 {0} 項"]
        case .toastNotEnabledSuffix: return [", {0} could not be turned on", ", {0}개는 켜지 못했습니다", "、{0} 件はオンにできませんでした", "，{0} 项未能开启", "，{0} 項未能開啟"]
        case .toastImportedPartly: return ["Imported {0} of {1}{2} — see the results", "{1}개 중 {0}개를 가져왔습니다{2} — 결과를 확인하세요", "{1} 件中 {0} 件を読み込みました{2} — 結果を確認してください", "已导入 {0}/{1} 项{2} — 请查看结果", "已匯入 {0}/{1} 項{2} — 請查看結果"]
        case .toastCopied: return ["Copied", "복사됨", "コピーしました", "已复制", "已複製"]
        case .toastCouldNotOpen: return ["Could not open {0}", "{0}을(를) 열 수 없습니다", "{0} を開けませんでした", "无法打开 {0}", "無法開啟 {0}"]
        case .toastFilesUnavailable: return ["Could not open the Files app. The folder is at {0}", "파일 앱을 열 수 없습니다. 폴더 위치: {0}", "「ファイル」アプリを開けませんでした。フォルダの場所: {0}", "无法打开“文件”App。文件夹位置：{0}", "無法開啟「檔案」App。資料夾位置：{0}"]
        case .toastModsAdded: return ["{0} new mod: {1}|{0} new mods: {1}", "새 모드 {0}개: {1}", "新しいMOD {0} 件：{1}", "新增 {0} 个模组：{1}", "新增 {0} 個模組：{1}"]
        case .toastModsRemoved: return ["{0} mod removed: {1}|{0} mods removed: {1}", "모드 {0}개 제거됨: {1}", "MOD {0} 件が削除されました：{1}", "移除了 {0} 个模组：{1}", "移除了 {0} 個模組：{1}"]
        case .toastModsChanged: return ["Mods: {0} added, {1} removed", "모드: {0}개 추가, {1}개 제거", "MOD：{0} 件追加、{1} 件削除", "模组：新增 {0} 个，移除 {1} 个", "模組：新增 {0} 個，移除 {1} 個"]
        case .toastModsMoved: return ["{0} mod moved|{0} mods moved", "모드 {0}개 이동됨", "MOD {0} 件を移動しました", "移动了 {0} 个模组", "移動了 {0} 個模組"]
        case .listSeparator: return [", ", ", ", "、", "、", "、"]
        case .moreCount: return [" +{0} more", " 외 {0}개", " ほか {0} 件", "（另有 {0} 个）", "（另有 {0} 個）"]
        // MARK: Panel, overlay and previews
        case .targetsWithErrors: return ["{0} target with errors|{0} targets with errors", "오류가 있는 대상 {0}개", "エラーのある対象 {0} 件", "{0} 个目标有错误", "{0} 個目標有錯誤"]
        case .firstRunHintMac: return ["Mod manager — click here or press {0}", "모드 관리자 — 여기를 클릭하거나 {0} 키를 누르세요", "MODマネージャー — ここをクリックするか {0} を押します", "模组管理器 — 点按这里或按 {0}", "模組管理器 — 點按這裡或按 {0}"]
        case .firstRunHintTouch: return ["Mod manager — tap here or use a {0}", "모드 관리자 — 여기를 탭하거나 '{0}' 제스처를 사용하세요", "MODマネージャー — ここをタップするか「{0}」で開きます", "模组管理器 — 轻点这里或使用“{0}”手势", "模組管理器 — 點一下這裡或使用「{0}」手勢"]
        case .fitToWindow: return ["Fit to Window", "창에 맞추기", "ウインドウに合わせる", "适合窗口", "符合視窗大小"]
        case .imageUndecodable: return ["This image could not be decoded.", "이 이미지를 디코딩할 수 없습니다.", "この画像はデコードできませんでした。", "无法解码此图片。", "無法解碼此圖片。"]
        case .itemCount: return ["{0} item|{0} items", "항목 {0}개", "{0} 項目", "{0} 项", "{0} 項"]
        case .openImageAX: return ["{0}, {1}, open image", "{0}, {1}, 이미지 열기", "{0}、{1}、画像を開く", "{0}，{1}，打开图片", "{0}，{1}，開啟圖片"]
        case .emptyFolder: return ["Empty Folder", "빈 폴더", "空のフォルダ", "空文件夹", "空資料夾"]
        // MARK: User agreement
        case .userAgreement: return ["User Agreement", "이용 약관", "利用規約", "用户协议", "使用者協議"]
        case .agreementText: return ["iBD2ModManager is provided \"as is\", without warranty of any kind. You use it, and the mods you load with it, entirely at your own risk.\n\nThe author accepts no liability for anything that results from using it: a suspended or banned game account, lost or corrupted game data or purchases, crashes, or any other loss or damage.\n\nBrown Dust 2 is a product of Neowiz. This project is not affiliated with Neowiz, and modding the game may be against its terms of service.\n\nBy choosing \"I Agree\" you accept these terms. If you decline, the game closes.",
                                     "iBD2ModManager는 어떠한 종류의 보증도 없이 “있는 그대로” 제공됩니다. 이 프로그램과 이 프로그램으로 불러오는 모드의 사용에 따른 위험은 전적으로 사용자 본인에게 있습니다.\n\n제작자는 이 프로그램의 사용으로 인해 발생하는 어떠한 결과에 대해서도 책임지지 않습니다. 게임 계정의 이용 정지나 영구 정지, 게임 데이터나 구매 내역의 손실 또는 손상, 크래시, 그 밖의 모든 손실이나 피해가 이에 해당합니다.\n\n브라운더스트2는 네오위즈의 제품입니다. 이 프로젝트는 네오위즈와 아무런 관련이 없으며, 게임을 모딩하는 것은 게임의 서비스 약관에 위배될 수 있습니다.\n\n“동의합니다”를 선택하면 이 약관에 동의하게 됩니다. 거절하면 게임이 종료됩니다.",
                                     "iBD2ModManager は「現状のまま」提供され、いかなる種類の保証もありません。本ツールおよび本ツールで読み込むMODは、すべてご自身の責任でご利用ください。\n\n作者は、本ツールの使用によって生じたいかなる結果についても責任を負いません。ゲームアカウントの停止やBAN、ゲームデータや購入内容の消失・破損、クラッシュ、その他あらゆる損失や損害がこれに含まれます。\n\nブラウンダスト2は NEOWIZ の製品です。本プロジェクトは NEOWIZ とは一切関係がなく、ゲームにMODを導入することは同ゲームのサービス規約に違反する場合があります。\n\n「同意する」を選ぶと、これらの条件に同意したことになります。同意しない場合、ゲームは終了します。",
                                     "iBD2ModManager 按“原样”提供，不附带任何形式的保证。使用本工具以及通过它加载的模组，风险完全由你自行承担。\n\n对于使用本工具所导致的任何后果，作者概不负责：游戏账号被暂停或封禁、游戏数据或购买内容丢失或损坏、崩溃，或任何其他损失或损害。\n\n《棕色尘埃2》是 Neowiz 的产品。本项目与 Neowiz 没有任何关联，对游戏进行模组修改可能违反其服务条款。\n\n选择“我同意”即表示你接受这些条款。如果拒绝，游戏将会关闭。",
                                     "iBD2ModManager 依「現狀」提供，不附帶任何形式的保證。使用本工具以及透過它載入的模組，風險完全由你自行承擔。\n\n對於使用本工具所導致的任何後果，作者概不負責：遊戲帳號遭停權或封鎖、遊戲資料或購買內容遺失或損毀、閃退，或任何其他損失或損害。\n\n《棕色塵埃2》是 Neowiz 的產品。本專案與 Neowiz 沒有任何關聯，對遊戲進行模組修改可能違反其服務條款。\n\n選擇「我同意」即表示你接受這些條款。如果拒絕，遊戲將會關閉。"]
        case .iAgree: return ["I Agree", "동의합니다", "同意する", "我同意", "我同意"]
        case .decline: return ["Decline", "거절", "同意しない", "拒绝", "拒絕"]
        case .acceptedOn: return ["Accepted on {0}", "{0}에 동의함", "{0} に同意しました", "已于 {0} 同意", "已於 {0} 同意"]
        case .toastAgreementNotSaved: return ["Could not save your acceptance — please try again", "동의 내용을 저장하지 못했습니다 — 다시 시도해 주세요", "同意を保存できませんでした — もう一度お試しください", "无法保存你的同意 — 请重试", "無法儲存你的同意 — 請再試一次"]
        // MARK: Update
        case .updateAvailable: return ["Update Available", "업데이트 가능", "アップデートがあります", "有可用更新", "有可用的更新"]
        case .getTheUpdate: return ["Get the Update", "업데이트 받기", "アップデートを入手", "获取更新", "取得更新"]
        case .updateFootnote: return ["Patch your IPA again on that page and reinstall it. Your mods and settings stay.",
                                      "그 페이지에서 IPA를 다시 패치한 뒤 다시 설치하세요. 모드와 설정은 그대로 유지됩니다.",
                                      "そのページでIPAにもう一度パッチを当て、インストールし直してください。MODと設定はそのまま残ります。",
                                      "在该页面重新修补 IPA，然后重新安装。你的模组和设置都会保留。",
                                      "在該頁面重新修補 IPA，然後重新安裝。你的模組和設定都會保留。"]
        case .updateFootnoteMac: return ["Download the new release and run python3 bd2inject.py install again. Your mods and settings stay.",
                                         "새 릴리스를 내려받아 python3 bd2inject.py install을 다시 실행하세요. 모드와 설정은 그대로 유지됩니다.",
                                         "新しいリリースをダウンロードして、python3 bd2inject.py install をもう一度実行してください。MODと設定はそのまま残ります。",
                                         "下载新版本，然后再次运行 python3 bd2inject.py install。你的模组和设置都会保留。",
                                         "下載新版本，然後再次執行 python3 bd2inject.py install。你的模組和設定都會保留。"]
        case .yourVersion: return ["Your version: {0}", "현재 버전: {0}", "現在のバージョン：{0}", "当前版本：{0}", "目前版本：{0}"]
        case .beta: return ["Beta", "베타", "ベータ", "测试版", "測試版"]
        case .toastUpToDate: return ["On latest version", "최신 버전입니다", "最新バージョンです", "已是最新版本", "已是最新版本"]
        case .toastNewVersion: return ["New version {0}", "새 버전 {0}", "新しいバージョン {0}", "新版本 {0}", "新版本 {0}"]
        case .toastUpdateCheckFailed: return ["Could not check for updates", "업데이트를 확인하지 못했습니다", "アップデートを確認できませんでした", "无法检查更新", "無法檢查更新"]
        }
    }
}
