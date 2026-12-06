// ModsViewController.swift — the Mods tab, in two views chosen with the segmented control in the title (as the Phone
// app's All / Missed): Types (the default) and Folders. The choice is remembered (`ui.mods_view`).
//
// Types: one row per TARGET (the Spine asset / scene prefab a mod replaces, e.g.
// char000101, cutscene_char003604, illust_dating13, specialillust71), sectioned by type. A row shows the character
// and costume, the kind, how many variants (mod folders) exist, which one is in use (or Off) and its preview images.
// Its tag says Error or File issue, else Compat when the version in use was made for an older game version
// (ModEntry.compat; the filter menu can show only those). Tapping the preview opens it full size; tapping anywhere else opens the variant chooser (TargetViewController).
// Search covers target ids, character/costume names (all languages) and variant folder names; the filter menu
// narrows by state and type. One mod per target can be on (core 0.5.1), so a row never has several "on".
//
// Folders: the mods folder as Finder's list view shows nested folders, in one outline (ModTree.swift): a folder row
// (disclosure chevron, folder glyph, name, how many mods lie below it and, in green before that, how many of them are
// in use, when any is) opens or closes in place, and its content
// follows one level further in: its folders first, then its own mods under one quiet heading per mod type. Mods lying
// directly in mods/ come the same way at the top level, after the top-level folders. A mod row is the chooser's
// version row (VersionRow, TargetViewController.swift: tap = use this version, the same swipes and context menu), its
// first line naming the character and costume instead of the folder. Open folders are remembered
// (`ui.mods_open_folders`, paths below mods/; all closed at first). Search (target, character and costume names in
// every language, kind, the mod's path) and the filter menu (state and type, per mod) narrow the mods; while either is
// active every folder with a match shows open with the count of what matched, without changing the remembered ones (a
// folder closed then is open again when the search or filter changes). Opening or closing a folder animates when it
// adds or removes at most `outlineAnimationRows` rows and the outline then has at most `outlineAnimationLimit`;
// everything else applies without animation, as in the Types view. Folders may be nested any number deep, so the
// lines move in for a quarter of the list's width at most (`outlineLevels`) and stay there for deeper folders.
//
// Both views: pull to refresh rescans the mods folder, which also starts the duplicate check (ModHashes, the row
// below); the loader notice, "Unable to Load", the Duplicate Mods row and the empty states head the page alike.
//
// Bar: Edit on the left (Types only); Import ("+") and the filter menu on the right; the dock's × closes the panel. Edit
// mode (multi-select, FormViewController.setMultiSelect) picks target rows only: Select All / Deselect All on the left (all
// rows shown by the search and filter), Done on the right, the count as the title (in place of the view switch), and a
// toolbar with Turn On, Turn Off
// (no confirmation; ModStore.setTargets) and Delete (one confirmation, every variant of the picked targets:
// ModStore.delete(targets:)). Picks survive searching and filtering (the actions cover rows hidden by them too); every
// action ends edit mode, and so does switching views.
//
// Row view models (FormRow) are computed once per store change, for the view on screen (the other view's when it is
// chosen); filtering only picks rows, so typing in the search field never touches the character database or the file
// system.
//
// "Unable to Load" (top section, below the loader notice when there is one; hidden when empty): ModStore.unusable,
// what the loader cannot use in mods/ (files directly in it: archives that failed to unpack, a .modfile, stray files;
// and folders without a mod wherever they lie, named by their path below mods/), each with its reason and a Delete
// button (one confirmation, then ModStore.deleteUnusable: removes that file or folder and rescans). Rebuilt on every rescan (`.unusable`); the search
// narrows it by name, the Errors filter keeps it, the other filters hide it.
//
// "Duplicate Mods · N sets" (own section right after it, only while the hash cache knows at least one set of identical
// installed mods; ModHashes) opens DuplicatesViewController.
// The list has no section index (the A–Z column stays on the Characters tab).
import UIKit

final class ModsViewController: FormViewController {
    /// The page's two views (the segmented control in the title).
    private enum ViewMode: String { case types, folders }

