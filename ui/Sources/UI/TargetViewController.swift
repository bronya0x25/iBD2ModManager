// TargetViewController.swift — the variant chooser. For one target (from the Mods tab) or for every target of a
// costume (from the Characters tab): a single-selection list per target with "Off" first, then each mod folder
// (preview thumbnails, pack folder, state); the version in use carries the checkmark, and a version made for an older
// game version the Compat tag in front of it. Tapping a version calls
// bd2ml_choose (that folder on, every other variant of the target off, one manager.db write); "Off" switches the
// target off. Tapping a preview opens it full size; the ⓘ button opens the mod's detail page. Tapping the Target row
// copies the target name, and on a costume's page tapping a row of the Names section copies that language's name
// (the toast says "Copied", as every copy does). Each target's section starts with the live preview of the version in use
// (LivePreviewSlot, as on the mod page), under the section's title and above Off and the versions: choosing another
// version swaps it, Off removes it, so versions can be compared without opening each one. Every section's preview runs
// at the same time (one LivePreviewSlot per target; the core draws up to five at once), and they keep running
// while the page is the one on screen (scrolled away or not) until it is popped or a page is pushed over it.
import UIKit

final class TargetViewController: FormViewController {
    enum Scope {
        case target(String)
        case costume(Costume)
    }

    private var scope: Scope
    private let store = ModStore.shared
    /// The target had a mod folder at some time while this page was open (see the empty state).
    private var hadVariants = false
    private var dirty = true
    /// The live preview of each target's version in use, by target name.
    private var previews: [String: LivePreviewSlot] = [:]
    private var pageVisible = false

