// SettingsViewController.swift — the Settings tab, top to bottom (no pull-to-refresh: the Mods tab's rescans):
//   Mod Manager  one header over several sections, each caption right under the rows it is about: Version (the manager
//                and its loader are one dylib with one number; the core's loader version is added only if it ever
//                differs; its trailing button checks for updates now, UpdateCheck.checkNow, a spinner in its place
//                until the answer comes as a toast), Update Available while UpdateCheck knows a newer version (tap →
//                the patcher on iPhone or iPad, the release on Mac),
//                Language (Automatic
//                = the game's language once the core knows it; LanguageViewController), Mods Folder (Finder under
//                PlayCover, the Files app on iPhone / iPad), Status
//                (bd2ml_health headline + footprint; tap → Diagnostics with bd2ml_status_detail), Logs (the log page,
//                LogViewController) and Export Diagnostics
//                (a fresh memory census first, then the zip: DiagnosticsExport); Manage Mods Storage (the size of the mods
//                and their caches once read, StorageViewController); Pause Mods (kept across launches), Game Tweaks, then one
//                section per extension page that is not a tab of its own (ExtensionPages), without a caption.
//   Memory       one group, nothing to set (the memory limit and the cache budget are always automatic, API 21): the
//                timeline (MemoryTimeline.swift: the game's and the mods' memory stacked, the usable limit, the memory
//                events and the evictions over the last hour), then the footprint now, the headroom under the usable
//                limit (the memory limit minus the game's margin; on a Mac, which has no per-app limit, the device's
//                free + inactive memory instead), the peak, memory warnings, the increased-memory-limit entitlement, the
//                limit iOS sets, the memory limit (iPhone / iPad: "3.2 GiB of 4.0 GiB, lowered" in orange while memory
//                pressure has lowered it), the mod textures of the cache budget and the evictions. All from
//                bd2ml_health, refreshed with the panel's 2 s status refresh (`.memory`).
//   Overlay      floating button and its position, the keyboard shortcut (recorded on this page through a hidden first
//                responder, ShortcutRecorder) and the three-finger gesture (ToggleInput.swift); OverlayManager applies a
//                change at once.
//   About        Game Version, GitLab and GitHub repositories, Buy Me a Coffee (the project's page, in the
//                browser), User Agreement (AgreementViewController:
//                the text accepted at the first launch, OverlayWindow.swift, and when), acknowledgements.
// Every preference lives in manager.db (Prefs).
import UIKit

final class SettingsViewController: FormViewController {
    private let store = ModStore.shared
    /// Export Diagnostics is waiting for the census or building its zip (the row shows a spinner).
    private var exporting = false
    /// Keyboard Shortcut is waiting for a key chord (recorder is first responder); `recordHint` replaces the prompt
    /// after a chord without ⌘ ⌃ ⌥.
    private var recording = false
    private var recordHint: String?
    private let recorder = ShortcutRecorder()

    private var hideButton: Bool { Prefs.bool(UIPrefs.hideButton, default: false) }

