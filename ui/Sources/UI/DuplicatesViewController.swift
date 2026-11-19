// DuplicatesViewController.swift — Mods › Duplicate Mods: every set of two or more installed mods with the same content
// hash (ModHashes), one section per set (header = the sets' targets), each member with its path, size, folder date and
// "In use" (and Compat for a mod made for an older game version), plus a Delete button (one confirmation; deleting the copy in use switches the target to the copy that
// stays, so its art does not change). Tapping a member opens its detail page.
//
// Reached from the Mods tab's "Duplicate Mods · N sets" row at the top of the list (shows the sets known from the hash
// cache; the Mods tab's pull to refresh rescans, which starts a hashing pass). The ↻ button here, and the preview route
// `mods.duplicates`, run a check (`check: true`): a silent rescan for fresh signatures, then a "Checking… n of m mods"
// row until the hashing pass that rescan started has finished, then the sets or "No duplicates". The page follows every later change (`.hashes`, `.mods`); deleting uses ModStore.delete.
import UIKit

final class DuplicatesViewController: FormViewController {
    private let store = ModStore.shared
    /// Waiting for the hashing pass after this many finished passes (a check is running).
    private var checkStartedAt: Int?
    private var checkStartTime: CFTimeInterval = 0
    private let checkOnOpen: Bool

    init(check: Bool) {
        checkOnOpen = check
        super.init(style: .insetGrouped)
        title = L.duplicateMods.s
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    override func viewDidLoad() {
        super.viewDidLoad()
        navigationItem.largeTitleDisplayMode = .never
        let check = UIBarButtonItem(image: UIImage(systemName: "arrow.clockwise"), style: .plain, target: self,
                                    action: #selector(checkTapped))
        check.accessibilityLabel = L.checkDuplicates.s
        navigationItem.rightBarButtonItem = check
        store.observe(self) { [weak self] c in
            guard let self = self, !c.intersection([.hashes, .mods]).isEmpty else { return }
            if let start = self.checkStartedAt, !ModHashes.shared.running, ModHashes.shared.finishedPasses > start {
                self.checkStartedAt = nil
                Core.log(.mods, "duplicates: \(ModHashes.shared.duplicateGroups().count) set(s) (\(Int((CACurrentMediaTime() - self.checkStartTime) * 1000)) ms)")
            }
            if self.isOnScreen { self.reload() }
        }
        if checkOnOpen { startCheck() }
        reload()
    }

    override func viewWillAppear(_ animated: Bool) {
        super.viewWillAppear(animated)
        if isViewLoaded { reload() }
    }

    @objc private func checkTapped() {
        guard checkStartedAt == nil else { return }
        startCheck()
        reload()
    }

    /// Fresh signatures, then the pass that hashes whatever changed; the page waits for it.
    private func startCheck() {
        checkStartedAt = ModHashes.shared.finishedPasses
        checkStartTime = CACurrentMediaTime()
        store.rescan(silent: true)
    }

    private func reload() {
        var sections: [FormSection] = []
        let hashes = ModHashes.shared
        let groups = currentGroups()
        if checkStartedAt != nil {
            let title = hashes.running && hashes.total > 0
                ? L.checkingDuplicatesProgress.f("\(hashes.done)", "\(hashes.total)") : L.checkingDuplicates.s
            var r = FormRow(id: "checking", title: title)
            r.titleColor = .secondaryLabel
            r.accessory = .spinner
            sections.append(FormSection(id: "status", rows: [r]))
        } else if groups.isEmpty {
            var r = FormRow(id: "nodup", title: L.noDuplicates.s)
            r.symbol = "checkmark.circle"
            r.symbolColor = Palette.ok
            r.titleColor = .secondaryLabel
            sections.append(FormSection(id: "status", footer: L.duplicatesEmptyFooter.s, rows: [r]))
        }
        if checkStartedAt == nil {
            for (i, g) in groups.enumerated() {
                let targets = Array(Set(g.map { $0.name })).sorted().joined(separator: L.listSeparator.s)
                sections.append(FormSection(id: "set:" + g[0].rel, header: L.duplicateSetHeader.f(targets),
                                            footer: i == groups.count - 1 ? L.duplicatesFooter.s : nil,
                                            rows: g.map { row($0) }))
            }
        }
        setSections(sections)
    }

    /// The hash index's sets as registry entries (each set sorted by path).
    private func currentGroups() -> [[ModEntry]] {
        let byRel = Dictionary(store.mods.map { ($0.rel, $0) }, uniquingKeysWith: { a, _ in a })
        return ModHashes.shared.duplicateGroups().map { $0.compactMap { byRel[$0] } }.filter { $0.count >= 2 }
    }

    private func row(_ m: ModEntry) -> FormRow {
        let rel = m.rel
        var r = FormRow(id: "dup:" + rel, title: m.displayName, style: .subtitle)
        let size = ModHashes.shared.entry(rel).map { ByteCountFormatter.string(fromByteCount: Int64($0.size), countStyle: .file) } ?? "—"
        let date = (try? URL(fileURLWithPath: m.folder).resourceValues(forKeys: [.creationDateKey, .contentModificationDateKey]))
            .flatMap { $0.creationDate ?? $0.contentModificationDate }
        var detail = L.duplicateRowDetail.f(rel, size, date.map { Self.dateFormatter().string(from: $0) } ?? "—")
        if m.isActive { detail += " · " + L.inUse.s }
        if m.compat {
            // the Compat tag after "In use", in its tint; the rest keeps the subtitle's own font and colour
            let font = UIListContentConfiguration.subtitleCell().secondaryTextProperties.font
            let sub = NSMutableAttributedString(string: detail + " · ", attributes: [.font: font, .foregroundColor: UIColor.secondaryLabel])
            sub.append(NSAttributedString(string: L.badgeCompat.s, attributes: [.font: font, .foregroundColor: ModCompat.color]))
            r.attributedSubtitle = sub
        }
        r.subtitle = detail
        r.subtitleLines = 0
        r.valueColor = .secondaryLabel
        r.symbol = m.isActive ? "checkmark.circle.fill" : "circle"
        r.symbolColor = m.isActive ? Palette.ok : .tertiaryLabel
        r.accessory = .button(L.delete.s, Palette.bad, label: L.deleteNamed.f(m.displayName)) { [weak self] in
            self?.confirmDelete(rel)
        }
        r.action = { [weak self] in
            self?.navigationController?.pushViewController(ModDetailViewController(rel: rel), animated: true)
        }
        return r
    }

    private static func dateFormatter() -> DateFormatter {
        let f = DateFormatter()
        f.locale = L10n.locale
        f.dateStyle = .medium
        f.timeStyle = .short
        return f
    }

    private func confirmDelete(_ rel: String) {
        guard let m = store.mods.first(where: { $0.rel == rel }),
              let keep = currentGroups().first(where: { g in g.contains { $0.rel == rel } })?.first(where: { $0.rel != rel }) else { return }
        let keepRel = keep.rel
        Alerts.confirm(self, title: L.deleteTitle.f(m.displayName), message: L.duplicateDeleteMessage.f(rel, keepRel),
                       choices: [.init(L.delete.s, .destructive) {
                           let store = ModStore.shared
                           guard let cur = store.mods.first(where: { $0.rel == rel }) else { return }
                           let wasActive = cur.isActive
                           store.delete(cur)
                           // the target keeps its art: the identical copy that stays takes over
                           if wasActive, let k = store.mods.first(where: { $0.rel == keepRel }) { store.choose(k) }
                       }])
    }
}