    init(scope: Scope) {
        self.scope = scope
        super.init(style: .insetGrouped)
        animationLimit = 80
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    override func viewDidLoad() {
        super.viewDidLoad()
        navigationItem.largeTitleDisplayMode = .never
        store.observe(self) { [weak self] c in
            guard let self = self, !c.intersection([.mods, .issues, .seen, .characters]).isEmpty else { return }
            if c.contains(.characters), case .costume(let old) = self.scope,
               let fresh = self.store.characters.character(costumeId: old.ids.first ?? "") {
                self.scope = .costume(fresh)   // the game's data arrived: same costume, merged fields
            }
            self.dirty = true
            if self.isOnScreen { self.reload() }
        }
        reload()
    }

    override func viewWillAppear(_ animated: Bool) {
        super.viewWillAppear(animated)
        if dirty { reload() }
    }

    override func viewDidAppear(_ animated: Bool) {
        super.viewDidAppear(animated)
        pageVisible = true
        previews.values.forEach { $0.setPageVisible(true) }
    }

    /// Did, not will: a swipe back that is only held (and let go) keeps the previews running (owner, 2026-11-08).
    override func viewDidDisappear(_ animated: Bool) {
        super.viewDidDisappear(animated)
        pageVisible = false
        previews.values.forEach { $0.setPageVisible(false) }
    }

    /// The preview slot of target `name` (made on first use).
    private func previewSlot(_ name: String) -> LivePreviewSlot {
        if let s = previews[name] { return s }
        let s = LivePreviewSlot(page: self) { [weak self] in self?.reload() }
        s.setPageVisible(pageVisible)
        previews[name] = s
        return s
    }

    private var targetNames: [String] {
        switch scope {
        case .target(let n): return [n]
        case .costume(let c):
            var names = store.characters.targetNames(for: c)
            for m in store.mods(for: c) where !names.contains(m.name) { names.append(m.name) }
            return names
        }
    }

    private func reload() {
        dirty = false
        let lang = store.language
        let names = targetNames
        switch scope {
        case .target(let n):
            title = store.costume(forTarget: n)?.displayName(lang) ?? n
        case .costume(let c):
            title = c.displayName(lang)
        }
        var sections: [FormSection] = []
        for (name, slot) in previews where !names.contains(name) { slot.close(); previews[name] = nil }   // a target no longer listed
        for name in names {
            sections.append(targetSection(name, single: names.count == 1))
        }
        switch scope {
        case .target(let n): sections.append(aboutSection(n, lang: lang))
        case .costume(let c): sections += costumeSections(c)
        }
        setSections(sections)
        // "No mod folder replaces … any more" is for a target whose mods went away while its page was open. A page
        // opened for a target that never had one (the character button, for a costume the character data lacks)
        // shows its sections, which say what a mod for it needs.
        if case .target(let n) = scope {
            let none = store.variants(of: n).isEmpty
            if !none { hadVariants = true }
            setEmptyState(none && hadVariants ? EmptyState(symbol: "questionmark.folder", title: L.noModsShort.s, message: L.noModReplaces.f(n)) : nil)
        } else {
            setEmptyState(nil)
        }
    }

    private func inUse(of name: String) -> ModEntry? {
        let vs = store.variants(of: name)
        return vs.first { $0.isActive } ?? vs.first { $0.enabled }
    }

    /// The first row of a target's section: the live preview of the version in use. None (and that target's session
    /// closed) when the version in use has nothing to draw (Off, texture-only or rules-only).
    private func previewRow(_ name: String, inUse: ModEntry?) -> FormRow? {
        guard let m = inUse, m.spine else {
            if let s = previews[name] { _ = s.row(for: nil, title: "") }
            return nil
        }
        return previewSlot(name).row(for: m, id: "preview:" + name, title: m.displayName)
    }

    private func targetSection(_ name: String, single: Bool) -> FormSection {
        let vs = store.variants(of: name)
        let type = ModTarget.infer(name).type
        let inUse = self.inUse(of: name)
        let kind = inUse?.kindLabel ?? vs.first?.kindLabel ?? type.label
        let header = "\(name) · \(kind)"
        guard !vs.isEmpty else {
            if let s = previews[name] { _ = s.row(for: nil, title: "") }   // its last mod went: the preview closes
            var r = FormRow(id: "none:" + name, title: L.noModsInstalled.s, style: .subtitle)
            r.subtitle = L.noModsInstalledHint.f(name + ".modfile")
            r.symbol = "doc.on.doc"
            r.symbolColor = .secondaryLabel
            r.titleColor = .secondaryLabel
            r.action = { ModStore.shared.copy(name + ".modfile") }
            return FormSection(id: "t:" + name, header: header, rows: [r])
        }
        let slot = ThumbSpec(folder: "", height: 48).slot
        var rows: [FormRow] = []
        if let p = previewRow(name, inUse: inUse) { rows.append(p) }

        var off = FormRow(id: "off:" + name, title: L.off.s, style: .subtitle)
        off.subtitle = L.originalArt.s
        off.symbol = "circle.slash"
        off.tile = .systemGray
        off.tileSide = 36
        off.imageSlot = slot
        off.accessory = .choice(checked: inUse == nil, detailLabel: "", detail: {})
        off.accessibilityLabel = L.offAX.f(name)
        off.action = { if inUse != nil { ModStore.shared.turnOff(target: name) } }
        rows.append(off)

        let portrait = store.costume(forTarget: name).flatMap { CharIcons.shared.image(for: $0) }
        for m in vs {
            rows.append(VersionRow.make(m, place: .folder, portrait: portrait, page: self))
        }
        let footer: String? = single ? L.targetFooter.s : nil
        return FormSection(id: "t:" + name, header: header, footer: footer, rows: rows)
    }

    private func aboutSection(_ name: String, lang: NameLanguage) -> FormSection {
        var rows: [FormRow] = []
        func info(_ id: String, _ t: String, _ v: String) {
            var r = FormRow(id: "about:" + id, title: t, style: .value)
            r.value = v
            rows.append(r)
        }
        let target = ModTarget.infer(name)
        // tap to copy the name (as Replaces on the mod page)
        var nameRow = FormRow(id: "about:name", title: L.target.s, style: .value)
        nameRow.value = name
        nameRow.action = { ModStore.shared.copy(name) }
        nameRow.accessibilityValue = L.copyTargetName.s
        rows.append(nameRow)
        info("type", L.type.s, target.type.label)
        if let c = store.costume(forTarget: name) {
            info("char", L.character.s, c.characterName(lang))
            info("cost", L.costume.s, c.costumeName(lang))
        }
        info("seen", L.seenThisSession.s, store.wasSeen(name) ? L.yes.s : L.notYet.s)
        return FormSection(id: "about", header: L.target.s, rows: rows)
    }

    private func costumeSections(_ c: Costume) -> [FormSection] {
        var rows: [FormRow] = []
        func info(_ id: String, _ t: String, _ v: String) {
            var r = FormRow(id: "c:" + id, title: t, style: .value)
            r.value = v
            rows.append(r)
        }
        func yesNo(_ b: Bool) -> String { b ? L.yes.s : L.no.s }
        info("id", L.costumeID.s, c.ids.joined(separator: ", "))
        if let g = c.grade { info("grade", L.grade.s, "\(g)★") }
        if let e = c.element { info("element", L.element.s, TargetViewController.elementName(e)) }
        info("sc", L.standingCutscene.s, "\(yesNo(c.standing)) / \(yesNo(c.cutscene))")
        var names: [FormRow] = []
        for l in NameLanguage.allCases {
            var r = FormRow(id: "n:" + l.rawValue, title: l.label, style: .value)
            let name = c.characterName(l) + " — " + c.costumeName(l)
            r.value = name
            r.action = { ModStore.shared.copy(name) }   // tap copies the name in that language ("Copied")
            names.append(r)
        }
        return [FormSection(id: "costume", header: L.costume.s, rows: rows),
                FormSection(id: "names", header: L.names.s, rows: names)]
    }

    private static func elementName(_ e: String) -> String {
        switch e.lowercased() {
        case "fire": return L.elementFire.s
        case "water": return L.elementWater.s
        case "wind": return L.elementWind.s
        case "light": return L.elementLight.s
        case "dark": return L.elementDark.s
        default: return e.capitalized
        }
    }

}

/// One mod folder as a version row: the chooser's rows above and the mod rows of the Mods tab's Folders view
/// (ModsViewController) are this one builder, so the two cannot drift apart. Title = the mod folder's name; under it
/// where it lies (or what it replaces, see Place) and its state (in use, load error, file issues); the folder's
/// preview with the costume's portrait, else the type's tile, as placeholder; the Compat tag, the checkmark of the
/// version in use and the ⓘ button (the mod's page). Tap = use this version; swipes: Use / Off, Delete, Details; the
/// context menu the same and more. Everything it does is looked up again by `rel` when it runs (the row may be older
/// than the registry) and is pushed on, or confirmed over, `page`.
@MainActor
enum VersionRow {
    /// The first line under the title.
    enum Place {
        /// The folder the mod lies in ("mods" for one directly in it): the chooser, where every row is the same target.
        case folder
        /// What the mod replaces (the character and costume, else the target name): the Folders view, whose outline
        /// already shows where the mod lies.
        case target(String)
    }