    init() {
        super.init(style: .insetGrouped)
        title = L.tabSettings.s
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    override func viewDidLoad() {
        super.viewDidLoad()
        recorder.frame = .zero
        recorder.isAccessibilityElement = false
        recorder.onEvent = { [weak self] e in self?.recorded(e) }
        view.addSubview(recorder)
        store.observe(self) { [weak self] c in
            guard let self = self else { return }
            if c.contains(.panel), !self.store.panelVisible { self.stopRecording() }
            guard self.isOnScreen,
                  !c.intersection([.status, .mods, .extensions, .characters, .characterSync, .memory, .languageChoice, .update,
                                   .storage]).isEmpty
            else { return }
            self.reload()
        }
        reload()
    }

    override func viewWillAppear(_ animated: Bool) {
        super.viewWillAppear(animated)
        store.refresh()
        // Manage Mods Storage shows the total once the sizes were read: read them once, not on every visit
        if store.storage == nil && !store.storageScanning { store.refreshStorage() }
        reload()
    }

    override func viewWillDisappear(_ animated: Bool) {
        super.viewWillDisappear(animated)
        stopRecording()
    }

    private func push(_ vc: UIViewController) {
        navigationController?.pushViewController(vc, animated: true)
    }

    private func reload() {
        var sections = managerSections()
        sections += memorySections()
        sections.append(overlaySection())
        sections.append(aboutSection())
        setSections(sections)
    }

    // ---- Mod Manager ----

    /// The "Mod Manager" group: one header, then header-less sections so each caption sits right under its rows.
    private func managerSections() -> [FormSection] {
        let h = store.health
        let s = store.status
        // one dylib, one number (tools/release.sh refuses a release where they differ): the loader's only if it does
        var version = FormRow(id: "version", title: L.version.s, style: .value)
        let loader = s.loaderVersion
        version.value = loader.isEmpty || loader == "?" || loader == BD2UIInfo.version
            ? BD2UIInfo.version : L.versionWithLoader.f(BD2UIInfo.version, loader)
        version.symbol = "puzzlepiece.extension.fill"
        version.tile = .systemIndigo
        // check for updates now: a spinner in the button's place until the answer, which comes as a toast
        version.accessory = .symbolButton("arrow.triangle.2.circlepath", busy: UpdateCheck.shared.manualChecking) {
            UpdateCheck.shared.checkNow(from: "settings") { result in
                switch result {
                case .upToDate: ModStore.shared.show(L.toastUpToDate.s)
                case .newer(let v): ModStore.shared.show(L.toastNewVersion.f(v))
                case .failed: ModStore.shared.show(L.toastUpdateCheckFailed.s)
                }
            }
        }

        var update: FormRow?
        if let latest = UpdateCheck.shared.latest {
            var r = FormRow(id: "update", title: L.updateAvailable.s, style: .value)
            r.value = latest.version
            r.symbol = "arrow.down"
            r.tile = .systemBlue
            r.accessory = .external
            r.action = { UpdateCheck.shared.openUpdate(from: "settings") }
            update = r
        }


        var lang = FormRow(id: "lang", title: L.language.s, style: .value)
        lang.value = L10n.isAutomatic ? L.automaticValue.f(store.language.label) : store.language.label
        lang.symbol = "globe"
        lang.tile = .systemBlue
        lang.accessory = .disclosure
        lang.action = { [weak self] in self?.push(LanguageViewController()) }

        var status = FormRow(id: "status", title: L.status.s, style: .value)
        status.value = h.headline + (store.memory.footprintMB.map { " · " + L.mib.f("\($0)") } ?? "")
        status.valueColor = h.isHealthy ? nil : h.color
        status.symbol = h.symbol
        status.tile = h.color
        status.accessory = .disclosure
        status.action = { [weak self] in self?.push(DiagnosticsViewController()) }

        var logs = FormRow(id: "logs", title: L.logs.s)
        logs.symbol = "doc.text.magnifyingglass"
        logs.tile = .systemGray
        logs.accessory = .disclosure
        logs.action = { [weak self] in self?.push(LogViewController()) }

        // what the mods and their caches take, once the first scan of them finished (StorageViewController)
        var storage = FormRow(id: "storage", title: L.manageModsStorage.s, style: .value)
        storage.value = store.storage.map { ByteCountFormatter.string(fromByteCount: $0.modsBytes + $0.cacheBytes, countStyle: .file) }
        storage.symbol = "externaldrive.fill"
        storage.tile = .systemGray
        storage.accessory = .disclosure
        storage.action = { [weak self] in self?.push(StorageViewController()) }

        var pause = FormRow(id: "pause", title: L.pauseMods.s)
        pause.symbol = "pause.fill"
        pause.tile = .systemOrange
        pause.enabled = s.hooksInstalled
        pause.accessory = .toggle(store.paused) { on in
            if ModStore.shared.paused != on { ModStore.shared.setPaused(on) }
        }

        let count = ExtensionPages.gameTweaks.switchesOn
        var tweaks = FormRow(id: "tweaks", title: L.gameTweaks.s, style: .value)
        tweaks.value = count == 0 ? L.off.s : L.nOn.f("\(count)")
        tweaks.symbol = "slider.horizontal.3"
        tweaks.tile = .systemPink
        tweaks.accessory = .disclosure
        tweaks.action = { [weak self] in self?.push(ExtensionPages.gameTweaks.init()) }

        let extensions = ExtensionPages.pages.filter { !$0.isTab }.map { p -> FormSection in
            var r = FormRow(id: "ext." + p.key, title: p.title, style: p.value == nil ? .plain : .value)
            r.value = p.value
            r.symbol = p.systemImage
            r.tile = p.tint ?? .systemGray
            r.accessory = .disclosure
            r.action = { [weak self] in
                if let vc = ExtensionPages.make(p.key) { self?.push(vc) }
            }
            return FormSection(id: "ext." + p.key, rows: [r])
        }

        var export = FormRow(id: "export", title: L.exportDiagnostics.s)
        export.symbol = "square.and.arrow.up"
        export.tile = .systemGray
        export.accessory = exporting ? .spinner : .none
        export.action = { [weak self] in self?.exportDiagnostics() }

        // the group is titled with the app's name, as written in every language
        var manager = FormSection(id: "manager", header: "iBD2ModManager", footer: L.exportDiagnosticsFooter.s,
                                  rows: [version] + (update.map { [$0] } ?? []) + [lang, modsFolderRow(), status, logs, export])
        manager.headerKeepsCase = true
        return [manager,
                FormSection(id: "storage", rows: [storage]),
                FormSection(id: "pause", rows: [pause]),
                FormSection(id: "tweaks", rows: [tweaks])] + extensions
    }

    /// Mods Folder: opens it in Finder under PlayCover and in the Files app on iPhone / iPad; the path is shown relative
    /// to the app's home ("~/Documents/mods": the container path is long) and copied in full. The base folder is the
    /// home's Documents folder (core 0.5.1), so its parent is the home the core uses.
    private func modsFolderRow() -> FormRow {
        let home = (Core.baseDir as NSString).deletingLastPathComponent
        let path = Core.modsDir
        var r = FormRow(id: "modsdir", title: L.modsFolder.s, style: .value)
        r.value = path.hasPrefix(home + "/") ? "~" + path.dropFirst(home.count) : path
        r.symbol = "folder.fill"
        r.tile = .systemBlue
        r.action = {
            if ModStore.isMac { ModStore.shared.revealInFinder(path) } else { ModStore.shared.openInFiles(path) }
        }
        r.menu = {
            UIMenu(title: "", children: [UIAction(title: L.copyPath.s, image: UIImage(systemName: "doc.on.doc")) { _ in
                ModStore.shared.copy(path)
            }])
        }
        return r
    }

    // ---- Memory ----

    /// The timeline and the facts under it, under the Memory header.
    private func memorySections() -> [FormSection] {
        let mem = store.memory
        func fact(_ id: String, _ title: String, _ value: String) -> FormRow {
            var r = FormRow(id: id, title: title, style: .value)
            r.value = value
            return r
        }
        func mib(_ v: Int) -> String { L.mib.f("\(v)") }
        var rows: [FormRow] = []
        if let fp = mem.footprintMB {
            let timeline = MemoryTimelineConfiguration(history: mem.history)
            var t = FormRow(id: "memtimeline", title: timeline.title)
            t.content = timeline
            t.contentSignature = timeline.hashValue
            t.accessibilityLabel = timeline.accessibilityText
            rows.append(t)
            rows.append(fact("memfp", L.memFootprint.s, mib(fp)))
            if let room = mem.usableHeadroomMB {   // iPhone / iPad: under the usable limit
                var r = fact("memroom", L.memHeadroom.s, mib(room))
                if room == 0 { r.valueColor = Palette.warn }
                rows.append(r)
            } else if let free = mem.deviceAvailableMB {   // a Mac: what the system can still give the game
                rows.append(fact("memfree", L.memFreeMemory.s, mib(free)))
            }
        } else {
            rows.append(fact("memfp", L.memFootprint.s, L.memNotReported.s))
        }
        rows.append(fact("mempeak", L.memPeak.s, mem.peakMB.map(mib) ?? L.unknown.s))
        rows.append(fact("memwarnings", L.memWarnings.s, "\(mem.warnings)"))
        rows.append(fact("mementitled", L.memLimitEntitled.s, mem.limitEntitled.map { $0 ? L.yes.s : L.no.s } ?? L.unknown.s))
        if let ios = mem.limitIOSMB { rows.append(fact("memios", L.memIOSLimit.s, Self.gib(ios))) }
        if let now = mem.limitMB, let ceiling = mem.limitCeilingMB {   // iPhone / iPad (PlayCover has no per-app limit)
            var limit = fact("memlimit", L.memoryLimit.s,
                             mem.limitLowered ? L.memLimitLoweredValue.f(Self.gib(now), Self.gib(ceiling)) : Self.gib(ceiling))
            if mem.limitLowered { limit.valueColor = Palette.warn }
            rows.append(limit)
        }
        rows.append(fact("memcache", L.memModTextures.s,
                         mem.budgetMB > 0 ? L.memOfBudget.f(mib(mem.modArtMB), mib(mem.budgetMB)) : mib(mem.modArtMB)))
        rows.append(fact("memevicted", L.memEvicted.s, "\(mem.evicted)"))
        // iPhone / iPad: what Headroom is measured under, and how the memory limit is set and adapts
        let footer: String? = mem.limitMB == nil ? nil : L.memoryLimitFooter.s
        return [FormSection(id: "memorynow", header: L.secMemory.s, footer: footer, rows: rows)]
    }

    /// "4.0 GiB".
    static func gib(_ mib: Int) -> String { L.gib.f(String(format: "%.1f", Double(mib) / 1024)) }

    /// Settings › Export Diagnostics: a fresh memory census first (bounded), then the zip off the main thread
    /// (DiagnosticsExport), then the share sheet.
    private func exportDiagnostics() {
        guard !exporting else { return }
        exporting = true
        reload()
        DiagnosticsExport.freshCensus { [weak self] _ in self?.buildExport() }
    }

    private func buildExport() {
        let snapshot = DiagnosticsExport.snapshot()
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            let result = Swift.Result { try DiagnosticsExport.build(snapshot) }
            DispatchQueue.main.async {
                MainActor.assumeIsolated {
                    guard let self = self else { return }
                    self.exporting = false
                    self.reload()
                    switch result {
                    case .success(let r):
                        Core.log(.ui, "diagnostics: exported '\(r.url.lastPathComponent)' (\(r.files.count) files, \((r.bytes + 1023) / 1024) KiB)")
                        let anchor = self.rowFrame("export")
                        OverlayManager.shared.presentShareSheet([r.url], sourceView: anchor == nil ? nil : self.tableView,
                                                                sourceRect: anchor ?? .zero)
                    case .failure(let e):
                        Core.log(.ui, "diagnostics: export failed: \(Core.describe(e))", level: .error)
                        Haptics.warning()
                        self.store.show(L.toastExportFailed.s)
                    }
                }
            }
        }
    }

