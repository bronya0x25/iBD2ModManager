// StorageViewController.swift — Settings › Manage Mods Storage: what the mods and the caches made from them take on
// disk (StorageSnapshot, ModStorage.swift), and the place to prune the mods that are not in use.
//
// Top to bottom: the summary (two bars, each under a line with its total and over a legend: the mods in use and not in
// use, then the mod folders and the cache files), Clear Unused Cache (its value is what it frees: the cache files only
// mods not in use have; one confirmation, then ModStore.pruneUnusedCaches), then one section per target that has a mod
// not in use. The targets come in the Mods tab's Types order (by type, then by the name its row shows) and are headed as
// that row names them: the character and costume when the character data knows them, else the target, plus the kind.
// A section lists the mod in use first (a quiet green tint and a lock in its state line: it is never picked, swiped or
// deleted here), then the mods not in use in the catalog's order, each with what its folder and its cache take. The rows
// are the chooser's version rows (VersionRow) with this page's state line and actions: a tap opens the mod's page (it
// never switches the mod in use), a swipe deletes a mod not in use (one confirmation, then ModStore.deleteUnused, which
// removes its cache files too). Without a mod not in use one quiet row says so in place of the sections.
//
// Edit (on the right while there is a mod not in use and nothing runs) works as the Mods tab's: Select All / Deselect
// All on the left, Done on the right, the count as the title, and a toolbar with Delete (one confirmation for all). Only
// mods not in use can be picked. The bars follow every pick with one red piece for what deleting the picks frees: in
// the count bar it starts where "in use" ends, in the storage bar it takes the picks' folders from the end of the mods
// and the cache files only they use from the start of the cache (StorageSnapshot.freed), so it is one piece across the
// border. Edit mode ends with the deletion and when the page goes.
//
// The sizes are read again on every appear (ModStore.refreshStorage, off the main thread). Pull to refresh rescans the
// mods folder first. While a deletion or a prune runs (ModStore.storageBusy) a spinner stands in the bar in place of
// Edit and the page takes no other action. Preview hosts: the route `settings.storage#edit` is edit mode with three mods
// picked, and BD2UI_PREVIEW_STORAGE=sample gives the scan made-up cache files (StorageSnapshot.previewCache).
import UIKit

