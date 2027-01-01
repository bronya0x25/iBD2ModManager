// PanelViewController.swift — content of the overlay panel: a rounded card with a UITabBarController (Mods, Characters,
// Settings, and before Settings a tab per page of an optional extension placed as a tab, ExtensionPages.swift; one
// UINavigationController per tab; the log is a page of Settings) and the toast, and under the card the dock (PanelDock.swift: the
// tabs in a floating capsule and a round close button, on the blurred game). The tab bar controller's own bar is
// hidden; the dock's items mirror its tabs, badges and selection. Every page is pushed inside the panel (Import, Rename, details,
// image previews): system sheets are presented at window level and, in the legacy (sdk 14) mode PlayCover forces on
// the game, as a window-high card outside the panel. The last tab is remembered in manager.db (`ui.tab`). When the
// language changes, every page is rebuilt in the new language (and the Language page shown again).
//
// The character button over the game's character page (OverlayWindow.swift) opens the panel at that costume's page
// (`showCostume`): the Characters tab, its pages back to the list and the costume's page pushed, both without
// animation. A costume the character data does not have gets the page of its standing art's mod target instead. The
// remembered tab (`ui.tab`) stays the one the user last chose in the dock.
//
// Route contract for the preview hosts (tools/ui_preview.sh relies on it): UserDefaults key `bd2ml.ui.tab` =
// `<tab>[.<page>][#<section>]` (tabs mods | characters | settings and the keys of extension pages placed as tabs, which
// `settings.<key>` also selects; pages: see `page(_:)` -- `mods.detail` is the first
// Spine mod's detail page, `mods.target` its chooser, `characters.costume` the page of a costume with mods for two
// targets or more --, plus the keys of the
// extension pages, ExtensionPages.swift; e.g. `settings#about`, `settings.language`) selects the tab, pushes the page
// and scrolls to the section whenever the key changes; on the Logs page the section is the area filter
// (`settings.log#mods`, `settings.log#all`; the older `log`, `log#mods` mean the same); `mods#edit` is the Mods tab in
// edit mode (its Types view) with its first two rows picked; `mods#folders` is the Mods tab's Folders view with the
// folders the page remembers open, `mods#folders-open` the same with every folder open (neither route changes the
// remembered view or folders, and any other route to the tab shows the remembered view again); `settings.storage` is
// Manage Mods Storage and `settings.storage#edit` the page in edit mode with its first three mods not in use picked (any
// other route to the page leaves edit mode); `settings.update` is
// Settings with the update sheet over it (when a newer
// version is known, e.g. with BD2UI_PREVIEW_UPDATE=sample; any other route dismisses the sheet). While a host drives
// the panel this way the update sheet does not show by itself. The UI only reads the key; a value already present when
// the dylib loaded is ignored (PanelRoute.baseline), so a stale key in the game's defaults never replaces the
// remembered tab.
import UIKit

/// The preview hosts' route key (read only, see the file header).
enum PanelRoute {
    static let key = "bd2ml.ui.tab"
    /// The key's value when the UI was bootstrapped (Entry.swift reads it then): never treated as a route.
    static let baseline: String? = UserDefaults.standard.string(forKey: key)

    /// A preview host has set a route since the UI loaded (the game never writes the key).
    static var isDriving: Bool {
        guard let v = UserDefaults.standard.string(forKey: key) else { return false }
        return v != baseline
    }
}

final class PanelViewController: UIViewController, UITabBarControllerDelegate {
    private let tabs = UITabBarController()
    /// By route name: a PanelTab's raw value, or the key of an extension page placed as a tab.
    private var navs: [String: UINavigationController] = [:]
    /// The rounded page area (the tab bar controller's view), its shadow, and the dock under it.
    private let cardShadow = UIView()
    private let card = UIView()
    private let dock = PanelDock()
    private var dockTags: [String: Int] = [:]
    /// The space between the card and the dock.
    private static let dockGap: CGFloat = 8
    private let toast = ToastView()
    private var toastShown = false
    private var defaultsObserver: NSObjectProtocol?
    /// Last route value that was applied.
    private var appliedRoute: String?