    /// The frame of a visible row in the table view (the share sheet's popover anchor).
    private func rowFrame(_ id: String) -> CGRect? {
        guard let ip = tableView.indexPathsForVisibleRows?.first(where: { row(at: $0)?.id == id }) else { return nil }
        return tableView.rectForRow(at: ip)
    }

    // ---- Overlay ----

    private func overlaySection() -> FormSection {
        var show = FormRow(id: "button", title: L.showFloatingButton.s)
        show.symbol = "circle.circle"
        show.tile = .systemTeal
        show.accessory = .toggle(!hideButton) { [weak self] on in
            Prefs.set(UIPrefs.hideButton, bool: !on)
            Core.log(.ui, "settings: floating button \(on ? "shown" : "hidden")")
            OverlayManager.shared.setFloatingButtonHidden(!on)
            self?.reload()
        }
        var reset = FormRow(id: "resetpos", title: L.resetButtonPosition.s)
        reset.symbol = "arrow.down.left.circle"
        reset.tile = .systemTeal
        reset.action = { OverlayManager.shared.resetButtonPosition() }

        let shortcut = KeyShortcut.current
        var key = FormRow(id: "shortcut", title: L.keyboardShortcut.s, style: .value)
        key.symbol = "command"
        key.tile = .systemTeal
        if recording {
            key.value = recordHint ?? L.shortcutRecording.s
            key.valueColor = recordHint == nil ? .tintColor : Palette.warn
            key.accessory = .button(L.cancel.s, .systemBlue, label: L.cancel.s) { [weak self] in self?.stopRecording() }
            key.action = { [weak self] in self?.stopRecording() }
        } else {
            key.value = shortcut.display
            key.action = { [weak self] in self?.startRecording() }
            if shortcut != .standard {
                key.accessory = .button(L.reset.s, .systemBlue, label: L.resetShortcutAX.f(KeyShortcut.standard.display)) { [weak self] in
                    self?.apply(.standard)
                }
                key.menu = { [weak self] in
                    UIMenu(title: "", children: [UIAction(title: L.resetToDefault.s, image: UIImage(systemName: "arrow.counterclockwise")) { _ in
                        self?.apply(.standard)
                    }])
                }
            }
        }

        var gesture = FormRow(id: "gesture", title: L.gesture.s, style: .value)
        gesture.value = ToggleGesture.current.title
        gesture.symbol = "hand.point.up.left.fill"
        gesture.tile = .systemTeal
        gesture.accessory = .disclosure
        gesture.action = { [weak self] in self?.push(Self.gesturePage()) }
        let footer = hideButton ? L.overlayFooterHidden.f(shortcut.display, ToggleGesture.current.inSentence) : L.overlayFooter.s
        return FormSection(id: "overlay", header: L.secOverlay.s, footer: footer, rows: [show, reset, key, gesture])
    }

