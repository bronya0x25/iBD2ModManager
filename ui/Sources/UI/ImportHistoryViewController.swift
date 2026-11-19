// ImportHistoryViewController.swift — Import page › Import History: every mod imported (ImportHistory, manager.db
// `ui.import_log`), newest first, one section per day ("Today", "Yesterday", then the date in the manager's language).
// A row shows the mod folder, the target (with the character and costume when the game's character data knows them),
// the time and where it came from (Import page, share sheet, mods folder), and the Compat tag when the mod was made for
// an older game version; tapping it opens that mod's detail page. Mods that were
// deleted or renamed drop out after the next rescan (ImportHistory.prune), so the list follows `.importLog` / `.mods`.
import UIKit

final class ImportHistoryViewController: FormViewController {
    private let store = ModStore.shared

    init() {
        super.init(style: .insetGrouped)
        title = L.importHistory.s
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    override func viewDidLoad() {
        super.viewDidLoad()
        navigationItem.largeTitleDisplayMode = .never
        store.observe(self) { [weak self] c in
            guard let self = self, !c.intersection([.importLog, .mods, .language, .characters]).isEmpty, self.isOnScreen else { return }
            self.reload()
        }
        reload()
    }

    override func viewWillAppear(_ animated: Bool) {
        super.viewWillAppear(animated)
        if isViewLoaded { reload() }
    }

    private func reload() {
        let entries = ImportHistory.shared.entries.reversed()
        let cal = Calendar.current
        let today = cal.startOfDay(for: Date())
        let dayFormatter = DateFormatter()
        dayFormatter.locale = L10n.locale
        dayFormatter.setLocalizedDateFormatFromTemplate("yMMMMdEEEE")
        let timeFormatter = DateFormatter()
        timeFormatter.locale = L10n.locale
        timeFormatter.dateStyle = .none
        timeFormatter.timeStyle = .short
        let lang = store.language
        let compat = Set(store.mods.lazy.filter { $0.compat }.map { $0.rel })

        var sections: [FormSection] = []
        var currentDay: Date?
        var rows: [FormRow] = []
        func flush() {
            guard let d = currentDay, !rows.isEmpty else { return }
            let header: String
            if d == today { header = L.today.s }
            else if let y = cal.date(byAdding: .day, value: -1, to: today), d == y { header = L.yesterday.s }
            else { header = dayFormatter.string(from: d) }
            sections.append(FormSection(id: "day:\(Int(d.timeIntervalSince1970))", header: header, rows: rows))
            rows = []
        }
        for (i, e) in entries.enumerated() {
            let day = cal.startOfDay(for: e.date)
            if day != currentDay {
                flush()
                currentDay = day
            }
            var target = e.target
            if let c = store.costume(forTarget: e.target) { target += " · " + c.displayName(lang) }
            let time = timeFormatter.string(from: e.date)
            let rel = e.rel
            var r = FormRow(id: "h:\(i):" + rel, title: e.name, style: .subtitle)
            r.subtitle = target + "\n" + time + " · " + e.source.label
            r.subtitleLines = 0
            r.valueColor = .secondaryLabel
            r.symbol = e.source.symbol
            r.accessory = compat.contains(rel) ? .badge(L.badgeCompat.s, ModCompat.color, chevron: true) : .disclosure
            r.accessibilityLabel = L.importHistoryRowAX.f(e.name, target, time, e.source.label)
            r.action = { [weak self] in
                self?.navigationController?.pushViewController(ModDetailViewController(rel: rel), animated: true)
            }
            rows.append(r)
        }
        flush()
        setSections(sections)
        setEmptyState(sections.isEmpty
            ? EmptyState(symbol: "clock.arrow.circlepath", title: L.noImportsTitle.s, message: L.noImportsMessage.s,
                         buttonTitle: nil, action: nil)
            : nil)
    }
}