    private let store = ModStore.shared
    /// The view on screen, and the one `ui.mods_view` remembers (a preview route shows another without changing it).
    private var mode: ViewMode
    private var savedMode: ViewMode
    private lazy var viewSwitch: UISegmentedControl = {
        let s = UISegmentedControl(items: [L.modsViewTypes.s, L.modsViewFolders.s])
        s.selectedSegmentIndex = mode == .folders ? 1 : 0
        s.addAction(UIAction { [weak self, weak s] _ in
            guard let self = self, let s = s else { return }
            self.setMode(s.selectedSegmentIndex == 1 ? .folders : .types, remember: true)
        }, for: .valueChanged)
        return s
    }()
    private var query = ""
    private var stateFilter = ModStateFilter.all
    private var typeFilter: ModType?
    private var items: [Item] = []
    private var dirty = true
    private var filterItem: UIBarButtonItem!
    private var addItem: UIBarButtonItem!
    private var editItem: UIBarButtonItem!
    private var refresher: UIRefreshControl!
    /// Edit mode's picks, as target names (kept while the search or filter hides their rows).
    private var picked = Set<String>()
    private lazy var selectAllItem = UIBarButtonItem(title: L.selectAll.s, style: .plain, target: self, action: #selector(selectAllTapped))
    private lazy var doneItem = UIBarButtonItem(title: L.done.s, style: .done, target: self, action: #selector(finishEditing))
    private lazy var turnOnItem = UIBarButtonItem(title: L.turnOn.s, style: .plain, target: self, action: #selector(turnOnPicked))
    private lazy var turnOffItem = UIBarButtonItem(title: L.turnOff.s, style: .plain, target: self, action: #selector(turnOffPicked))
    private lazy var deleteItem: UIBarButtonItem = {
        let b = UIBarButtonItem(title: L.delete.s, style: .plain, target: self, action: #selector(deletePicked))
        b.tintColor = .systemRed
        return b
    }()
    /// Sets of identical installed mods the hash cache knows (recounted on `.hashes` / `.mods`).
    private var duplicateSets = 0

    private struct Item {
        let name: String
        let type: ModType
        let hasEnabled: Bool
        let problem: Bool
        /// The version in use is made for an older game version (the Compat filter; the row's tag unless it has an error).
        let compat: Bool
        let haystack: String
        let sortKey: String
        var row: FormRow
        /// The costume, when the target is known; its portrait stands in for a missing preview (CharIcons).
        let costume: Costume?
        var hasArt: Bool
    }
    /// Position in CharIcons' deliveries (`arrived(since:)`).
    private var iconCursor = 0
    /// items' index by row id.
    private var itemIndex: [String: Int] = [:]

    /// One mod folder of the Folders view.
    private struct ModItem {
        let mod: ModEntry
        let type: ModType
        /// Its state line shows a load error or file issues (the Errors filter).
        let problem: Bool
        let haystack: String
        var row: FormRow
        let costume: Costume?
        var hasArt: Bool
    }
    private var modItems: [ModItem] = []
    /// modItems' index by row id.
    private var modIndex: [String: Int] = [:]
    /// Every mod as a folder tree (of modItems' indices): the outline without a search or filter.
    private var folderTree = ModFolder<Int>.tree(of: [Int]()) { _ in "" }
    /// The row models of each view are built when it is shown after a store change.
    private var typesStale = true
    private var foldersStale = true
    /// The Folders view's open folders (`ui.mods_open_folders`), by path below mods/.
    private var openFolders: Set<String>
    /// Folders closed by hand while a search or filter shows every folder open (forgotten when either changes).
    private var closedWhileFiltering = Set<String>()
    /// The preview route `mods#folders-open`: every folder shown open, nothing remembered.
    private var previewAllOpen = false
    /// Rows of the outline as last applied (how many a folder's opening or closing adds or removes).
    private var outlineRowCount = 0
    /// The deepest level the outline's lines move in to, for the width it was last built at (outlineLevels(width:)).
    private var outlineLevels = 4
    /// Opening or closing a folder animates when it adds or removes at most this many rows (about two screens of the
    /// outline: the table animates the rows on screen and places the others at once)...
    private static let outlineAnimationRows = 120
    /// ...and the outline then has at most this many (the diff of a longer one is felt).
    private static let outlineAnimationLimit = 600

    init() {
        let saved: ViewMode = Prefs.string(UIPrefs.modsView) == ViewMode.folders.rawValue ? .folders : .types
        savedMode = saved
        mode = saved
        openFolders = Self.loadOpenFolders()
        super.init(style: .insetGrouped, searchPlaceholder: L.modsSearchPlaceholder.s)
        title = L.tabMods.s
        animationLimit = 0   // long list: structure changes apply without animation (the outline's folders: see apply)
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    override func viewDidLoad() {
        super.viewDidLoad()
        addItem = UIBarButtonItem(image: UIImage(systemName: "plus"), style: .plain, target: self, action: #selector(openImport))
        addItem.accessibilityLabel = L.importMods.s
        filterItem = UIBarButtonItem(title: L.filter.s, image: UIImage(systemName: "line.3.horizontal.decrease.circle"), primaryAction: nil, menu: nil)
        filterItem.accessibilityLabel = L.filter.s
        editItem = UIBarButtonItem(title: L.edit.s, style: .plain, target: self, action: #selector(startEditing))
        setBarItems()
        updateFilterItem()

        // a rescan also starts the duplicate check (ModStore.rescan -> ModHashes.refresh)
        refresher = UIRefreshControl()
        // what the pull does, under the spinner
        refresher.attributedTitle = NSAttributedString(string: L.pullToRescan.s, attributes: [
            .font: UIFont.preferredFont(forTextStyle: .footnote), .foregroundColor: UIColor.secondaryLabel])
        refresher.addAction(UIAction { [weak self] _ in
            ThumbnailLoader.shared.invalidate()
            self?.store.rescan()
            self?.tableView.refreshControl?.endRefreshing()
        }, for: .valueChanged)
        tableView.refreshControl = refresher

        store.observe(self) { [weak self] c in
            guard let self = self else { return }
            let sets = c.intersection([.hashes, .mods]).isEmpty ? self.duplicateSets : ModHashes.shared.duplicateGroups().count
            let setsChanged = sets != self.duplicateSets
            self.duplicateSets = sets
            if c.contains(.icons) { self.refreshIcons() }
            if !c.intersection([.mods, .issues, .characters]).isEmpty || (setsChanged && !self.isOnScreen) {
                self.dirty = true
                if self.isOnScreen { self.reload() }
            } else if !c.intersection([.status, .unusable]).isEmpty || setsChanged, self.isOnScreen {
                self.apply()   // only the loader notice, "Unable to Load" and the duplicates row depend on them
            }
        }
        duplicateSets = ModHashes.shared.duplicateGroups().count
        reload()
    }

    override func viewWillAppear(_ animated: Bool) {
        super.viewWillAppear(animated)
        if dirty { reload() }
    }

    override func viewWillDisappear(_ animated: Bool) {
        super.viewWillDisappear(animated)
        finishEditing()   // another tab or a pushed page: edit mode and its toolbar end here
    }

    // ---- view models ----

    private func reload() {
        dirty = false
        typesStale = true
        foldersStale = true
        rebuildShown()
        apply()
    }

    /// Builds the row models of the view on screen when they are older than the store.
    private func rebuildShown() {
        switch mode {
        case .types:
            guard typesStale else { return }
            typesStale = false
            rebuildItems()
        case .folders:
            guard foldersStale else { return }
            foldersStale = false
            rebuildModItems()
        }
    }

    private func rebuildItems() {
        let lang = store.language
        let cat = store.catalog
        var out: [Item] = []
        out.reserveCapacity(cat.names.count)
        let small = UIFont.preferredFont(forTextStyle: .footnote)
        let secondary: [NSAttributedString.Key: Any] = [.font: small, .foregroundColor: UIColor.secondaryLabel]
        for name in cat.names {
            guard let vs = cat.variants[name], let firstVariant = vs.first else { continue }
            let inUse = vs.first { $0.isActive } ?? vs.first { $0.enabled }
            let shown = inUse ?? firstVariant
            let type = shown.target.type
            let costume = store.characters.character(for: shown.target)
            let title = costume?.displayName(lang) ?? name
            let failed = vs.contains { $0.failed }
            let fileIssues = vs.contains { $0.enabled && !store.issues(for: $0).isEmpty }
            let problem = failed || fileIssues
            // only the version the core applies: a switched-off or shadowed compat variant changes nothing in the game
            let compat = vs.first { $0.isActive }?.compat ?? false

            // the target id stays out (the chooser and the search have it): kind and versions only
            let line1 = [shown.kindLabel, L.variantCount.n(vs.count)]
            let sub = NSMutableAttributedString(string: line1.joined(separator: " · ") + "\n", attributes: secondary)
            let stateText: String
            if let a = inUse {
                sub.append(symbolText("checkmark.circle.fill", color: Palette.ok, font: small))
                sub.append(NSAttributedString(string: " " + a.displayName,
                                              attributes: [.font: small, .foregroundColor: UIColor.label]))
                stateText = L.inUseAX.f(a.displayName)
            } else {
                sub.append(symbolText("circle.slash", color: .secondaryLabel, font: small))
                sub.append(NSAttributedString(string: " " + L.offOriginalArt.s, attributes: secondary))
                stateText = L.off.s
            }

            var r = FormRow(id: "t:" + name, title: title, style: .subtitle)
            r.attributedSubtitle = sub
            r.subtitleLines = 0   // wraps (edit mode's circles take width) rather than hiding the state line
            r.titleLines = 2
            r.symbol = type.symbol
            r.tile = type.color
            r.tileSide = 36
            let art = costume.flatMap { CharIcons.shared.image(for: $0) }
            if let a = art {   // the portrait in place of the type tile, until (unless) the folder's preview loads
                r.image = a
                r.imageSide = CharIcons.cardSide
            }
            let folder = shown.folder
            r.thumb = ThumbSpec(folder: folder, height: 48)
            r.thumbTap = { [weak self] i in self?.openPreview(folder, index: i) }
            if failed {
                r.accessory = .badge(L.badgeError.s, Palette.bad, chevron: true)
            } else if fileIssues {
                r.accessory = .badge(L.badgeFileIssue.s, Palette.bad, chevron: true)
            } else if compat {
                r.accessory = .badge(L.badgeCompat.s, ModCompat.color, chevron: true)
            } else {
                r.accessory = .disclosure
            }
            r.accessibilityLabel = [title, line1.joined(separator: ", "), stateText, problem ? L.needsAttention.s : nil]
                .compactMap { $0 }.joined(separator: ", ")
            r.action = { [weak self] in self?.openTarget(name) }
            r.menu = { [weak self] in self?.targetMenu(name) }
            r.selectable = true
            r.leadingSwipe = { [weak self] in self?.leadingSwipe(name) ?? [] }
            r.trailingSwipe = { [weak self] in self?.trailingSwipe(name) ?? [] }

            var hay = [name, title, shown.kindLabel]
            if let c = costume {
                hay += [c.character, c.costume] + Array(c.characterNames.values) + Array(c.costumeNames.values)
            }
            hay += vs.map { $0.rel }
            let haystack = hay.joined(separator: "\n").precomposedStringWithCanonicalMapping.lowercased()
            let sortKey = (costume == nil ? "1" : "0") + title
            out.append(Item(name: name, type: type, hasEnabled: inUse != nil, problem: problem, compat: compat,
                            haystack: haystack, sortKey: sortKey, row: r, costume: costume, hasArt: art != nil))
        }
        out.sort { $0.sortKey.localizedStandardCompare($1.sortKey) == .orderedAscending }
        items = out
        itemIndex = Dictionary(uniqueKeysWithValues: out.enumerated().map { ("t:" + $0.element.name, $0.offset) })
    }

    /// The Folders view's mod rows (one per mod folder) and the folder tree they hang in.
    private func rebuildModItems() {
        let lang = store.language
        var out: [ModItem] = []
        out.reserveCapacity(store.mods.count)
        for m in store.mods {
            let costume = store.characters.character(for: m.target)
            let art = costume.flatMap { CharIcons.shared.image(for: $0) }
            let what = costume?.displayName(lang) ?? m.name
            let row = VersionRow.make(m, place: .target(what), portrait: art, page: self)
            var hay = [m.name, what, m.kindLabel, m.rel]
            if let c = costume {
                hay += [c.character, c.costume] + Array(c.characterNames.values) + Array(c.costumeNames.values)
            }
            let haystack = hay.joined(separator: "\n").precomposedStringWithCanonicalMapping.lowercased()
            // as the row's state line shows it: a load error or file issues, in use or not
            let problem = m.failed || !store.issues(for: m).isEmpty
            out.append(ModItem(mod: m, type: m.target.type, problem: problem, haystack: haystack, row: row,
                               costume: costume, hasArt: art != nil))
        }
        modItems = out
        modIndex = Dictionary(out.enumerated().map { ("v:" + $0.element.mod.rel, $0.offset) }, uniquingKeysWith: { a, _ in a })
        folderTree = ModFolder.tree(of: Array(out.indices), inUse: { out[$0].mod.isActive }) { out[$0].mod.rel }
    }

    /// A row about to show: ask the game for its costume's portrait, unless the folder's preview is already known.
    override func willDisplayRow(_ id: String) {
        let costume: Costume?, spec: ThumbSpec?
        if let i = itemIndex[id], i < items.count, !items[i].hasArt {
            (costume, spec) = (items[i].costume, items[i].row.thumb)
        } else if let i = modIndex[id], i < modItems.count, !modItems[i].hasArt {
            (costume, spec) = (modItems[i].costume, modItems[i].row.thumb)
        } else {
            return
        }
        guard let c = costume, let spec = spec else { return }
        if case .image = ThumbnailLoader.shared.cached(ThumbnailLoader.key(spec, scale: max(2, traitCollection.displayScale))) { return }
        if CharIcons.shared.request(c) { refreshIcons() }
    }

    /// Portraits delivered since the rows were built: those rows get them (same ids: visible cells re-configured in place).
    private func refreshIcons() {
        let keys = CharIcons.shared.arrived(since: &iconCursor)
        guard !keys.isEmpty else { return }
        var changed = false
        for i in items.indices where !items[i].hasArt {
            guard let c = items[i].costume, let key = CharIcons.key(c), keys.contains(key),
                  let img = CharIcons.shared.image(for: c) else { continue }
            items[i].row.image = img
            items[i].row.imageSide = CharIcons.cardSide
            items[i].hasArt = true
            changed = true
        }
        for i in modItems.indices where !modItems[i].hasArt {
            guard let c = modItems[i].costume, let key = CharIcons.key(c), keys.contains(key),
                  let img = CharIcons.shared.image(for: c) else { continue }
            modItems[i].row.image = img
            modItems[i].row.imageSide = CharIcons.cardSide
            modItems[i].hasArt = true
            changed = true
        }
        guard changed else { return }
        if isOnScreen { apply() } else { dirty = true }
    }

    private func symbolText(_ name: String, color: UIColor, font: UIFont) -> NSAttributedString {
        let cfg = UIImage.SymbolConfiguration(font: font, scale: .small)
        guard let img = UIImage(systemName: name, withConfiguration: cfg)?.withTintColor(color, renderingMode: .alwaysOriginal) else {
            return NSAttributedString(string: "")
        }
        return NSAttributedString(attachment: NSTextAttachment(image: img))
    }

    private var filterActive: Bool { stateFilter != .all || typeFilter != nil }

    /// The search text as the haystacks hold theirs.
    private var normalizedQuery: String {
        query.trimmingCharacters(in: .whitespaces).precomposedStringWithCanonicalMapping.lowercased()
    }

    /// `animateToggle`: a folder of the outline was opened or closed (when that animates: see the file header).
    private func apply(animateToggle: Bool = false) {
        let q = normalizedQuery
        var shown = 0
        var sections: [FormSection] = []
        let st = store.state
        if st.isProblem {
            var r = FormRow(id: "notice", title: st.title, style: .subtitle)
            r.subtitle = st.message
            r.titleFont = UIFont.preferredFont(forTextStyle: .headline)
            r.symbol = st.symbol
            r.symbolColor = st.color
            var rows = [r]
            if st == .paused {
                var b = FormRow(id: "resume", title: L.resumeMods.s, style: .button)
                b.action = { [weak self] in self?.store.setPaused(false) }
                rows.append(b)
            }
            sections.append(FormSection(id: "notice", rows: rows))
        }
        // above every mod section; only the loader notice (one row, when the loader itself has a problem) is higher
        if let u = unusableSection(query: q) {
            sections.append(u)
            shown += u.rows.count
        }
        if duplicateSets > 0, q.isEmpty, typeFilter == nil, stateFilter == .all || stateFilter == .problems {
            var r = FormRow(id: "duplicates", title: L.duplicateMods.s, style: .value)
            r.value = L.duplicateSetCount.n(duplicateSets)
            r.symbol = "doc.on.doc"
            r.symbolColor = Palette.warn
            r.accessory = .disclosure
            r.accessibilityLabel = L.duplicateMods.s + ", " + L.duplicateSetCount.n(duplicateSets)
            r.action = { [weak self] in self?.openDuplicates(check: false) }
            sections.append(FormSection(id: "duplicates", rows: [r]))
            shown += 1
        }
        var animate = false
        switch mode {
        case .types:
            let (body, n) = typeSections(query: q)
            sections += body
            shown += n
            animationLimit = 0
        case .folders:
            let (body, n) = outlineSections(query: q)
            sections += body
            shown += n
            let rows = body.reduce(0) { $0 + $1.rows.count }
            animate = animateToggle && abs(rows - outlineRowCount) <= Self.outlineAnimationRows
            outlineRowCount = rows
            animationLimit = Self.outlineAnimationLimit
        }
        setSections(sections, animated: animate)
        if multiSelecting {
            picked.formIntersection(items.map(\.name))   // targets that are gone
            setSelected(Set(picked.map { "t:" + $0 }))
            updateEditingBar()
        }

        if store.mods.isEmpty && shown == 0 {
            setEmptyState(EmptyState(symbol: "square.stack.3d.up.slash", title: L.noModsTitle.s,
                                     message: L.noModsMessage.f(L.modsFolderLink.s),
                                     buttonTitle: L.importMods.s, action: { [weak self] in self?.openImport() },
                                     link: FormLink(text: L.modsFolderLink.s) {
                                         if ModStore.isMac { ModStore.shared.revealInFinder(Core.modsDir) } else { ModStore.shared.openInFiles(Core.modsDir) }
                                     }))
        } else if shown == 0 {
            setEmptyState(EmptyState(symbol: "magnifyingglass", title: L.noResults.s,
                                     message: mode == .folders ? (filterActive ? L.noModsFiltered.s : L.noModsQuery.f(query))
                                                               : (filterActive ? L.noResultsFiltered.s : L.noResultsQuery.f(query)),
                                     buttonTitle: filterActive ? L.clearFilters.s : nil,
                                     action: { [weak self] in self?.setFilters(state: .all, type: nil) }))
        } else {
            setEmptyState(nil)
        }
    }

    /// The Types view: a section per mod type with the target rows the search and filter keep, and how many.
    private func typeSections(query q: String) -> ([FormSection], Int) {
        var byType: [ModType: [FormRow]] = [:]
        var shown = 0
        for it in items {
            if let t = typeFilter, it.type != t { continue }
            switch stateFilter {
            case .all: break
            case .enabled: if !it.hasEnabled { continue }
            case .off: if it.hasEnabled { continue }
            case .problems: if !it.problem { continue }
            case .compat: if !it.compat { continue }
            }
            if !q.isEmpty && !it.haystack.contains(q) { continue }
            byType[it.type, default: []].append(it.row)
            shown += 1
        }
        var sections: [FormSection] = []
        for t in ModType.allCases {
            guard let rows = byType[t], !rows.isEmpty else { continue }
            sections.append(FormSection(id: "type:" + t.rawValue, header: "\(t.label) · \(rows.count)", rows: rows))
        }
        return (sections, shown)
    }

    // ---- the Folders view ----

    /// A search or filter (or the preview route) shows every folder open.
    private var showsAllOpen: Bool { previewAllOpen || filterActive || !normalizedQuery.isEmpty }

    /// The Folders view: one section, the outline of the mods the search and filter keep, and how many.
    private func outlineSections(query q: String) -> ([FormSection], Int) {
        let filtering = filterActive || !q.isEmpty
        let root = filtering ? ModFolder.tree(of: modItems.indices.filter { matches(modItems[$0], query: q) },
                                              inUse: { modItems[$0].mod.isActive }) { modItems[$0].mod.rel }
                             : folderTree
        guard root.count > 0 else { return ([], 0) }
        let open = showsAllOpen ? Set(root.allPaths).subtracting(closedWhileFiltering) : openFolders
        let lines = ModOutline.rows(of: root, open: open, groups: ModType.allCases) { modItems[$0].type }
        var rows: [FormRow] = []
        rows.reserveCapacity(lines.count)
        // every line keeps one level for the chevron in front of its symbol, so the mods' previews line up with the
        // folder glyphs beside them, as Finder lines up files with folders. Folders may be nested any number deep: past
        // `outlineLevels` the lines stop moving in, so a mod's name keeps room on a phone.
        outlineLevels = Self.outlineLevels(width: tableView.bounds.width)
        let deepest = outlineLevels
        for line in lines {
            switch line {
            case .folder(let f, let depth, let isOpen):
                var r = FormRow(id: "f:" + f.path, title: f.name, style: .value)
                r.value = "\(f.count)"
                if f.inUse > 0 {   // how many of them are in use, in green before the count
                    let both = NSMutableAttributedString(string: "\(f.inUse)", attributes: [.foregroundColor: Palette.ok])
                    both.append(NSAttributedString(string: "\u{2003}\(f.count)"))
                    r.value = both.string
                    r.attributedValue = both
                }
                r.titleLines = 2
                r.symbol = "folder.fill"
                r.indent = min(depth, deepest) + 1
                r.disclosure = isOpen
                let path = f.path
                r.action = { [weak self] in self?.toggleFolder(path) }
                rows.append(r)
            case .group(let t, let count, let folder, let depth):
                var r = FormRow(id: "g:\(t.rawValue):\(folder)", title: "\(t.label) · \(count)", style: .heading)
                r.indent = min(depth, deepest) + 1
                rows.append(r)
            case .mod(let i, let depth):
                var r = modItems[i].row
                r.indent = min(depth, deepest) + 1
                rows.append(r)
            }
        }
        return ([FormSection(id: "outline", header: "\(L.modsFolder.s) · \(root.count)", rows: rows)], root.count)
    }

    /// How many levels the outline indents at `width`: the indentation takes a quarter of the list at most (four levels
    /// on an iPhone held upright, which is a creator, a month, a pack and its mods; more in a wide window), and never
    /// fewer than four. Deeper lines stay at the last level's indentation.
    private static func outlineLevels(width: CGFloat) -> Int {
        max(4, Int(width / 4 / FormCell.indentStep) - 1)
    }

    /// The list's width changed (rotation, a resized window): the outline indents for the new one.
    override func viewDidLayoutSubviews() {
        super.viewDidLayoutSubviews()
        guard mode == .folders, isOnScreen, Self.outlineLevels(width: tableView.bounds.width) != outlineLevels else { return }
        apply()
    }

    /// The search and filter, per mod folder.
    private func matches(_ it: ModItem, query q: String) -> Bool {
        if let t = typeFilter, it.type != t { return false }
        switch stateFilter {
        case .all: break
        case .enabled: if !it.mod.enabled { return false }
        case .off: if it.mod.enabled { return false }
        case .problems: if !it.problem { return false }
        case .compat: if !it.mod.compat { return false }
        }
        return q.isEmpty || it.haystack.contains(q)
    }

    /// A tap on a folder row: open or close it. While a search or filter shows every folder open, only for as long
    /// as they stay; otherwise remembered.
    private func toggleFolder(_ path: String) {
        if showsAllOpen {
            if closedWhileFiltering.remove(path) == nil { closedWhileFiltering.insert(path) }
        } else {
            if openFolders.remove(path) == nil { openFolders.insert(path) }
            saveOpenFolders()
        }
        apply(animateToggle: true)
    }

    private static func loadOpenFolders() -> Set<String> {
        guard let s = Prefs.string(UIPrefs.modsOpenFolders), let d = s.data(using: .utf8),
              let list = try? JSONSerialization.jsonObject(with: d) as? [String] else { return [] }
        return Set(list)
    }

    /// Saves the open folders that still exist (a folder moved or deleted since is forgotten).
    private func saveOpenFolders() {
        openFolders.formIntersection(folderTree.allPaths)
        guard !openFolders.isEmpty else {
            Prefs.set(UIPrefs.modsOpenFolders, nil)
            return
        }
        guard let d = try? JSONSerialization.data(withJSONObject: openFolders.sorted()),
              let s = String(data: d, encoding: .utf8) else { return }
        Prefs.set(UIPrefs.modsOpenFolders, s)
    }

    /// Shows the Types or the Folders view (the segmented control; `remember`: as the user's choice). Edit mode ends.
    private func setMode(_ m: ViewMode, remember: Bool) {
        if remember {
            savedMode = m
            previewAllOpen = false
            Prefs.set(UIPrefs.modsView, m.rawValue)
        }
        finishEditing()
        let idx = m == .folders ? 1 : 0
        if viewSwitch.selectedSegmentIndex != idx { viewSwitch.selectedSegmentIndex = idx }
        guard m != mode else {
            apply()
            return
        }
        mode = m
        rebuildShown()
        setBarItems()
        apply()
        // another list: it starts at its top
        tableView.setContentOffset(CGPoint(x: 0, y: -tableView.adjustedContentInset.top), animated: false)
    }

    /// The preview hosts' routes `mods#folders` and `mods#folders-open`: the Folders view with the remembered open
    /// folders, or with every folder open. Neither view nor folders are remembered.
    func previewFolders(allOpen: Bool) {
        previewAllOpen = allOpen
        closedWhileFiltering = []
        setMode(.folders, remember: false)
    }

    /// Any other preview route to the Mods tab: the view the page remembers, as the user left it.
    func endPreview() {
        guard previewAllOpen || mode != savedMode else { return }
        previewAllOpen = false
        setMode(savedMode, remember: false)
    }

    // ---- "Unable to Load" ----

    private func unusableSection(query q: String) -> FormSection? {
        guard typeFilter == nil, stateFilter == .all || stateFilter == .problems else { return nil }
        let items = store.unusable.filter { q.isEmpty || $0.name.precomposedStringWithCanonicalMapping.lowercased().contains(q) }
        guard !items.isEmpty else { return nil }
        let rows = items.map { item -> FormRow in
            let name = item.name
            var r = FormRow(id: "unusable:" + name, title: name, style: .subtitle)
            r.subtitle = item.reason
            r.valueColor = .secondaryLabel
            r.subtitleLines = 0
            r.titleLines = 2
            r.symbol = item.symbol
            r.symbolColor = Palette.warn
            r.accessory = .button(L.delete.s, Palette.bad, label: L.deleteNamed.f(name)) { [weak self] in
                self?.confirmDeleteUnusable(name)
            }
            r.accessibilityLabel = name + ", " + item.reason
            r.trailingSwipe = { [weak self] in
                [swipe(L.delete.s, symbol: "trash", color: Palette.bad) { self?.confirmDeleteUnusable(name) }]
            }
            r.menu = { [weak self] in self?.unusableMenu(name) }
            return r
        }
        return FormSection(id: "unusable", header: "\(L.unusableHeader.s) · \(rows.count)", footer: L.unusableFooter.s,
                           rows: rows)
    }

    private func unusableMenu(_ name: String) -> UIMenu? {
        var items: [UIMenuElement] = [
            UIAction(title: L.copyNamePlain.s, image: UIImage(systemName: "doc.on.doc")) { _ in
                ModStore.shared.copy(name)
            },
        ]
        if ModStore.isMac {
            let path = (Core.modsDir as NSString).appendingPathComponent(name)
            items.append(UIAction(title: L.showInFinder.s, image: UIImage(systemName: "folder")) { _ in
                ModStore.shared.revealInFinder(path)
            })
        }
        items.append(UIAction(title: L.deleteEllipsis.s, image: UIImage(systemName: "trash"), attributes: .destructive) { [weak self] _ in
            self?.confirmDeleteUnusable(name)
        })
        return UIMenu(title: name, children: items)
    }

    private func confirmDeleteUnusable(_ name: String) {
        guard let item = store.unusable.first(where: { $0.name == name }) else { return }
        Alerts.confirm(self, title: L.deleteTitle.f(name),
                       message: item.isFolder ? L.unusableDeleteFolderMessage.f(name) : L.unusableDeleteFileMessage.f(name),
                       choices: [.init(L.delete.s, .destructive) { ModStore.shared.deleteUnusable(name) }])
    }

    override func searchTextChanged(_ text: String) {
        query = text
        closedWhileFiltering = []
        apply()
        if tableView.numberOfSections > 0, tableView.numberOfRows(inSection: 0) > 0 {
            tableView.scrollToRow(at: IndexPath(row: 0, section: 0), at: .top, animated: false)
        }
    }

    // ---- filter / more menus (rebuilt whenever the selection changes, so .state is always current) ----

    private func setFilters(state: ModStateFilter, type: ModType?) {
        stateFilter = state
        typeFilter = type
        closedWhileFiltering = []
        updateFilterItem()
        apply()
    }

    private func updateFilterItem() {
        filterItem.image = UIImage(systemName: filterActive ? "line.3.horizontal.decrease.circle.fill" : "line.3.horizontal.decrease.circle")
        filterItem.accessibilityValue = filterActive
            ? [stateFilter == .all ? nil : stateFilter.label, typeFilter?.label].compactMap { $0 }.joined(separator: ", ")
            : L.filterAll.s
        filterItem.menu = makeFilterMenu()
    }

    private func makeFilterMenu() -> UIMenu {
        let show = ModStateFilter.allCases.map { f -> UIAction in
            let a = UIAction(title: f.label, image: UIImage(systemName: f.symbol)) { [weak self] _ in
                guard let self = self else { return }
                self.setFilters(state: f, type: self.typeFilter)
            }
            a.state = f == stateFilter ? .on : .off
            return a
        }
        var types: [UIAction] = []
        let all = UIAction(title: L.allTypes.s, image: UIImage(systemName: "square.grid.2x2")) { [weak self] _ in
            guard let self = self else { return }
            self.setFilters(state: self.stateFilter, type: nil)
        }
        all.state = typeFilter == nil ? .on : .off
        types.append(all)
        for t in ModType.allCases {
            let a = UIAction(title: t.label, image: UIImage(systemName: t.symbol)) { [weak self] _ in
                guard let self = self else { return }
                self.setFilters(state: self.stateFilter, type: t)
            }
            a.state = typeFilter == t ? .on : .off
            types.append(a)
        }
        var children: [UIMenuElement] = [
            UIMenu(title: L.menuShow.s, options: .displayInline, children: show),
            UIMenu(title: L.menuType.s, options: .displayInline, children: types),
        ]
        if filterActive {
            children.append(UIAction(title: L.clearFilters.s, image: UIImage(systemName: "xmark.circle")) { [weak self] _ in
                self?.setFilters(state: .all, type: nil)
            })
        }
        return UIMenu(title: "", children: children)
    }

    // ---- edit mode ----

    /// In edit mode the title says what is picked, so the view switch gives way to it.
    private func setBarItems() {
        if multiSelecting {
            navigationItem.titleView = nil
            navigationItem.leftBarButtonItem = selectAllItem
            navigationItem.rightBarButtonItems = [doneItem]
        } else {
            navigationItem.titleView = viewSwitch
            navigationItem.leftBarButtonItem = mode == .types ? editItem : nil
            navigationItem.rightBarButtonItems = [addItem, filterItem]
        }
    }

    @objc private func startEditing() {
        guard !multiSelecting, mode == .types else { return }
        picked = []
        setMultiSelect(true, animated: true)
        tableView.refreshControl = nil
        setBarItems()
        let flex = UIBarButtonItem(barButtonSystemItem: .flexibleSpace, target: nil, action: nil)
        toolbarItems = [turnOnItem, flex, turnOffItem, flex, deleteItem]
        navigationController?.setToolbarHidden(false, animated: true)
        updateEditingBar()
    }

    /// The preview hosts' route `mods#edit`: edit mode (in the Types view) with the first `n` rows picked.
    func previewEditMode(picking n: Int) {
        previewAllOpen = false
        if mode != .types { setMode(.types, remember: false) }
        startEditing()
        picked = Set(shownTargets.prefix(n))
        setSelected(Set(picked.map { "t:" + $0 }))
        updateEditingBar()
    }

    @objc private func finishEditing() {
        guard multiSelecting else { return }
        picked = []
        setMultiSelect(false, animated: true)
        tableView.refreshControl = refresher
        navigationItem.title = L.tabMods.s
        setBarItems()
        navigationController?.setToolbarHidden(true, animated: true)
        toolbarItems = nil
    }

    /// The target names of the rows the search and filter show now.
    private var shownTargets: [String] {
        sections.flatMap { $0.rows }.filter { $0.selectable }.map { String($0.id.dropFirst(2)) }
    }

    override func multiSelectionChanged() {
        let inTable = Set(selectedRowIDs.map { String($0.dropFirst(2)) })
        picked = picked.subtracting(shownTargets).union(inTable)
        updateEditingBar()
    }

    private func updateEditingBar() {
        navigationItem.title = picked.isEmpty ? L.selectMods.s : L.selectedCount.n(picked.count)
        let shown = shownTargets
        let all = !shown.isEmpty && shown.allSatisfy { picked.contains($0) }
        selectAllItem.title = all ? L.deselectAll.s : L.selectAll.s
        selectAllItem.isEnabled = !shown.isEmpty || !picked.isEmpty
        for b in [turnOnItem, turnOffItem, deleteItem] { b.isEnabled = !picked.isEmpty }
    }

    @objc private func selectAllTapped() {
        let shown = shownTargets
        if !shown.isEmpty && shown.allSatisfy({ picked.contains($0) }) {
            picked = []
        } else {
            picked.formUnion(shown)
        }
        setSelected(Set(picked.map { "t:" + $0 }))
        updateEditingBar()
    }

    @objc private func turnOnPicked() {
        let names = Array(picked)
        finishEditing()
        store.setTargets(names, on: true)
    }

    @objc private func turnOffPicked() {
        let names = Array(picked)
        finishEditing()
        store.setTargets(names, on: false)
    }

    @objc private func deletePicked() {
        let names = Array(picked)
        guard !names.isEmpty else { return }
        let folders = names.reduce(0) { $0 + store.variants(of: $1).count }
        Alerts.confirm(self, title: L.deleteTargetsTitle.n(names.count), message: L.deleteTargetsMessage.n(folders),
                       choices: [.init(L.delete.s, .destructive) { [weak self] in
                           self?.finishEditing()
                           ModStore.shared.delete(targets: names)
                       }])
    }

    // ---- row actions ----

    @objc private func openImport() {
        navigationController?.pushViewController(ImportViewController(), animated: true)
    }

    private func openDuplicates(check: Bool) {
        navigationController?.pushViewController(DuplicatesViewController(check: check), animated: true)
    }

    private func openTarget(_ name: String) {
        navigationController?.pushViewController(TargetViewController(scope: .target(name)), animated: true)
    }

    private func openPreview(_ folder: String, index: Int) {
        guard let vc = ImageViewerController.preview(in: folder, index: index) else { return }
        navigationController?.pushViewController(vc, animated: true)
    }

    private func targetMenu(_ name: String) -> UIMenu? {
        let vs = store.variants(of: name)
        guard !vs.isEmpty else { return nil }
        let inUse = vs.first { $0.isActive } ?? vs.first { $0.enabled }
        let choices = vs.map { m -> UIAction in
            let rel = m.rel
            let sub = [m.parentPath, m.compat ? L.badgeCompat.s : nil].compactMap { $0 }.joined(separator: " · ")
            let a = UIAction(title: m.displayName, subtitle: sub.isEmpty ? nil : sub, image: nil) { _ in
                if let cur = ModStore.shared.mods.first(where: { $0.rel == rel }) { ModStore.shared.choose(cur) }
            }
            a.state = m.rel == inUse?.rel ? .on : .off
            return a
        }
        var items: [UIMenuElement] = [
            UIMenu(title: L.useVersion.s, image: UIImage(systemName: "checkmark.circle"), children: choices),
        ]
        if inUse != nil {
            items.append(UIAction(title: L.turnOffOriginal.s, image: UIImage(systemName: "circle.slash")) { _ in
                ModStore.shared.turnOff(target: name)
            })
        }
        items.append(UIAction(title: L.copyTargetName.s, image: UIImage(systemName: "doc.on.doc")) { _ in
            ModStore.shared.copy(name)
        })
        if ModStore.isMac {
            let folder = (inUse ?? vs[0]).folder
            items.append(UIAction(title: L.showInFinder.s, image: UIImage(systemName: "folder")) { _ in
                ModStore.shared.revealInFinder(folder)
            })
        }
        return UIMenu(title: name, children: items)
    }

    private func leadingSwipe(_ name: String) -> [UIContextualAction] {
        let vs = store.variants(of: name)
        guard !vs.contains(where: { $0.enabled }), let first = vs.first else { return [] }
        let rel = first.rel
        return [swipe(L.turnOn.s, symbol: "play.circle", color: Palette.ok) {
            if let m = ModStore.shared.mods.first(where: { $0.rel == rel }) { ModStore.shared.choose(m) }
        }]
    }

    private func trailingSwipe(_ name: String) -> [UIContextualAction] {
        guard store.variants(of: name).contains(where: { $0.enabled }) else { return [] }
        return [swipe(L.off.s, symbol: "circle.slash", color: Palette.warn) { ModStore.shared.turnOff(target: name) }]
    }
}