    /// Settings › Gesture (also the preview route `settings.gesture`).
    static func gesturePage() -> ChoiceViewController {
        ChoiceViewController(
            title: L.gesture.s, footer: L.gestureFooter.s,
            options: ToggleGesture.allCases.map { .init(id: $0.rawValue, title: $0.title, detail: $0 == .standard ? L.defaultChoice.s : nil) },
            current: { ToggleGesture.current.rawValue },
            pick: {
                ToggleGesture.current = ToggleGesture(rawValue: $0) ?? .standard
                OverlayManager.shared.toggleGestureChanged()
            })
    }

    /// Waits for the next key chord (ShortcutRecorder); the overlay's own key commands are off meanwhile.
    private func startRecording() {
        guard !recording else { return }
        recording = true
        recordHint = nil
        OverlayManager.shared.setShortcutRecording(true)
        if !recorder.becomeFirstResponder() {
            Core.log(.ui, "settings: the shortcut recorder could not take the keyboard focus", level: .warning)
        }
        reload()
    }

    private func stopRecording() {
        guard recording else { return }
        recording = false
        recordHint = nil
        recorder.resignFirstResponder()
        OverlayManager.shared.setShortcutRecording(false)
        if isViewLoaded { reload() }
    }

    private func recorded(_ e: ShortcutRecorder.Event) {
        guard recording else { return }
        switch e {
        case .cancelled:
            stopRecording()
        case .needsModifier:
            Haptics.warning()
            recordHint = L.shortcutNeedsModifier.s
            reload()
        case .recorded(let s):
            apply(s)
        }
    }