final class StorageViewController: FormViewController {
    private let store = ModStore.shared
    private var dirty = true
    /// The sections after the summary and Clear Unused Cache: one per target with a mod not in use.
    private var groups: [FormSection] = []
    /// The rels of the mods not in use, in the page's order: what edit mode can pick.
    private var pickable: [String] = []
    /// Edit mode's picks, by rel.
    private var picked = Set<String>()
    /// Rows that show the type's tile for want of their costume's portrait, by row id: the game is asked for it when
    /// one is about to show (CharIcons).
    private var waitingArt: [String: Costume] = [:]
    private var reloadQueued = false
    /// The navigation controller that shows edit mode's toolbar: a pop without an animation takes the page out of it
    /// before viewWillDisappear, and the toolbar would stay on the page under it.
    private weak var toolbarNav: UINavigationController?
    private var refresher: UIRefreshControl!
    private lazy var editItem = UIBarButtonItem(title: L.edit.s, style: .plain, target: self, action: #selector(startEditing))
    private lazy var busyItem: UIBarButtonItem = {
        let s = UIActivityIndicatorView(style: .medium)
        s.startAnimating()
        return UIBarButtonItem(customView: s)
    }()
    private lazy var selectAllItem = UIBarButtonItem(title: L.selectAll.s, style: .plain, target: self, action: #selector(selectAllTapped))
    private lazy var doneItem = UIBarButtonItem(title: L.done.s, style: .done, target: self, action: #selector(finishEditing))
    private lazy var deleteItem: UIBarButtonItem = {
        let b = UIBarButtonItem(title: L.delete.s, style: .plain, target: self, action: #selector(deletePicked))
        b.tintColor = Palette.bad
        return b
    }()

    /// The quiet tint of the mod in use's row (one object, so an unchanged row keeps its signature).
    private static let inUseTint = UIColor { t in
        Palette.ok.resolvedColor(with: t).withAlphaComponent(t.userInterfaceStyle == .dark ? 0.07 : 0.08)
    }

    init() {
        super.init(style: .insetGrouped)
        title = L.manageModsStorage.s
        // The panel's tab bar is hidden (the dock shows the tabs), yet a pushed page's toolbar (edit mode's) keeps the
        // bar's height free under it unless the page says it has no bar. iOS 18 and later only, where the panel hides
        // the bar with isTabBarHidden: before, it sets the bar's isHidden, which a push and a pop may set again.
        if #available(iOS 18.0, *) { hidesBottomBarWhenPushed = true }
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    override func viewDidLoad() {
        super.viewDidLoad()
        navigationItem.largeTitleDisplayMode = .never
        refresher = UIRefreshControl()
        refresher.attributedTitle = NSAttributedString(string: L.pullToRescan.s, attributes: [
            .font: UIFont.preferredFont(forTextStyle: .footnote), .foregroundColor: UIColor.secondaryLabel])
        refresher.addAction(UIAction { [weak self] _ in
            let store = ModStore.shared
            if !store.storageBusy {   // a deletion rescans when it is done
                ThumbnailLoader.shared.invalidate()
                store.rescan(silent: true)
                store.refreshStorage()
            }
            self?.tableView.refreshControl?.endRefreshing()
        }, for: .valueChanged)
        tableView.refreshControl = refresher
        store.observe(self) { [weak self] c in
            guard let self = self, !c.intersection([.storage, .mods, .characters, .icons, .language]).isEmpty else { return }
            self.dirty = true
            if self.isOnScreen { self.reload() }
        }
        reload()
    }

    override func viewWillAppear(_ animated: Bool) {
        super.viewWillAppear(animated)
        if dirty { reload() }
        if !store.storageBusy { store.refreshStorage() }   // a deletion reads them again when it is done
    }

    override func viewDidAppear(_ animated: Bool) {
        super.viewDidAppear(animated)
        if dirty { reload() }   // a change heard while the page was still being pushed
    }

    override func viewWillDisappear(_ animated: Bool) {
        super.viewWillDisappear(animated)
        endEditing(animated: animated)   // the page goes (a tap on its tab in the dock): edit mode and its toolbar end here
    }

    // ---- rows ----

    private func reload() {
        dirty = false
        buildGroups()
        apply()
    }

    /// The target sections, in the Mods tab's Types order.
    private func buildGroups() {
        struct Target {
            let name: String
            let type: ModType
            let title: String
            let sortKey: String
            let costume: Costume?
        }
        let lang = store.language
        let cat = store.catalog
        let storage = store.storage
        var targets: [Target] = []
        for name in cat.names {
            guard let vs = cat.variants[name], vs.contains(where: { !$0.isActive }) else { continue }
            let target = ModTarget.infer(name)
            let costume = store.characters.character(for: target)
            let title = costume?.displayName(lang) ?? name
            targets.append(Target(name: name, type: target.type, title: title, sortKey: (costume == nil ? "1" : "0") + title,
                                  costume: costume))
        }
        // as the Mods tab sorts its rows (known costumes first, then by the name shown) and then sections them by type
        targets.sort {
            let o = $0.sortKey.localizedStandardCompare($1.sortKey)
            return o == .orderedSame ? $0.name < $1.name : o == .orderedAscending
        }
        var sections: [FormSection] = []
        var pickable: [String] = []
        waitingArt = [:]
        for type in ModType.allCases {
            for t in targets where t.type == type {
                let vs = cat.variants[t.name] ?? []
                let inUse = vs.first { $0.isActive }
                let portrait = t.costume.flatMap { CharIcons.shared.image(for: $0) }
                var rows: [FormRow] = []
                if let m = inUse { rows.append(modRow(m, inUse: true, portrait: portrait, storage: storage)) }
                for m in vs where !m.isActive {
                    rows.append(modRow(m, inUse: false, portrait: portrait, storage: storage))
                    pickable.append(m.rel)
                }
                if portrait == nil, let c = t.costume { for r in rows { waitingArt[r.id] = c } }
                let kind = inUse?.kindLabel ?? vs.first?.kindLabel ?? type.label
                sections.append(FormSection(id: "t:" + t.name, header: "\(t.title) · \(kind)", rows: rows))
            }
        }
        groups = sections
        self.pickable = pickable
    }

    /// A mod as the chooser shows it (VersionRow: name, where it lies, preview, Compat), with this page's lines under
    /// the first (in use, and what the mod takes on disk), accessory and actions.
    private func modRow(_ m: ModEntry, inUse: Bool, portrait: UIImage?, storage: StorageSnapshot?) -> FormRow {
        let rel = m.rel
        var r = VersionRow.make(m, place: .folder, portrait: portrait, page: self)
        let small = UIFont.preferredFont(forTextStyle: .footnote)
        let secondary: [NSAttributedString.Key: Any] = [.font: small, .foregroundColor: UIColor.secondaryLabel]
        // VersionRow's first line (the folder the mod lies in); its state line gives way to this page's lines: the lock
        // and "In use" for the mod in use (as the chooser's own line), then what the mod takes on disk, kept whole
        let sub = NSMutableAttributedString()
        if let made = r.attributedSubtitle {
            let end = (made.string as NSString).range(of: "\n").location
            sub.append(end == NSNotFound ? made : made.attributedSubstring(from: NSRange(location: 0, length: end)))
        }
        var lines: [NSAttributedString] = []
        if inUse {
            let state = NSMutableAttributedString()
            if let lock = UIImage(systemName: "lock.fill", withConfiguration: UIImage.SymbolConfiguration(font: small, scale: .small))?
                .withTintColor(Palette.ok, renderingMode: .alwaysOriginal) {
                state.append(NSAttributedString(attachment: NSTextAttachment(image: lock)))
                state.append(NSAttributedString(string: " ", attributes: secondary))
            }
            state.append(NSAttributedString(string: L.inUse.s, attributes: [.font: small, .foregroundColor: Palette.ok]))
            lines.append(state)
        }
        if let size = Self.sizeText(rel, storage) {
            lines.append(NSAttributedString(string: size.replacingOccurrences(of: " ", with: "\u{00A0}"), attributes: secondary))
        }
        for line in lines {
            if sub.length > 0 { sub.append(NSAttributedString(string: "\n", attributes: secondary)) }
            sub.append(line)
        }
        r.attributedSubtitle = sub
        r.subtitleLines = 0   // wraps (edit mode's circles take width) rather than cutting a line short
        // the Compat tag as the Mods tab shows it (an error wins over it); in edit mode the mod in use, which cannot be
        // picked and does nothing on a tap, has no chevron
        let compat = m.compat && !m.failed && store.issues(for: m).isEmpty
        let chevron = !(inUse && multiSelecting)
        r.accessory = compat ? .badge(L.badgeCompat.s, ModCompat.color, chevron: chevron) : chevron ? .disclosure : .none
        r.action = { [weak self] in self?.openDetail(rel) }
        r.menu = { [weak self] in self?.menu(rel) }
        r.leadingSwipe = nil
        r.trailingSwipe = nil
        if !inUse { r.trailingSwipe = { [weak self] in self?.trailingSwipe(rel) ?? [] } }
        r.selectable = !inUse
        r.background = inUse ? Self.inUseTint : nil
        return r
    }

    /// "118 MB", or "130 MB (12 MB cache)" when the loader made cache files from the mod; nil before the first scan.
    private static func sizeText(_ rel: String, _ storage: StorageSnapshot?) -> String? {
        guard let m = storage?.mods[rel] else { return nil }
        let total = bytes(m.bytes + m.cacheBytes)
        return m.cacheBytes > 0 ? L.storageModSize.f(total, bytes(m.cacheBytes)) : total
    }

    static func bytes(_ n: Int64) -> String { ByteCountFormatter.string(fromByteCount: n, countStyle: .file) }

    private var inUseRels: Set<String> { Set(store.mods.filter { $0.isActive }.map { $0.rel }) }

    private func apply() {
        if multiSelecting { picked.formIntersection(pickable) }   // mods that went or came into use
        var sections = [summarySection(), clearSection()]
        sections += groups.isEmpty ? [emptySection()] : groups
        setSections(sections)
        if multiSelecting {
            setSelected(Set(picked.map { "v:" + $0 }))
            updateEditingBar()
        }
        setBarItems()
    }

    private func summarySection() -> FormSection {
        var c = StorageSummaryConfiguration()
        c.inUse = store.mods.filter { $0.isActive }.count
        c.notInUse = store.mods.count - c.inUse
        c.picked = picked.count
        if let s = store.storage {
            c.modsBytes = s.modsBytes
            c.cacheBytes = s.cacheBytes
            let freed = s.freed(deleting: picked)
            c.pickedMods = freed.mods
            c.pickedCache = freed.cache
        }
        var r = FormRow(id: "summary", title: L.manageModsStorage.s)
        r.content = c
        r.contentSignature = c.hashValue
        return FormSection(id: "summary", rows: [r])
    }

    /// Clear Unused Cache: a button with what it frees, off while there is nothing to free or the page is busy.
    private func clearSection() -> FormSection {
        let free = store.storage?.prunable(inUse: inUseRels).bytes ?? 0
        var r = FormRow(id: "clear", title: L.clearUnusedCache.s, style: .value)
        r.value = free > 0 ? Self.bytes(free) : nil
        r.enabled = free > 0 && !store.storageScanning && !store.storageBusy && !multiSelecting
        if r.enabled { r.titleColor = .tintColor }
        r.action = { [weak self] in self?.confirmClear() }
        return FormSection(id: "clear", footer: L.clearUnusedCacheFooter.s, rows: [r])
    }

    /// In place of the target sections: every mod is in use (or there is none).
    private func emptySection() -> FormSection {
        let none = store.mods.isEmpty
        var r = FormRow(id: "allinuse", title: none ? L.noModsTitle.s : L.storageAllInUse.s)
        r.symbol = none ? "square.stack.3d.up.slash" : "checkmark.circle"
        r.symbolColor = none ? .secondaryLabel : Palette.ok
        r.titleColor = .secondaryLabel
        return FormSection(id: "allinuse", footer: L.storageEmptyFooter.s, rows: [r])
    }

    /// A row about to show: ask the game for its costume's portrait, unless the folder's preview is already known.
    override func willDisplayRow(_ id: String) {
        guard let c = waitingArt[id] else { return }
        if let spec = row(id: id)?.thumb,
           case .image = ThumbnailLoader.shared.cached(ThumbnailLoader.key(spec, scale: max(2, traitCollection.displayScale))) { return }
        if CharIcons.shared.request(c) { queueReload() }
    }

    /// One reload on the next turn of the main loop (not while the table places its cells).
    private func queueReload() {
        guard !reloadQueued else { return }
        reloadQueued = true
        DispatchQueue.main.async { [weak self] in
            guard let self = self else { return }
            self.reloadQueued = false
            if self.isOnScreen { self.reload() } else { self.dirty = true }
        }
    }

    // ---- actions ----

    private func openDetail(_ rel: String) {
        navigationController?.pushViewController(ModDetailViewController(rel: rel), animated: true)
    }

    private func trailingSwipe(_ rel: String) -> [UIContextualAction] {
        guard !store.storageBusy, store.mods.contains(where: { $0.rel == rel && !$0.isActive }) else { return [] }
        return [swipe(L.delete.s, symbol: "trash", color: Palette.bad) { [weak self] in self?.confirmDelete([rel]) }]
    }

    private func menu(_ rel: String) -> UIMenu? {
        guard let m = store.mods.first(where: { $0.rel == rel }) else { return nil }
        let folder = m.folder
        var items: [UIMenuElement] = [
            UIAction(title: L.details.s, image: UIImage(systemName: "info.circle")) { [weak self] _ in self?.openDetail(rel) },
        ]
        if ModStore.isMac {
            items.append(UIAction(title: L.showInFinder.s, image: UIImage(systemName: "folder")) { _ in ModStore.shared.revealInFinder(folder) })
        }
        items.append(UIAction(title: L.copyPath.s, image: UIImage(systemName: "link")) { _ in ModStore.shared.copy(folder) })
        if !m.isActive && !store.storageBusy {
            items.append(UIMenu(title: "", options: .displayInline, children: [
                UIAction(title: L.deleteEllipsis.s, image: UIImage(systemName: "trash"), attributes: .destructive) { [weak self] _ in
                    self?.confirmDelete([rel])
                },
            ]))
        }
        return UIMenu(title: m.displayName, children: items)
    }

    /// One confirmation that says what the deletion frees, then ModStore.deleteUnused (which leaves out a mod that
    /// came into use meanwhile, and shows the result as a toast).
    private func confirmDelete(_ rels: [String]) {
        guard !store.storageBusy else { return }
        let byRel = Dictionary(store.mods.map { ($0.rel, $0) }, uniquingKeysWith: { a, _ in a })
        let mods = rels.compactMap { byRel[$0] }.filter { !$0.isActive }
        guard let first = mods.first else { return }
        let victims = mods.map { $0.rel }
        let title = mods.count == 1 ? L.deleteTitle.f(first.displayName) : L.storageDeleteTitle.n(mods.count)
        let message = store.storage.map { s -> String in
            let freed = s.freed(deleting: Set(victims))
            return L.storageDeleteMessage.f(Self.bytes(freed.mods + freed.cache))
        } ?? L.storageDeleteNoSize.s
        Alerts.confirm(self, title: title, message: message, choices: [.init(L.delete.s, .destructive) { [weak self] in
            self?.finishEditing()
            ModStore.shared.deleteUnused(rels: victims)
        }])
    }

    private func confirmClear() {
        guard !store.storageBusy, let s = store.storage else { return }
        let free = s.prunable(inUse: inUseRels).bytes
        guard free > 0 else { return }
        Alerts.confirm(self, title: L.clearUnusedCacheTitle.s, message: L.clearUnusedCacheMessage.f(Self.bytes(free)),
                       choices: [.init(L.clear.s, .destructive) { ModStore.shared.pruneUnusedCaches() }])
    }

    // ---- edit mode ----

    /// Edit while there is something to pick (a spinner in its place while a deletion or a prune runs); in edit mode
    /// Select All / Deselect All on the left, in place of Back, and Done on the right.
    private func setBarItems() {
        let left: UIBarButtonItem? = multiSelecting ? selectAllItem : nil
        let right: UIBarButtonItem? = multiSelecting ? doneItem : store.storageBusy ? busyItem : pickable.isEmpty ? nil : editItem
        if navigationItem.leftBarButtonItem !== left { navigationItem.leftBarButtonItem = left }
        if navigationItem.rightBarButtonItem !== right { navigationItem.rightBarButtonItem = right }
    }

    @objc private func startEditing() {
        guard !multiSelecting, !pickable.isEmpty, !store.storageBusy else { return }
        picked = []
        setMultiSelect(true, animated: true)
        tableView.refreshControl = nil
        let flex = UIBarButtonItem(barButtonSystemItem: .flexibleSpace, target: nil, action: nil)
        toolbarItems = [flex, deleteItem]
        toolbarNav = navigationController
        toolbarNav?.setToolbarHidden(false, animated: true)
        reload()   // the mod in use's row loses its chevron
    }

    @objc private func finishEditing() { endEditing(animated: true) }

    private func endEditing(animated: Bool) {
        guard multiSelecting else { return }
        picked = []
        setMultiSelect(false, animated: animated)
        tableView.refreshControl = refresher
        navigationItem.title = L.manageModsStorage.s
        toolbarNav?.setToolbarHidden(true, animated: animated)
        toolbarNav = nil
        toolbarItems = nil
        reload()
    }

    /// The preview hosts' route `settings.storage#edit`: edit mode with the first `n` mods not in use picked.
    func previewEditMode(picking n: Int) {
        startEditing()
        guard multiSelecting else { return }
        picked = Set(pickable.prefix(n))
        apply()
    }

    /// Any other route to this page: as the user would find it.
    func endPreview() { finishEditing() }

    override func multiSelectionChanged() {
        picked = Set(selectedRowIDs.map { String($0.dropFirst(2)) })
        apply()   // the bars and the title follow every pick
    }

    private func updateEditingBar() {
        navigationItem.title = picked.isEmpty ? L.selectMods.s : L.selectedCount.n(picked.count)
        let all = !pickable.isEmpty && picked.count == pickable.count
        selectAllItem.title = all ? L.deselectAll.s : L.selectAll.s
        selectAllItem.isEnabled = !pickable.isEmpty
        deleteItem.isEnabled = !picked.isEmpty && !store.storageBusy
    }

    @objc private func selectAllTapped() {
        picked = picked.count == pickable.count ? [] : Set(pickable)
        apply()
    }

    @objc private func deletePicked() {
        confirmDelete(pickable.filter { picked.contains($0) })
    }
}

// MARK: - Summary

/// The summary row's content: a bar of the mods in use and not in use, and one of the mod folders and the cache files,
/// each under a line with its total (and, while mods are picked, what is picked) and over a legend. `picked`,
/// `pickedMods` and `pickedCache` are what deleting edit mode's picks frees: one red piece in each bar.
struct StorageSummaryConfiguration: UIContentConfiguration, Hashable {
    var inUse = 0
    var notInUse = 0
    var picked = 0
    /// Every mod folder together; nil until the first scan of the sizes finished.
    var modsBytes: Int64?
    /// Every cache file together.
    var cacheBytes: Int64 = 0
    var pickedMods: Int64 = 0
    var pickedCache: Int64 = 0

    func makeContentView() -> UIView & UIContentView { StorageSummaryView(self) }
    func updated(for state: UIConfigurationState) -> StorageSummaryConfiguration { self }
}

/// The colours of the bars, shared by their legends.
enum StorageSummaryStyle {
    static let inUse = Palette.ok
    static let notInUse = Palette.muted
    static let mods = Palette.info
    static let cache = UIColor.systemTeal
    /// What deleting edit mode's picks frees: the colour of Delete.
    static let picked = Palette.bad
}

final class StorageSummaryView: UIView, UIContentView {
    private typealias Style = StorageSummaryStyle
    private var current: StorageSummaryConfiguration
    private let countTotal = UILabel()
    private let countPicked = UILabel()
    private let countBar = StorageBar()
    private let countLegend = UILabel()
    private let sizeTotal = UILabel()
    private let sizeSpinner = UIActivityIndicatorView(style: .medium)
    private let sizePicked = UILabel()
    private let sizeBar = StorageBar()
    private let sizeLegend = UILabel()

    var configuration: UIContentConfiguration {
        get { current }
        set {
            guard let c = newValue as? StorageSummaryConfiguration, c != current else { return }
            current = c
            apply(animated: window != nil)
        }
    }

    init(_ c: StorageSummaryConfiguration) {
        current = c
        super.init(frame: .zero)
        preservesSuperviewLayoutMargins = true
        directionalLayoutMargins = NSDirectionalEdgeInsets(top: 12, leading: 0, bottom: 14, trailing: 0)
        for l in [countTotal, sizeTotal] {
            l.font = .preferredFont(forTextStyle: .body)
            l.textColor = .label
            l.setContentHuggingPriority(.defaultLow, for: .horizontal)
            l.setContentCompressionResistancePriority(.defaultLow, for: .horizontal)
        }
        for l in [countPicked, sizePicked] {
            l.font = .preferredFont(forTextStyle: .body)
            l.textColor = Style.picked
            l.textAlignment = .right
            l.setContentCompressionResistancePriority(.required, for: .horizontal)
        }
        for l in [countLegend, sizeLegend] { l.numberOfLines = 0 }
        sizeSpinner.hidesWhenStopped = true
        let stack = UIStackView(arrangedSubviews: [Self.block([countTotal, countPicked], countBar, countLegend),
                                                   Self.block([sizeTotal, sizeSpinner, sizePicked], sizeBar, sizeLegend)])
        stack.axis = .vertical
        stack.spacing = 20
        stack.translatesAutoresizingMaskIntoConstraints = false
        addSubview(stack)
        let g = layoutMarginsGuide
        NSLayoutConstraint.activate([
            stack.topAnchor.constraint(equalTo: g.topAnchor),
            stack.bottomAnchor.constraint(equalTo: g.bottomAnchor),
            stack.leadingAnchor.constraint(equalTo: g.leadingAnchor),
            stack.trailingAnchor.constraint(equalTo: g.trailingAnchor),
        ])
        apply(animated: false)
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    /// The line, the bar under it and the legend under that.
    private static func block(_ line: [UIView], _ bar: StorageBar, _ legend: UILabel) -> UIView {
        let top = UIStackView(arrangedSubviews: line)
        top.axis = .horizontal
        top.alignment = .center
        top.spacing = 8
        let v = UIStackView(arrangedSubviews: [top, bar, legend])
        v.axis = .vertical
        v.spacing = 8
        v.setCustomSpacing(10, after: top)
        return v
    }

    private func apply(animated: Bool) {
        let c = current
        countTotal.text = L.modCount.n(c.inUse + c.notInUse)
        Self.set(countPicked, c.picked > 0 ? L.selectedCount.n(c.picked) : nil)
        // the picked piece starts where "in use" ends
        countBar.set([.init(Double(c.inUse), Style.inUse), .init(Double(c.picked), Style.picked),
                      .init(Double(max(0, c.notInUse - c.picked)), Style.notInUse)], animated: animated)
        countLegend.attributedText = Self.legend([(Style.inUse, L.storageInUseCount.f("\(c.inUse)")),
                                                  (Style.notInUse, L.storageNotInUseCount.f("\(c.notInUse)"))])
        if let mods = c.modsBytes {
            let freed = c.pickedMods + c.pickedCache
            sizeTotal.text = StorageViewController.bytes(mods + c.cacheBytes)
            sizeTotal.textColor = .label
            sizeSpinner.stopAnimating()
            Self.set(sizePicked, freed > 0 ? L.storageSelectedBytes.f(StorageViewController.bytes(freed)) : nil)
            // one piece across the border: the picks' folders from the end of the mods, their cache from the start of
            // the cache
            sizeBar.set([.init(Double(max(0, mods - c.pickedMods)), Style.mods), .init(Double(freed), Style.picked),
                         .init(Double(max(0, c.cacheBytes - c.pickedCache)), Style.cache)], animated: animated)
            sizeLegend.attributedText = Self.legend([(Style.mods, L.storageModsBytes.f(StorageViewController.bytes(mods))),
                                                     (Style.cache, L.storageCacheBytes.f(StorageViewController.bytes(c.cacheBytes)))])
            sizeLegend.alpha = 1
        } else {
            sizeTotal.text = L.storageCalculating.s
            sizeTotal.textColor = .secondaryLabel
            sizeSpinner.startAnimating()
            Self.set(sizePicked, nil)
            sizeBar.set([], animated: false)
            // the legend keeps its place, so the row does not grow when the sizes come
            sizeLegend.attributedText = Self.legend([(Style.mods, L.storageModsBytes.f("–")), (Style.cache, L.storageCacheBytes.f("–"))])
            sizeLegend.alpha = 0
        }
    }

    /// A label of the line that is there only while it has text.
    private static func set(_ l: UILabel, _ text: String?) {
        l.text = text
        l.isHidden = text == nil
    }

    /// "● 463 in use    ● 68 not in use": a dot in each segment's colour before its words, every item kept whole when
    /// the line wraps.
    private static func legend(_ items: [(UIColor, String)]) -> NSAttributedString {
        let font = UIFont.preferredFont(forTextStyle: .footnote)
        let s = NSMutableAttributedString()
        for (i, (color, text)) in items.enumerated() {
            if i > 0 { s.append(NSAttributedString(string: "    ", attributes: [.font: font])) }
            s.append(NSAttributedString(string: "●\u{00A0}", attributes: [.font: font, .foregroundColor: color]))
            s.append(NSAttributedString(string: text.replacingOccurrences(of: " ", with: "\u{00A0}"),
                                        attributes: [.font: font, .foregroundColor: UIColor.label]))
        }
        return s
    }

    override func traitCollectionDidChange(_ previous: UITraitCollection?) {
        super.traitCollectionDidChange(previous)
        if previous?.preferredContentSizeCategory != traitCollection.preferredContentSizeCategory { apply(animated: false) }
    }
}

/// A thin bar with rounded ends, in segments (the storage page's summary). Every segment that is not zero is at least
/// `minWidth` wide, and a small gap parts the segments. A change of the values slides the segments to their new places
/// when asked to animate. With nothing to show it is an empty track.
final class StorageBar: UIView {
    struct Segment: Equatable {
        var value: Double
        var color: UIColor
        init(_ value: Double, _ color: UIColor) {
            self.value = value
            self.color = color
        }
    }

    static let height: CGFloat = 10
    private static let gap: CGFloat = 2
    private static let minWidth: CGFloat = 2
    private var segments: [Segment] = []
    private var pieces: [UIView] = []

    override init(frame: CGRect) {
        super.init(frame: frame)
        clipsToBounds = true
        isUserInteractionEnabled = false
        backgroundColor = .tertiarySystemFill
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    override var intrinsicContentSize: CGSize { CGSize(width: UIView.noIntrinsicMetric, height: Self.height) }

    func set(_ s: [Segment], animated: Bool) {
        guard s != segments else { return }
        segments = s
        while pieces.count < s.count {
            // a new piece starts with no width where the last one ends
            let v = UIView(frame: CGRect(x: pieces.last?.frame.maxX ?? 0, y: 0, width: 0, height: bounds.height))
            addSubview(v)
            pieces.append(v)
        }
        for (i, v) in pieces.enumerated() { v.backgroundColor = i < s.count ? s[i].color : .clear }
        backgroundColor = s.contains { $0.value > 0 } ? .clear : .tertiarySystemFill
        setNeedsLayout()
        guard animated, window != nil else { return }
        UIView.animate(withDuration: 0.25, delay: 0, options: [.beginFromCurrentState, .curveEaseInOut]) { self.layoutIfNeeded() }
    }

    override func layoutSubviews() {
        super.layoutSubviews()
        layer.cornerRadius = bounds.height / 2
        let widths = Self.widths(segments.map { $0.value }, in: bounds.width)
        var x: CGFloat = 0
        for (i, v) in pieces.enumerated() {
            let w = i < widths.count ? widths[i] : 0
            v.frame = CGRect(x: x, y: 0, width: w, height: bounds.height)
            if w > 0 { x += w + Self.gap }
        }
    }

    /// The segments' widths in `width` points: in proportion to their values, the gaps between those that are not
    /// zero left out, and none of those under `minWidth` (what that adds is taken from the wider ones, in proportion).
    static func widths(_ values: [Double], in width: CGFloat) -> [CGFloat] {
        let v = values.map { max(0, $0) }
        let shown = v.filter { $0 > 0 }.count
        let total = v.reduce(0, +)
        guard shown > 0, total > 0, width > 0 else { return v.map { _ in 0 } }
        let room = max(0, width - gap * CGFloat(shown - 1))
        var w = v.map { CGFloat($0 / total) * room }
        let small = w.indices.filter { v[$0] > 0 && w[$0] < minWidth }
        guard !small.isEmpty else { return w }
        let need = small.reduce(CGFloat(0)) { $0 + (minWidth - w[$1]) }
        let wide = w.indices.filter { v[$0] > 0 && w[$0] >= minWidth }
        let spare = wide.reduce(CGFloat(0)) { $0 + (w[$1] - minWidth) }
        for i in small { w[i] = minWidth }
        if spare > 0 { for i in wide { w[i] -= min(need, spare) * (w[i] - minWidth) / spare } }
        return w
    }
}

// MARK: - Preview hosts

extension StorageSnapshot {
    /// BD2UI_PREVIEW_STORAGE=sample (tools/ui_preview.sh --storage sample): the preview hosts have no game, so the loader
    /// never makes a cache file, and the storage bar, the sizes and Clear Unused Cache would show none. Made-up ones
    /// stand in, the same on every run: four mods in five get a file of their own, a quarter to a half of their folder's
    /// size, and one more file has no user any more (what a deleted mod left). Without the switch: `s` as it is.
    static func previewCache(_ s: StorageSnapshot) -> StorageSnapshot {
        guard ProcessInfo.processInfo.environment["BD2UI_PREVIEW_STORAGE"] == "sample" else { return s }
        var cache = s.cache
        var mods: [String: Mod] = [:]
        for (rel, m) in s.mods.sorted(by: { $0.key < $1.key }) {
            let h = rel.unicodeScalars.reduce(7) { ($0 &* 31 &+ Int($1.value)) & 0xFFFFFF }
            guard h % 5 != 0, m.bytes > 0 else {
                mods[rel] = m
                continue
            }
            let bytes = m.bytes * Int64(25 + h % 26) / 100
            cache.append(CacheFile(bytes: bytes, users: 1))
            mods[rel] = Mod(bytes: m.bytes, files: m.files, cacheBytes: m.cacheBytes + bytes, cache: m.cache + [cache.count - 1])
        }
        cache.append(CacheFile(bytes: 48 << 20, users: 0))
        return StorageSnapshot(mods: mods, cache: cache)
    }
}