    static func make(_ m: ModEntry, place: Place, portrait: UIImage?, page: UIViewController) -> FormRow {
        let store = ModStore.shared
        let rel = m.rel
        let name = m.name
        let type = m.target.type
        let issues = store.issues(for: m)
        let small = UIFont.preferredFont(forTextStyle: .footnote)
        let sub = NSMutableAttributedString()
        switch place {
        case .folder:
            if let img = UIImage(systemName: "folder", withConfiguration: UIImage.SymbolConfiguration(font: small, scale: .small))?
                .withTintColor(.secondaryLabel, renderingMode: .alwaysOriginal) {
                sub.append(NSAttributedString(attachment: NSTextAttachment(image: img)))
            }
            sub.append(NSAttributedString(string: " " + (m.parentPath ?? "mods"),
                                          attributes: [.font: small, .foregroundColor: UIColor.secondaryLabel]))
        case .target(let text):
            sub.append(NSAttributedString(string: text, attributes: [.font: small, .foregroundColor: UIColor.secondaryLabel]))
        }
        var state: [(String, UIColor)] = []
        if m.enabled { state.append((m.loaded ? L.inUseLoaded.s : L.inUse.s, Palette.ok)) }
        if m.failed { state.append((L.loadErrorSeeLog.s, Palette.bad)) }
        if !issues.isEmpty { state.append((issues.count == 1 ? issues[0] : L.fileIssueCount.n(issues.count), Palette.bad)) }
        for (i, s) in state.enumerated() {
            sub.append(NSAttributedString(string: (i == 0 ? "\n" : " · ") + s.0,
                                          attributes: [.font: small, .foregroundColor: s.1]))
        }
        var r = FormRow(id: "v:" + rel, title: m.displayName, style: .subtitle)
        r.attributedSubtitle = sub
        r.subtitleLines = 3
        r.titleLines = 2
        r.symbol = type.symbol
        r.tile = type.color
        r.tileSide = 36
        if let a = portrait {   // the costume's portrait, until (unless) the folder's preview loads
            r.image = a
            r.imageSide = CharIcons.cardSide
        }
        let folder = m.folder
        r.thumb = ThumbSpec(folder: folder, height: 48)
        r.thumbTap = { [weak page] i in page.map { openPreview(folder, index: i, from: $0) } }
        // the Compat tag in front of the checkmark; an error in the state line wins over it
        let compat = m.compat && !m.failed && issues.isEmpty
        r.accessory = .choice(checked: m.enabled, detailLabel: L.detailsFor.f(m.displayName), detail: { [weak page] in
            page.map { openDetail(rel, from: $0) }
        }, badge: compat ? (L.badgeCompat.s, ModCompat.color) : nil)
        if case .folder = place {   // the chooser's rows keep the label they had; no page gets a new one
            r.accessibilityLabel = "\(m.displayName), \(sub.string.replacingOccurrences(of: "\n", with: ", "))"
        }
        r.action = m.enabled ? {} : { [weak page] in if page != nil { choose(rel) } }
        r.menu = { [weak page] in page.flatMap { menu(rel, page: $0) } }
        r.leadingSwipe = { [weak page] in
            guard page != nil, let cur = mod(rel) else { return [] }
            if cur.enabled {
                return [swipe(L.off.s, symbol: "circle.slash", color: Palette.warn) { ModStore.shared.turnOff(target: name) }]
            }
            return [swipe(L.use.s, symbol: "checkmark.circle", color: Palette.ok) { [weak page] in if page != nil { choose(rel) } }]
        }
        r.trailingSwipe = { [weak page] in
            guard page != nil else { return [] }
            return [
                swipe(L.delete.s, symbol: "trash", color: Palette.bad, style: .destructive) { [weak page] in
                    page.map { confirmDelete(rel, from: $0) }
                },
                swipe(L.details.s, symbol: "info.circle", color: .systemGray) { [weak page] in page.map { openDetail(rel, from: $0) } },
            ]
        }
        return r
    }