    /// Makes `s` the shortcut; the overlay's key commands and keyboard poll follow at once.
    private func apply(_ s: KeyShortcut) {
        KeyShortcut.current = s
        OverlayManager.shared.shortcutChanged()
        Haptics.tap()
        if recording { stopRecording() } else { reload() }
    }

    // ---- About ----

    private func aboutSection() -> FormSection {
        let s = store.status
        var game = FormRow(id: "gameversion", title: L.gameVersion.s, style: .value)
        game.value = s.gameVersion.isEmpty || s.gameVersion == "?" ? L.unknown.s : s.gameVersion
        game.symbol = "gamecontroller.fill"
        game.tile = .systemPurple
        let repositories = ProjectSite.allCases.map { site -> FormRow in
            var row = FormRow(id: "repo.\(site.rawValue)", title: site.rawValue, style: .subtitle)
            row.subtitle = L.officialRepository.s
            row.symbol = site == .gitlab ? Glyphs.gitlab : Glyphs.github
            row.tile = site == .gitlab ? Glyphs.gitlabTile : Glyphs.githubTile
            row.accessory = .external
            row.action = {
                Core.log(.ui, "settings: opening the repository on \(site.rawValue)")
                ModStore.shared.openWebPage(site.repositoryURL)
            }
            return row
        }
        var coffee = FormRow(id: "coffee", title: L.buyMeACoffee.s, style: .subtitle)
        coffee.subtitle = L.supportProject.s
        coffee.symbol = "cup.and.saucer.fill"
        coffee.tile = .systemOrange
        coffee.accessory = .external
        coffee.action = {
            Core.log(.ui, "settings: opening the Buy Me a Coffee page")
            ModStore.shared.openWebPage(SupportPrompt.pageURL)
        }
        var agreement = FormRow(id: "agreement", title: L.userAgreement.s)
        agreement.symbol = "doc.text"
        agreement.tile = .systemGray
        agreement.accessory = .disclosure
        agreement.action = { [weak self] in self?.push(AgreementViewController()) }
        var ack = FormRow(id: "ack", title: L.acknowledgements.s)
        ack.symbol = "heart.text.square"
        ack.tile = .systemPink
        ack.accessory = .disclosure
        ack.action = { [weak self] in self?.push(AcknowledgementsViewController()) }
        return FormSection(id: "about", header: L.secAbout.s, rows: [game] + repositories + [coffee, agreement, ack])
    }
}

