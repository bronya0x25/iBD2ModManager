// ModDetailViewController.swift — one mod folder: the live preview drawn by the game (LivePreview.swift; Spine mods
// only; it runs while the page is on screen and the panel is open; a transport bar under it plays, pauses, scrubs and
// picks the animation; the expand button or a tap on the picture opens it full screen),
// the preview images (tap to open one full size), the "Use This Version" switch
// (on = bd2ml_choose: this folder on, the target's other variants off; off = this folder off), problems, the Compat
// note of a mod made for an older game version, what it
// replaces (tap Replaces to copy the target name), its files (tap Location to copy the folder's path; images open full
// size, folders open their own list) and the folder actions (rename, Finder, rescan, delete). RenameViewController is a
// page pushed inside the panel, not a sheet.
import UIKit

final class ModDetailViewController: FormViewController {
    private var rel: String
    private let store = ModStore.shared
    private var dirty = true
    private var deleting = false
    /// The live preview of this folder (Spine mods; none for texture-only and rules-only mods).
    private lazy var preview = LivePreviewSlot(page: self) { [weak self] in self?.reload() }

    init(rel: String) {
        self.rel = rel
        super.init(style: .insetGrouped)
        animationLimit = 120
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    override func viewDidLoad() {
        super.viewDidLoad()
        navigationItem.largeTitleDisplayMode = .never
        store.observe(self) { [weak self] c in
            guard let self = self, !c.intersection([.mods, .issues, .seen, .characters]).isEmpty else { return }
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
        preview.setPageVisible(true)
    }

    /// Did, not will: a swipe back that is only held (and let go) keeps the preview running (owner, 2026-11-08).
    override func viewDidDisappear(_ animated: Bool) {
        super.viewDidDisappear(animated)
        preview.setPageVisible(false)
    }

    private var mod: ModEntry? { store.mods.first { $0.rel == rel } }

    private func reload() {
        dirty = false
        guard let m = mod else {
            _ = preview.row(for: nil, title: "")
            title = L.modTitle.s
            setSections([])
            setEmptyState(EmptyState(symbol: "questionmark.folder", title: L.modNotFound.s, message: L.modNotFoundMessage.s))
            if deleting, let nav = navigationController, nav.topViewController === self {
                deleting = false
                nav.popViewController(animated: true)
            }
            return
        }
        setEmptyState(nil)
        title = m.displayName
        let lang = store.language
        let costume = store.costume(for: m)
        let issues = store.issues(for: m)
        var sections: [FormSection] = []

        // the live preview, drawn by the game with this folder's files
        if let r = preview.row(for: m, title: m.displayName) {
            sections.append(FormSection(id: "preview", rows: [r]))
        }

        // header + state
        var head = FormRow(id: "head", title: m.displayName, style: .subtitle)
        head.subtitle = (costume?.displayName(lang) ?? m.target.type.label) + "\n" + m.kindLabel
        head.titleFont = UIFont.preferredFont(forTextStyle: .headline)
        head.titleLines = 0
        head.symbol = m.target.type.symbol
        head.tile = m.target.type.color
        head.tileSide = 52
        let folder = m.folder
        head.thumb = ThumbSpec(folder: folder, height: 84)
        head.thumbTap = { [weak self] i in
            guard let vc = ImageViewerController.preview(in: folder, index: i) else { return }
            self?.navigationController?.pushViewController(vc, animated: true)
        }
        var use = FormRow(id: "use", title: L.useThisVersion.s)
        use.symbol = "checkmark.circle"
        use.accessory = .toggle(m.enabled) { [weak self] on in
            guard let self = self, let cur = self.mod, cur.enabled != on else { return }
            if on { self.store.choose(cur) } else { self.store.setEnabled(cur, false) }
        }
        let others = store.variants(of: m.name).count - 1
        sections.append(FormSection(id: "main", footer: others > 0 ? L.detailUseFooter.n(others, m.name) : nil, rows: [head, use]))

        // problems
        var problems: [FormRow] = []
        if m.failed {
            var r = FormRow(id: "p:failed", title: L.lastLoadFailed.s)
            r.titleLines = 0
            r.symbol = "xmark.octagon.fill"
            r.symbolColor = Palette.bad
            problems.append(r)
        }
        for (i, text) in issues.enumerated() {
            var r = FormRow(id: "p:i\(i)", title: text)
            r.titleLines = 0
            r.symbol = "doc.badge.ellipsis"
            r.symbolColor = Palette.bad
            problems.append(r)
        }
        if !problems.isEmpty { sections.append(FormSection(id: "problems", header: L.problems.s, rows: problems)) }

        // made for an older game version: not a problem (it loads), so its own note under them, with the lists' tag
        if m.compat {
            // both versions, so the player can tell the creator which one to update to; the plain note when either is unknown
            let game = store.status.gameSpine
            let note = m.skelVersion > 0 && game > 0
                ? L.compatNoteVersions.f(ModCompat.version(m.skelVersion), ModCompat.version(game)) : L.compatNote.s
            var r = FormRow(id: "compat", title: note)
            r.titleLines = 0
            r.symbol = ModCompat.symbol
            r.symbolColor = ModCompat.color
            r.accessory = .badge(L.badgeCompat.s, ModCompat.color, chevron: false)
            sections.append(FormSection(id: "compat", rows: [r]))
        }

        // target
        var target: [FormRow] = []
        func info(_ id: String, _ t: String, _ v: String) {
            var r = FormRow(id: "i:" + id, title: t, style: .value)
            r.value = v
            target.append(r)
        }
        info("name", L.replaces.s, m.name)
        target[target.count - 1].action = { ModStore.shared.copy(m.name) }
        info("type", L.type.s, m.kindLabel)
        if let c = costume {
            info("char", L.character.s, c.characterName(lang))
            info("cost", L.costume.s, c.costumeName(lang))
        }
        info("seen", L.seenThisSession.s, store.wasSeen(m.name) ? L.yes.s : L.notYet.s)
        info("loaded", L.loaded.s, m.loaded ? (m.isActive ? L.yes.s : L.cachedNotInUse.s) : L.no.s)
        sections.append(FormSection(id: "target", header: L.target.s, footer: L.replacesFooter.s, rows: target))

        // files
        var loc = FormRow(id: "loc", title: L.location.s, style: .subtitle)
        loc.subtitle = "mods/" + m.rel
        loc.symbol = "folder"
        loc.symbolColor = .secondaryLabel
        loc.action = { ModStore.shared.copy(folder) }
        var files = [loc]
        files += FileRows.rows(folder: m.folder, idPrefix: "f:") { [weak self] vc in
            self?.navigationController?.pushViewController(vc, animated: true)
        }
        sections.append(FormSection(id: "files", header: L.files.s, footer: L.filesFooter.s, rows: files))

        // actions
        var actions: [FormRow] = []
        func act(_ id: String, _ t: String, _ sym: String, _ h: @escaping @MainActor () -> Void) {
            var r = FormRow(id: "a:" + id, title: t, style: .button)
            r.symbol = sym
            r.action = h
            actions.append(r)
        }
        act("rename", L.renameEllipsis.s, "pencil") { [weak self] in self?.openRename() }
        if ModStore.isMac {
            act("finder", L.showInFinder.s, "folder") { [weak self] in
                if let cur = self?.mod { ModStore.shared.revealInFinder(cur.folder) }
            }
        }
        act("rescan", L.rescanFolder.s, "arrow.clockwise") {
            ThumbnailLoader.shared.invalidate()
            ModStore.shared.rescan()
        }
        sections.append(FormSection(id: "actions", rows: actions))
        var del = FormRow(id: "delete", title: L.deleteModEllipsis.s, style: .destructive)
        del.symbol = "trash"
        del.symbolColor = .systemRed
        del.action = { [weak self] in self?.confirmDelete() }
        sections.append(FormSection(id: "danger", rows: [del]))
        setSections(sections)
    }

    private func openRename() {
        guard let m = mod else { return }
        let vc = RenameViewController(mod: m) { [weak self] newRel in
            self?.rel = newRel
            self?.reload()
        }
        navigationController?.pushViewController(vc, animated: true)
    }

    private func confirmDelete() {
        guard let m = mod else { return }
        Alerts.confirm(self, title: L.deleteTitle.f(m.displayName), message: L.deleteMessage.f(m.rel, m.name),
                       choices: [.init(L.deleteMod.s, .destructive) { [weak self] in
                           guard let self = self, let cur = self.mod else { return }
                           self.deleting = true
                           ModStore.shared.delete(cur)
                       }])
    }
}

/// Renames a mod folder (in-panel page with a text field).
final class RenameViewController: UIViewController, UITableViewDataSource, UITableViewDelegate, UITextFieldDelegate {
    private let mod: ModEntry
    private let done: (@MainActor (String) -> Void)?
    private let table = UITableView(frame: .zero, style: .insetGrouped)
    private let field = UITextField()
    private var saveItem: UIBarButtonItem!

    init(mod: ModEntry, done: (@MainActor (String) -> Void)?) {
        self.mod = mod
        self.done = done
        super.init(nibName: nil, bundle: nil)
        title = L.renameMod.s
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    override func viewDidLoad() {
        super.viewDidLoad()
        view.backgroundColor = .systemGroupedBackground
        table.dataSource = self
        table.delegate = self
        table.frame = view.bounds
        table.autoresizingMask = [.flexibleWidth, .flexibleHeight]
        view.addSubview(table)
        field.text = (mod.folder as NSString).lastPathComponent
        field.placeholder = L.folderName.s
        field.clearButtonMode = .whileEditing
        field.autocorrectionType = .no
        field.autocapitalizationType = .none
        field.returnKeyType = .done
        field.delegate = self
        field.accessibilityLabel = L.folderName.s
        field.addTarget(self, action: #selector(changed), for: .editingChanged)
        let cancel = UIBarButtonItem(barButtonSystemItem: .cancel, target: self, action: #selector(cancelTapped))
        cancel.accessibilityLabel = L.cancel.s
        saveItem = UIBarButtonItem(title: L.save.s, style: .done, target: self, action: #selector(save))
        saveItem.accessibilityLabel = L.save.s
        navigationItem.leftBarButtonItem = cancel
        navigationItem.rightBarButtonItem = saveItem
        navigationItem.hidesBackButton = true
        changed()
    }

    override func viewDidAppear(_ animated: Bool) {
        super.viewDidAppear(animated)
        field.becomeFirstResponder()
    }

    func numberOfSections(in tableView: UITableView) -> Int { 1 }
    func tableView(_ tableView: UITableView, numberOfRowsInSection section: Int) -> Int { 1 }

    func tableView(_ tableView: UITableView, cellForRowAt indexPath: IndexPath) -> UITableViewCell {
        let cell = UITableViewCell(style: .default, reuseIdentifier: nil)
        cell.selectionStyle = .none
        field.translatesAutoresizingMaskIntoConstraints = false
        cell.contentView.addSubview(field)
        let g = cell.contentView.layoutMarginsGuide
        NSLayoutConstraint.activate([
            field.leadingAnchor.constraint(equalTo: g.leadingAnchor),
            field.trailingAnchor.constraint(equalTo: g.trailingAnchor),
            field.topAnchor.constraint(equalTo: g.topAnchor),
            field.bottomAnchor.constraint(equalTo: g.bottomAnchor),
            field.heightAnchor.constraint(greaterThanOrEqualToConstant: 30),
        ])
        return cell
    }

    func tableView(_ tableView: UITableView, titleForHeaderInSection section: Int) -> String? { L.folderNameHeader.s }

    func tableView(_ tableView: UITableView, titleForFooterInSection section: Int) -> String? {
        L.renameFooter.f(mod.rel)
    }

    func textFieldShouldReturn(_ textField: UITextField) -> Bool {
        save()
        return false
    }

    @objc private func changed() {
        saveItem.isEnabled = !(field.text ?? "").trimmingCharacters(in: .whitespaces).isEmpty
    }

    @objc private func cancelTapped() {
        field.resignFirstResponder()
        navigationController?.popViewController(animated: true)
    }

    @objc private func save() {
        let name = (field.text ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
        guard !name.isEmpty else { return }
        let store = ModStore.shared
        guard store.rename(mod, to: name) else { return }
        let parent = (mod.rel as NSString).deletingLastPathComponent
        let newRel = parent.isEmpty ? name : parent + "/" + name
        // the core's own (possibly decomposed) spelling of the new rel
        let coreRel = store.mods.first { $0.rel == newRel }?.rel ?? newRel
        field.resignFirstResponder()
        done?(coreRel)
        navigationController?.popViewController(animated: true)
    }
}