    // ---- actions ----

    private static func mod(_ rel: String) -> ModEntry? { ModStore.shared.mods.first { $0.rel == rel } }

    private static func choose(_ rel: String) {
        guard let m = mod(rel) else { return }
        ModStore.shared.choose(m)
    }

    private static func openDetail(_ rel: String, from page: UIViewController) {
        page.navigationController?.pushViewController(ModDetailViewController(rel: rel), animated: true)
    }

    private static func openPreview(_ folder: String, index: Int, from page: UIViewController) {
        guard let vc = ImageViewerController.preview(in: folder, index: index) else { return }
        page.navigationController?.pushViewController(vc, animated: true)
    }

    private static func confirmDelete(_ rel: String, from page: UIViewController) {
        guard let m = mod(rel) else { return }
        Alerts.confirm(page, title: L.deleteTitle.f(m.displayName), message: L.deleteMessage.f(m.rel, m.name),
                       choices: [.init(L.deleteMod.s, .destructive) { [weak page] in
                           if page != nil, let cur = mod(rel) { ModStore.shared.delete(cur) }
                       }])
    }

    private static func menu(_ rel: String, page: UIViewController) -> UIMenu? {
        guard let m = mod(rel) else { return nil }
        var items: [UIMenuElement] = []
        if m.enabled {
            let name = m.name
            items.append(UIAction(title: L.turnOffOriginal.s, image: UIImage(systemName: "circle.slash")) { _ in
                ModStore.shared.turnOff(target: name)
            })
        } else {
            items.append(UIAction(title: L.useThisVersion.s, image: UIImage(systemName: "checkmark.circle")) { [weak page] _ in
                if page != nil { choose(rel) }
            })
        }
        items.append(UIAction(title: L.details.s, image: UIImage(systemName: "info.circle")) { [weak page] _ in
            page.map { openDetail(rel, from: $0) }
        })
        items.append(UIAction(title: L.renameEllipsis.s, image: UIImage(systemName: "pencil")) { [weak page] _ in
            guard let page = page, let cur = mod(rel) else { return }
            page.navigationController?.pushViewController(RenameViewController(mod: cur, done: nil), animated: true)
        })
        if ModStore.isMac {
            items.append(UIAction(title: L.showInFinder.s, image: UIImage(systemName: "folder")) { _ in ModStore.shared.revealInFinder(m.folder) })
        }
        items.append(UIAction(title: L.copyPath.s, image: UIImage(systemName: "link")) { _ in ModStore.shared.copy(m.folder) })
        items.append(UIMenu(title: "", options: .displayInline, children: [
            UIAction(title: L.deleteEllipsis.s, image: UIImage(systemName: "trash"), attributes: .destructive) { [weak page] _ in
                page.map { confirmDelete(rel, from: $0) }
            },
        ]))
        return UIMenu(title: m.displayName, children: items)
    }
}