/// Monospaced text page (Diagnostics, opened from Status), in the log's text size.
class TextPageViewController: UIViewController {
    let textView = UITextView()

    override func viewDidLoad() {
        super.viewDidLoad()
        view.backgroundColor = .systemBackground
        textView.isEditable = false
        textView.isSelectable = true
        textView.font = UIFont.logSized(.caption1) { .monospacedSystemFont(ofSize: $0, weight: .regular) }
        textView.adjustsFontForContentSizeCategory = true
        textView.textColor = .label
        textView.backgroundColor = .systemBackground
        textView.textContainerInset = UIEdgeInsets(top: 12, left: 12, bottom: 16, right: 12)
        textView.alwaysBounceVertical = true
        textView.frame = view.bounds
        textView.autoresizingMask = [.flexibleWidth, .flexibleHeight]
        view.addSubview(textView)
        navigationItem.largeTitleDisplayMode = .never
    }
}

/// bd2ml_status_detail: the core's multi-line diagnostics (English), with Refresh and Copy.
final class DiagnosticsViewController: TextPageViewController {
    override func viewDidLoad() {
        super.viewDidLoad()
        title = L.diagnostics.s
        textView.accessibilityLabel = L.diagnostics.s
        let refreshItem = UIBarButtonItem(image: UIImage(systemName: "arrow.clockwise"), style: .plain, target: self, action: #selector(refresh))
        refreshItem.accessibilityLabel = L.refresh.s
        let copyItem = UIBarButtonItem(image: UIImage(systemName: "doc.on.doc"), style: .plain, target: self, action: #selector(copyText))
        copyItem.accessibilityLabel = L.copy.s
        navigationItem.rightBarButtonItems = [copyItem, refreshItem]
        ModStore.shared.observe(self) { [weak self] c in
            if c.contains(.detail) { self?.show() }
        }
        refresh()
    }

    @objc private func refresh() {
        ModStore.shared.reloadStatusDetail()
        show()
    }

    private func show() {
        let t = ModStore.shared.statusDetail
        textView.text = t.isEmpty ? "…" : t
    }

    @objc private func copyText() { ModStore.shared.copy(ModStore.shared.statusDetail) }
}

final class AcknowledgementsViewController: FormViewController {
    init() {
        super.init(style: .insetGrouped)
        title = L.acknowledgements.s
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    override func viewDidLoad() {
        super.viewDidLoad()
        func credit(_ id: String, _ t: String, _ d: String) -> FormRow {
            var r = FormRow(id: id, title: t, style: .subtitle)
            r.subtitle = d
            r.titleFont = UIFont.preferredFont(forTextStyle: .headline)
            return r
        }
        setSections([
            FormSection(id: "credits", rows: [
                credit("bdx", "BrownDustX", L.creditBrownDustX.s),
                credit("spine", "Spine Runtimes", L.creditSpine.s),
            ]),
        ])
    }
}

/// The user agreement's text and the manager's record of when it was accepted (`ui.agreement_at`; the core keeps the
/// accepted version itself, bd2ml_agreement_accept).
@MainActor
enum Agreement {
    /// The paragraphs of L.agreementText (separated by blank lines).
    static var paragraphs: [String] { L.agreementText.s.components(separatedBy: "\n\n") }

    /// Keeps the moment of the acceptance (ISO 8601, UTC).
    static func recordAcceptance(at date: Date = Date()) {
        Prefs.set(UIPrefs.agreementAt, ISO8601DateFormatter().string(from: date))
    }

    /// "Accepted on November 6, 2026 at 9:41 AM" in the manager's language; nil while the agreement waits for an answer
    /// or the date is unknown.
    static var acceptedLine: String? {
        guard !Core.agreementPending, let s = Prefs.string(UIPrefs.agreementAt),
              let date = ISO8601DateFormatter().date(from: s) else { return nil }
        let f = DateFormatter()
        f.locale = L10n.locale
        f.dateStyle = .long
        f.timeStyle = .short
        return L.acceptedOn.f(f.string(from: date))
    }
}

/// The user agreement for reading: its paragraphs in a scroll view at the readable width (Dynamic Type), and "Accepted
/// on …" underneath when given. One view, two hosts: Settings › About › User Agreement (AgreementViewController) and the
/// first-launch sheet (AgreementSheetController, OverlayWindow.swift).
final class AgreementView: UIView {
    let scrollView = UIScrollView()
    private let stack = UIStackView()

    init(accepted: String?) {
        super.init(frame: .zero)
        backgroundColor = .systemBackground
        // the hosts' root views keep the system margins; as a subview (the sheet) it would get 8 pt
        directionalLayoutMargins = NSDirectionalEdgeInsets(top: 0, leading: 20, bottom: 0, trailing: 20)
        scrollView.alwaysBounceVertical = true
        scrollView.translatesAutoresizingMaskIntoConstraints = false
        addSubview(scrollView)
        stack.axis = .vertical
        stack.spacing = 14
        stack.translatesAutoresizingMaskIntoConstraints = false
        scrollView.addSubview(stack)
        for p in Agreement.paragraphs { stack.addArrangedSubview(Self.label(p, style: .body, color: .label)) }
        if let a = accepted, let last = stack.arrangedSubviews.last {
            stack.setCustomSpacing(24, after: last)
            stack.addArrangedSubview(Self.label(a, style: .footnote, color: .secondaryLabel))
        }
        let content = scrollView.contentLayoutGuide
        NSLayoutConstraint.activate([
            scrollView.topAnchor.constraint(equalTo: topAnchor),
            scrollView.bottomAnchor.constraint(equalTo: bottomAnchor),
            scrollView.leadingAnchor.constraint(equalTo: leadingAnchor),
            scrollView.trailingAnchor.constraint(equalTo: trailingAnchor),
            content.widthAnchor.constraint(equalTo: scrollView.frameLayoutGuide.widthAnchor),
            stack.topAnchor.constraint(equalTo: content.topAnchor, constant: 20),
            stack.bottomAnchor.constraint(equalTo: content.bottomAnchor, constant: -24),
            stack.leadingAnchor.constraint(equalTo: readableContentGuide.leadingAnchor),
            stack.trailingAnchor.constraint(equalTo: readableContentGuide.trailingAnchor),
        ])
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    private static func label(_ text: String, style: UIFont.TextStyle, color: UIColor) -> UILabel {
        let l = UILabel()
        l.text = text
        l.font = .preferredFont(forTextStyle: style)
        l.adjustsFontForContentSizeCategory = true
        l.textColor = color
        l.numberOfLines = 0
        return l
    }
}

/// Settings › About › User Agreement: the agreement accepted at the first launch (the same view as the first-launch
/// sheet) and when, as the manager recorded it.
final class AgreementViewController: UIViewController {
    init() {
        super.init(nibName: nil, bundle: nil)
        title = L.userAgreement.s
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    override func loadView() {
        view = AgreementView(accepted: Agreement.acceptedLine)
    }

    override func viewDidLoad() {
        super.viewDidLoad()
        navigationItem.largeTitleDisplayMode = .never
    }
}

/// The manager's language: UI text and character / costume names (one setting, `ui.language` in manager.db; absent =
/// Automatic). The panel rebuilds its pages when the language in use changes and comes back to this page
/// (PanelViewController); a choice that keeps the language (Automatic ⇄ the same language by hand) only reloads it.
final class LanguageViewController: FormViewController {
    init() {
        super.init(style: .insetGrouped)
        title = L.language.s
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    override func viewDidLoad() {
        super.viewDidLoad()
        navigationItem.largeTitleDisplayMode = .never
        ModStore.shared.observe(self) { [weak self] c in
            if c.contains(.languageChoice) { self?.reload() }
        }
        reload()
    }

    private func reload() {
        let choice = L10n.choice
        let auto = L10n.automaticLanguage
        var automatic = FormRow(id: "auto", title: L.automatic.s, style: .subtitle)
        automatic.subtitle = Core.gameLanguage == nil ? L.langAutoSystem.f(auto.label) : L.langAutoGame.f(auto.label)
        automatic.accessory = choice == nil ? .checkmark : .none
        automatic.action = { ModStore.shared.setLanguage(nil) }
        let rows = NameLanguage.allCases.map { l -> FormRow in
            var r = FormRow(id: l.rawValue, title: l.label, style: .subtitle)
            let local = l.localizedName
            r.subtitle = local == l.label ? nil : local
            r.accessory = l == choice ? .checkmark : .none
            r.action = { ModStore.shared.setLanguage(l) }
            return r
        }
        setSections([FormSection(id: "langs", footer: L.languageFooter.s, rows: [automatic] + rows)])
    }
}

/// A single-choice page (Settings › Gesture): a checkmark on the current option, the
/// explanation as the footer.
final class ChoiceViewController: FormViewController {
    struct Option {
        let id: String
        let title: String
        let detail: String?
    }

    private let options: [Option]
    private let footer: String?
    private let current: @MainActor () -> String
    private let pick: @MainActor (String) -> Void

    init(title: String, footer: String?, options: [Option], current: @escaping @MainActor () -> String,
         pick: @escaping @MainActor (String) -> Void) {
        self.options = options
        self.footer = footer
        self.current = current
        self.pick = pick
        super.init(style: .insetGrouped)
        self.title = title
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    override func viewDidLoad() {
        super.viewDidLoad()
        navigationItem.largeTitleDisplayMode = .never
        reload()
    }

    private func reload() {
        let cur = current()
        let rows = options.map { o -> FormRow in
            var r = FormRow(id: o.id, title: o.title, style: o.detail == nil ? .plain : .subtitle)
            r.subtitle = o.detail
            r.accessory = o.id == cur ? .checkmark : .none
            r.action = { [weak self] in
                guard let self = self, self.current() != o.id else { return }
                self.pick(o.id)
                self.reload()
            }
            return r
        }
        setSections([FormSection(id: "choices", footer: footer, rows: rows)])
    }
}