    override func viewDidLoad() {
        super.viewDidLoad()
        view.backgroundColor = .clear
        cardShadow.layer.shadowColor = UIColor.black.cgColor
        cardShadow.layer.shadowOpacity = 0.45
        cardShadow.layer.shadowRadius = 24
        cardShadow.layer.shadowOffset = CGSize(width: 0, height: 8)
        card.backgroundColor = .systemGroupedBackground
        card.layer.cornerRadius = 16
        card.layer.cornerCurve = .continuous
        card.layer.masksToBounds = true
        cardShadow.addSubview(card)
        view.addSubview(cardShadow)
        buildTabs()
        tabs.delegate = self
        BarStyle.apply(to: tabs.tabBar)
        if #available(iOS 18.0, *) { tabs.isTabBarHidden = true } else { tabs.tabBar.isHidden = true }   // the dock shows the tabs
        addChild(tabs)
        tabs.view.frame = card.bounds
        tabs.view.autoresizingMask = [.flexibleWidth, .flexibleHeight]
        card.addSubview(tabs.view)
        tabs.didMove(toParent: self)
        dock.onSelect = { [weak self] tag in self?.dockSelected(tag) }
        dock.onClose = { OverlayManager.shared.hide(reason: "close button (dock)") }
        view.addSubview(dock)

        toast.alpha = 0
        toast.isHidden = true
        toast.addGestureRecognizer(UITapGestureRecognizer(target: self, action: #selector(toastTapped)))
        view.addSubview(toast)

        let last = Prefs.string(UIPrefs.tab) ?? ""
        select(navs[last] != nil ? last : PanelTab.mods.rawValue)
        applyRoute()
        defaultsObserver = NotificationCenter.default.addObserver(forName: UserDefaults.didChangeNotification, object: nil,
                                                                  queue: .main) { [weak self] _ in
            MainActor.assumeIsolated { self?.applyRoute() }
        }
        ModStore.shared.observe(self) { [weak self] c in
            guard let self = self else { return }
            if c.contains(.language) { self.languageChanged() }
            if c.contains(.toast) { self.updateToast() }
            if !c.intersection([.mods, .issues, .status, .language]).isEmpty { self.updateBadges() }
        }
        updateBadges()
    }

    /// One navigation controller per tab, each with a fresh root page (titles and texts in the current language): the
    /// built-in tabs, and before Settings the extension pages placed as tabs (none without an extension).
    private func buildTabs() {
        navs = [:]
        dockTags = [:]
        var items: [PanelDock.Item] = []
        var vcs: [UIViewController] = []
        func add(_ key: String, title: String, symbol: String, root: UIViewController) {
            let nav = UINavigationController(rootViewController: root)
            BarStyle.apply(to: nav)
            nav.tabBarItem = UITabBarItem(title: title, image: UIImage(systemName: symbol), tag: vcs.count)
            nav.tabBarItem.accessibilityLabel = title
            items.append(PanelDock.Item(tag: vcs.count, title: title, image: UIImage(systemName: symbol)))
            dockTags[key] = vcs.count
            navs[key] = nav
            vcs.append(nav)
        }
        for t in PanelTab.allCases {
            if t == .settings {
                for p in ExtensionPages.pages where p.isTab && PanelTab(rawValue: p.key) == nil && navs[p.key] == nil {
                    if let root = ExtensionPages.make(p.key) { add(p.key, title: p.title, symbol: p.systemImage, root: root) }
                }
            }
            let root: UIViewController
            switch t {
            case .mods: root = ModsViewController()
            case .characters: root = CharactersViewController()
            case .settings: root = SettingsViewController()
            }
            add(t.rawValue, title: t.title, symbol: t.symbol, root: root)
        }
        tabs.setViewControllers(vcs, animated: false)
        dock.setItems(items)
        dock.setCloseLabel(L.close.s)
        if let t = navs.first(where: { $0.value === tabs.selectedViewController })?.key { dock.select(tag: dockTags[t] ?? 0) }
    }

    /// Rebuilds every page in the new language, on the same tab; the Language page (where the change is made) is
    /// pushed again so the user stays there.
    private func languageChanged() {
        let tab = navs.first { $0.value === tabs.selectedViewController }?.key ?? PanelTab.settings.rawValue
        let onLanguagePage = navs[tab]?.topViewController is LanguageViewController
        view.endEditing(true)
        OverlayManager.shared.languageChanged()
        buildTabs()
        select(tab)
        if onLanguagePage { navs[tab]?.pushViewController(LanguageViewController(), animated: false) }
    }

    deinit {
        if let o = defaultsObserver { NotificationCenter.default.removeObserver(o) }
    }

    override func viewDidLayoutSubviews() {
        super.viewDidLayoutSubviews()
        let b = view.bounds
        let h = PanelDock.height
        dock.frame = CGRect(x: b.minX, y: b.maxY - h, width: b.width, height: h)
        cardShadow.frame = CGRect(x: b.minX, y: b.minY, width: b.width, height: max(0, b.height - h - Self.dockGap))
        card.frame = cardShadow.bounds
        cardShadow.layer.shadowPath = UIBezierPath(roundedRect: cardShadow.bounds, cornerRadius: 16).cgPath
        layoutToast()
    }

    // ---- lifecycle from OverlayRootViewController ----

    func panelWillAppear() {
        loadViewIfNeeded()
        applyRoute()
        updateBadges()
    }

    func panelDidHide() {
        view.endEditing(true)
    }

    /// The Characters tab at costume `c`'s page (see the file header).
    func showCostume(_ c: Costume) {
        loadViewIfNeeded()
        let tab = PanelTab.characters.rawValue
        guard let nav = navs[tab] else { return }
        select(tab)
        nav.popToRootViewController(animated: false)
        // a costume the character data does not have (the button's stand-in): the page of its standing art's target
        let known = c.ids.first.flatMap { ModStore.shared.characters.character(costumeId: $0) } != nil
        nav.pushViewController(TargetViewController(scope: known ? .costume(c) : .target("char" + (c.ids.first ?? ""))), animated: false)
    }

    // ---- tabs ----

    private func select(_ tab: String) {
        if let tag = dockTags[tab] { dock.select(tag: tag) }
        guard let nav = navs[tab], tabs.selectedViewController !== nav else { return }
        tabs.selectedViewController = nav
    }

    /// A tab chosen in the dock: that page (remembered as the tab bar controller's own bar would), or back to its
    /// first page when it was already shown.
    private func dockSelected(_ tag: Int) {
        guard let tab = dockTags.first(where: { $0.value == tag })?.key, let nav = navs[tab] else { return }
        if tabs.selectedViewController === nav {
            nav.popToRootViewController(animated: true)
            return
        }
        select(tab)
        Prefs.set(UIPrefs.tab, tab)
    }

    /// Applies a new route value (see the file header).
    private func applyRoute() {
        guard let raw = UserDefaults.standard.string(forKey: PanelRoute.key), raw != PanelRoute.baseline,
              raw != appliedRoute else { return }
        appliedRoute = raw
        let hash = raw.firstIndex(of: "#")
        let section = hash.map { String(raw[raw.index(after: $0)...]) }
        var parts = raw[..<(hash ?? raw.endIndex)].split(separator: ".", maxSplits: 1).map(String.init)
        if parts.first == "log" { parts = ["settings", "log"] }   // the Logs tab of 0.7.0 and earlier
        if parts.count > 1, PanelTab(rawValue: parts[1]) == nil, navs[parts[1]] != nil { parts = [parts[1]] }   // a page that is a tab
        let tab = navs[parts.first ?? ""] != nil ? parts[0] : PanelTab.mods.rawValue
        guard let nav = navs[tab] else { return }
        select(tab)
        if parts.count > 1, parts[1] == "update" {   // the update sheet over the tab, not a page
            DispatchQueue.main.async { UpdateCheck.shared.showSheet(reason: "preview route", force: true) }
            return
        }
        UpdateCheck.shared.dismissSheet()
        if parts.count > 1, let page = Self.page(parts[1]),
           nav.topViewController.map({ type(of: $0) != type(of: page) }) ?? true {
            nav.popToRootViewController(animated: false)
            nav.pushViewController(page, animated: false)
        }
        if tab == PanelTab.mods.rawValue, parts.count == 1, let mods = nav.topViewController as? ModsViewController {
            // the Mods tab's own preview states; any other route to it shows the view it remembers (and scrolls)
            let s = section ?? ""
            DispatchQueue.main.async {
                switch s {
                case "edit": mods.previewEditMode(picking: 2)
                case "folders": mods.previewFolders(allOpen: false)
                case "folders-open": mods.previewFolders(allOpen: true)
                default:
                    mods.endPreview()
                    if !s.isEmpty { mods.scrollToSection(s) }
                }
            }
        } else if parts.count > 1, parts[1] == "storage", let storage = nav.topViewController as? StorageViewController {
            // Manage Mods Storage's edit mode; any other route to the page leaves it (and scrolls)
            let s = section ?? ""
            DispatchQueue.main.async {
                if s == "edit" {
                    storage.previewEditMode(picking: 3)
                } else {
                    storage.endPreview()
                    if !s.isEmpty { storage.scrollToSection(s) }
                }
            }
        } else if let s = section, !s.isEmpty {
            if parts.count > 1, parts[1] == "log", let log = nav.topViewController as? LogViewController {
                log.showArea(s == "all" ? nil : s)
            } else {
                DispatchQueue.main.async { (nav.topViewController as? FormViewController)?.scrollToSection(s) }
            }
        }
    }

    /// Sub-pages reachable through the route contract (any other name goes to the extension pages).
    private static func page(_ name: String) -> UIViewController? {
        switch name {
        case "language": return LanguageViewController()
        case "tweaks": return ExtensionPages.gameTweaks.init()
        case "log": return LogViewController()
        case "diagnostics": return DiagnosticsViewController()
        case "acknowledgements": return AcknowledgementsViewController()
        case "agreement": return AgreementViewController()
        case "import": return ImportViewController()
        case "duplicates": return DuplicatesViewController(check: true)
        case "storage":
            if ModStore.shared.mods.isEmpty { ModStore.shared.rescan(silent: true) }   // its edit mode picks from the mods
            return StorageViewController()
        case "detail":   // the detail page of the first mod with Spine files (else the first mod): the live preview's placeholder
            if ModStore.shared.mods.isEmpty { ModStore.shared.rescan(silent: true) }   // a route as the panel's first page comes before its rescan
            let mods = ModStore.shared.mods
            guard let m = mods.first(where: { $0.spine }) ?? mods.first else { return nil }
            return ModDetailViewController(rel: m.rel)
        case "target":   // the chooser of the first mod with Spine files: its live preview heads the target's section
            if ModStore.shared.mods.isEmpty { ModStore.shared.rescan(silent: true) }
            guard let m = ModStore.shared.mods.first(where: { $0.spine }) else { return nil }
            return TargetViewController(scope: .target(m.name))
        case "costume":   // the page of the first costume with mods for two targets or more: one live preview section
            let store = ModStore.shared
            if store.mods.isEmpty { store.rescan(silent: true) }
            let costumes = store.mods.compactMap { store.costume(forTarget: $0.name) }
            guard let c = costumes.first(where: { Set(store.mods(for: $0).map { $0.name }).count > 1 }) ?? costumes.first else { return nil }
            return TargetViewController(scope: .costume(c))
        case "gesture": return SettingsViewController.gesturePage()
        default: return ExtensionPages.make(name)
        }
    }

    func tabBarController(_ tabBarController: UITabBarController, didSelect viewController: UIViewController) {
        guard let tab = navs.first(where: { $0.value === viewController })?.key else { return }
        Prefs.set(UIPrefs.tab, tab)
    }

    private func updateBadges() {
        let store = ModStore.shared
        let n = store.problemCount
        let mods = n > 0 ? "\(n)" : nil, modsAX = n > 0 ? L.targetsWithErrors.n(n) : nil
        let m = PanelTab.mods.rawValue, st = PanelTab.settings.rawValue
        navs[m]?.tabBarItem.badgeValue = mods
        navs[m]?.tabBarItem.accessibilityValue = modsAX
        if let tag = dockTags[m] { dock.setBadge(mods, accessibilityValue: modsAX, tag: tag) }
        let settings = store.health.isHealthy ? nil : "!"
        navs[st]?.tabBarItem.badgeValue = settings
        if let tag = dockTags[st] { dock.setBadge(settings, tag: tag) }
    }

    // ---- toast ----

    private func layoutToast() {
        toast.layout(in: cardShadow.frame, bottom: cardShadow.frame.maxY - 14)   // in the card, above its bottom edge
    }

    private func updateToast() {
        let text = ModStore.shared.toast
        if let t = text {
            toast.text = t
            layoutToast()
            view.bringSubviewToFront(toast)
            if !toastShown {
                toastShown = true
                toast.isHidden = false
                toast.transform = CGAffineTransform(translationX: 0, y: 12)
                UIView.animate(withDuration: 0.3, delay: 0, usingSpringWithDamping: 0.85, initialSpringVelocity: 0,
                               options: [.allowUserInteraction]) {
                    self.toast.alpha = 1
                    self.toast.transform = .identity
                }
            }
            UIAccessibility.post(notification: .announcement, argument: t)
        } else if toastShown {
            toastShown = false
            UIView.animate(withDuration: 0.2, animations: {
                self.toast.alpha = 0
                self.toast.transform = CGAffineTransform(translationX: 0, y: 8)
            }) { _ in
                if !self.toastShown { self.toast.isHidden = true }
            }
        }
    }

    @objc private func toastTapped() { ModStore.shared.toast = nil }
}
