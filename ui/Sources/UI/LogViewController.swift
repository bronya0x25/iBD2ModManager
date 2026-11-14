// LogViewController.swift — the Logs page (Settings → Logs, under Status): the tail of bd2modloader.log (monospaced,
// newest at the bottom, refreshed by itself while the page is on screen, pull to refresh), a text filter and the
// filter menu. The bar holds only Back, the title and the filter button.
//
// Lines are parsed (LogLine.swift: the API 16 format `YYYY-MM-DD HH:MM:SS.mmm L [main] area:   message` and the two
// older ones) and shown as the time, the area and the message: warnings with an orange mark and text, errors red, info
// unmarked (the manager's own `ui` lines dimmed); the first line of a session becomes a centred divider with its date
// and the details the core wrote. Lines of no known format are shown as they are. The text is selectable. The
// filter menu has the level (All / Warnings & Errors, `ui.log_level`) and the area (All Areas or one of those in the
// log; kept while the process runs); both keep a session's divider when one of its lines is shown, as the text
// filter does.
import UIKit

final class LogViewController: UIViewController, UISearchBarDelegate {
    private let store = ModStore.shared
    private let searchBar = UISearchBar()
    private let textView = UITextView()
    private let emptyLabel = UILabel()
    private var query = ""
    private var renderedLines: [String] = []
    private var renderedQuery = ""
    private var renderedFilter = LevelFilter.all
    private var renderedArea: String?
    /// The areas the filter menu offers (those in the log, in the core's order); rebuilt when they change.
    private var menuAreas: [String] = []
    /// The area filter (an area name; nil = all). Static: kept while the process runs, not in manager.db.
    private static var areaFilter: String?
    private var filterItem: UIBarButtonItem!

    private enum LevelFilter: String { case all, problems }

    private var levelFilter: LevelFilter {
        get { Prefs.string(UIPrefs.logLevel) == LevelFilter.problems.rawValue ? .problems : .all }
        set { Prefs.set(UIPrefs.logLevel, newValue == .all ? nil : newValue.rawValue) }
    }

    override func viewDidLoad() {
        super.viewDidLoad()
        title = L.logs.s
        view.backgroundColor = .systemBackground
        navigationItem.largeTitleDisplayMode = .never

        filterItem = UIBarButtonItem(title: L.filter.s, image: UIImage(systemName: "line.3.horizontal.decrease.circle"), primaryAction: nil, menu: nil)
        filterItem.accessibilityLabel = L.filter.s
        navigationItem.rightBarButtonItem = filterItem
        updateFilterItem()

        searchBar.searchBarStyle = .minimal
        searchBar.placeholder = L.filterLogLines.s
        searchBar.autocapitalizationType = .none
        searchBar.autocorrectionType = .no
        searchBar.delegate = self
        searchBar.accessibilityLabel = L.search.s
        searchBar.searchTextField.accessibilityLabel = L.search.s
        searchBar.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(searchBar)

        textView.isEditable = false
        textView.isSelectable = true
        textView.alwaysBounceVertical = true
        textView.backgroundColor = .systemBackground
        textView.textContainerInset = UIEdgeInsets(top: 8, left: 10, bottom: 12, right: 10)
        textView.accessibilityLabel = L.logs.s
        textView.translatesAutoresizingMaskIntoConstraints = false
        let rc = UIRefreshControl()
        rc.addAction(UIAction { [weak self] _ in
            self?.refreshNow()
            self?.textView.refreshControl?.endRefreshing()
        }, for: .valueChanged)
        textView.refreshControl = rc
        view.addSubview(textView)

        emptyLabel.textColor = .secondaryLabel
        emptyLabel.font = .preferredFont(forTextStyle: .body)
        emptyLabel.textAlignment = .center
        emptyLabel.numberOfLines = 0
        emptyLabel.isHidden = true
        emptyLabel.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(emptyLabel)

        NSLayoutConstraint.activate([
            searchBar.topAnchor.constraint(equalTo: view.safeAreaLayoutGuide.topAnchor),
            searchBar.leadingAnchor.constraint(equalTo: view.safeAreaLayoutGuide.leadingAnchor, constant: 8),
            searchBar.trailingAnchor.constraint(equalTo: view.safeAreaLayoutGuide.trailingAnchor, constant: -8),
            textView.topAnchor.constraint(equalTo: searchBar.bottomAnchor),
            textView.leadingAnchor.constraint(equalTo: view.leadingAnchor),
            textView.trailingAnchor.constraint(equalTo: view.trailingAnchor),
            textView.bottomAnchor.constraint(equalTo: view.keyboardLayoutGuide.topAnchor),
            emptyLabel.centerXAnchor.constraint(equalTo: textView.centerXAnchor),
            emptyLabel.centerYAnchor.constraint(equalTo: textView.centerYAnchor),
            emptyLabel.widthAnchor.constraint(lessThanOrEqualTo: textView.widthAnchor, constant: -64),
        ])

        store.observe(self) { [weak self] c in
            guard let self = self else { return }
            if c.contains(.log) && self.isOnScreen { self.renderLog(force: false) }
        }
    }

    override func viewWillAppear(_ animated: Bool) {
        super.viewWillAppear(animated)
        store.reloadLog()
        store.logAutoRefresh = true
        renderLog(force: false)
    }

    override func viewDidAppear(_ animated: Bool) {
        super.viewDidAppear(animated)
        scrollToBottom()
    }

    override func viewWillDisappear(_ animated: Bool) {
        super.viewWillDisappear(animated)
        store.logAutoRefresh = false
    }

    private func updateFilterItem() {
        let active = levelFilter != .all || Self.areaFilter != nil
        filterItem.image = UIImage(systemName: active ? "line.3.horizontal.decrease.circle.fill" : "line.3.horizontal.decrease.circle")
        filterItem.accessibilityValue = active ? L.logWarningsErrors.s : L.filterAll.s
        let choices: [(LevelFilter, String, String)] = [
            (.all, L.filterAll.s, "line.3.horizontal"),
            (.problems, L.logWarningsErrors.s, "exclamationmark.triangle"),
        ]
        let show = choices.map { f, title, symbol -> UIAction in
            let a = UIAction(title: title, image: UIImage(systemName: symbol)) { [weak self] _ in
                guard let self = self, self.levelFilter != f else { return }
                self.levelFilter = f
                self.updateFilterItem()
                self.renderLog(force: false)
                if f == .all { self.scrollToBottom() }
            }
            a.state = f == levelFilter ? .on : .off
            return a
        }
        let areaChoices: [String?] = [nil] + menuAreas
        let areas = areaChoices.map { a -> UIAction in
            let act = UIAction(title: a ?? L.logAllAreas.s, image: a == nil ? UIImage(systemName: "square.stack.3d.up") : nil) { [weak self] _ in
                guard let self = self, Self.areaFilter != a else { return }
                Self.areaFilter = a
                self.updateFilterItem()
                self.renderLog(force: false)
                if a == nil { self.scrollToBottom() }
            }
            act.state = a == Self.areaFilter ? .on : .off
            return act
        }
        filterItem.menu = UIMenu(title: "", children: [UIMenu(title: L.menuShow.s, options: .displayInline, children: show),
                                                       UIMenu(title: L.logArea.s, options: .displayInline, children: areas)])
    }

    /// Sets the area filter (nil = all areas): the filter menu, and the preview hosts' route `settings.log#<area>`.
    func showArea(_ area: String?) {
        guard Self.areaFilter != area else { return }
        Self.areaFilter = area
        guard isViewLoaded else { return }
        updateFilterItem()
        renderLog(force: false)
    }

    private func refreshNow() {
        store.reloadLog()
        renderLog(force: false)
    }

    // ---- log text ----

    private func renderLog(force: Bool) {
        guard isViewLoaded else { return }
        let lines = store.logLines
        let filter = levelFilter
        let area = Self.areaFilter
        if !force && lines == renderedLines && query == renderedQuery && filter == renderedFilter && area == renderedArea { return }
        let wasAtBottom = isAtBottom || renderedLines.isEmpty
        renderedLines = lines
        renderedQuery = query
        renderedFilter = filter
        renderedArea = area
        let q = query.trimmingCharacters(in: .whitespaces).lowercased()

        // the lines to show; with a filter, a session divider only when a line of its session is shown
        var visible: [LogLine] = []
        var pendingSession: LogLine?
        var present = Set<String>()
        let filtering = filter != .all || !q.isEmpty || area != nil
        for raw in lines {
            let l = LogLine(raw)
            if let a = l.areaName { present.insert(String(a)) }
            if l.session != nil {
                if filtering { pendingSession = l } else { visible.append(l) }
                continue
            }
            if filter == .problems && !l.isProblem { continue }
            if let a = area, l.areaName.map(String.init) != a { continue }
            if !q.isEmpty && !raw.lowercased().contains(q) { continue }
            if let s = pendingSession { visible.append(s); pendingSession = nil }
            visible.append(l)
        }

        let style = LogStyle()
        let out = NSMutableAttributedString()
        for (i, l) in visible.enumerated() {
            if i > 0 { out.append(NSAttributedString(string: "\n")) }
            out.append(style.render(l, first: i == 0))
        }
        textView.attributedText = out
        if lines.isEmpty {
            emptyLabel.text = L.logEmpty.s
        } else if visible.isEmpty {
            emptyLabel.text = !q.isEmpty ? L.noLogLine.f(query) : area.map { L.noAreaLines.f($0) } ?? L.noProblemLines.s
        }
        // the menu offers the areas in the log (and the one chosen, even when none of its lines is left)
        var offered = LogArea.allCases.map { $0.rawValue }.filter { present.contains($0) || $0 == area }
        offered += present.subtracting(offered).sorted()
        if offered != menuAreas {
            menuAreas = offered
            updateFilterItem()
        }
        emptyLabel.isHidden = !visible.isEmpty
        if wasAtBottom && q.isEmpty { scrollToBottom() }
    }

    private var isAtBottom: Bool {
        let maxY = textView.contentSize.height - textView.bounds.height + textView.adjustedContentInset.bottom
        return textView.contentOffset.y >= maxY - 40
    }

    private func scrollToBottom() {
        textView.layoutIfNeeded()
        let maxY = textView.contentSize.height - textView.bounds.height + textView.adjustedContentInset.bottom
        textView.setContentOffset(CGPoint(x: 0, y: max(-textView.adjustedContentInset.top, maxY)), animated: false)
    }

    // ---- search ----

    func searchBar(_ searchBar: UISearchBar, textDidChange searchText: String) {
        query = searchText
        renderLog(force: false)
    }

    func searchBarSearchButtonClicked(_ searchBar: UISearchBar) { searchBar.resignFirstResponder() }
}

/// How one parsed log line is drawn (one instance per render: fonts, marks and the date format are made once).
@MainActor
private struct LogStyle {
    // three quarters of the caption sizes, following Dynamic Type (UIFont.logSized, shared with Status)
    let mono = UIFont.logSized(.caption1) { .monospacedSystemFont(ofSize: $0, weight: .regular) }
    let titleFont = UIFont.logSized(.caption1) { .systemFont(ofSize: $0, weight: .semibold) }
    let detailsFont = UIFont.logSized(.caption2) { .systemFont(ofSize: $0) }
    let line: NSParagraphStyle
    let divider: NSParagraphStyle
    let dividerFirst: NSParagraphStyle
    let details: NSParagraphStyle
    let warningMark: NSAttributedString
    let errorMark: NSAttributedString
    let dateFormatter: DateFormatter

    init() {
        let p = NSMutableParagraphStyle()
        p.lineBreakMode = .byCharWrapping
        p.paragraphSpacing = 1
        line = p
        let d = NSMutableParagraphStyle()
        d.alignment = .center
        d.lineBreakMode = .byWordWrapping
        d.paragraphSpacingBefore = 12
        d.paragraphSpacing = 2
        divider = d
        let d0 = d.mutableCopy() as! NSMutableParagraphStyle
        d0.paragraphSpacingBefore = 2
        dividerFirst = d0
        let dd = NSMutableParagraphStyle()
        dd.alignment = .center
        dd.lineBreakMode = .byWordWrapping
        dd.paragraphSpacing = 6
        details = dd
        let f = DateFormatter()
        f.locale = L10n.locale
        f.dateStyle = .medium
        f.timeStyle = .medium
        dateFormatter = f
        warningMark = LogStyle.mark("exclamationmark.triangle.fill", .systemOrange, L.logLevelWarning.s, mono, p)
        errorMark = LogStyle.mark("xmark.octagon.fill", .systemRed, L.logLevelError.s, mono, p)
    }

    /// A small SF Symbol in the level's colour, centred on the text, and a space.
    private static func mark(_ symbol: String, _ color: UIColor, _ label: String, _ font: UIFont,
                             _ para: NSParagraphStyle) -> NSAttributedString {
        let cfg = UIImage.SymbolConfiguration(font: font, scale: .small)
        guard let img = UIImage(systemName: symbol, withConfiguration: cfg)?.withTintColor(color, renderingMode: .alwaysOriginal) else {
            return NSAttributedString(string: "")
        }
        img.accessibilityLabel = label
        let a = NSTextAttachment()
        a.image = img
        a.bounds = CGRect(x: 0, y: (font.capHeight - img.size.height) / 2, width: img.size.width, height: img.size.height)
        let s = NSMutableAttributedString(attachment: a)
        s.addAttribute(.paragraphStyle, value: para, range: NSRange(location: 0, length: s.length))
        s.append(NSAttributedString(string: " ", attributes: [.font: font, .paragraphStyle: para]))
        return s
    }

    func render(_ l: LogLine, first: Bool) -> NSAttributedString {
        if let d = l.session { return session(l, d, first: first) }
        guard let time = l.time else {
            return NSAttributedString(string: l.raw, attributes: [.font: mono, .foregroundColor: LogStyle.legacyColor(l.raw),
                                                                  .paragraphStyle: line])
        }
        let out = NSMutableAttributedString(string: String(time) + " ",
                                            attributes: [.font: mono, .foregroundColor: UIColor.tertiaryLabel, .paragraphStyle: line])
        let isUI = l.area == .ui
        let color: UIColor
        switch l.level {
        case .warning?: out.append(warningMark); color = .systemOrange
        case .error?: out.append(errorMark); color = .systemRed
        case .info?: color = isUI ? .secondaryLabel : .label
        case nil: color = isUI ? .secondaryLabel : LogStyle.legacyColor(String(l.message))   // the oldest format had no level
        }
        if let a = l.areaName {   // "mods:   " as the core pads it, so the messages line up
            let tag = a + ":"
            out.append(NSAttributedString(string: tag.padding(toLength: max(tag.count, 7), withPad: " ", startingAt: 0) + " ",
                                          attributes: [.font: mono, .foregroundColor: UIColor.tertiaryLabel, .paragraphStyle: line]))
        }
        out.append(NSAttributedString(string: String(l.message), attributes: [.font: mono, .foregroundColor: color, .paragraphStyle: line]))
        return out
    }

    /// "────  Session started 5 Nov 2026, 20:41:53  ────" and the core's details below it, centred.
    private func session(_ l: LogLine, _ d: Substring, first: Bool) -> NSAttributedString {
        let when = l.date.map { dateFormatter.string(from: $0) } ?? String(l.timestamp ?? "")
        let rule = String(repeating: "\u{2500}", count: 4)
        let out = NSMutableAttributedString(string: rule + "  " + L.logSessionStarted.f(when) + "  " + rule,
                                            attributes: [.font: titleFont, .foregroundColor: UIColor.secondaryLabel,
                                                         .paragraphStyle: first ? dividerFirst : divider])
        out.append(NSAttributedString(string: "\n" + String(d),
                                      attributes: [.font: detailsFont,
                                                   .foregroundColor: UIColor.tertiaryLabel, .paragraphStyle: details]))
        return out
    }

    /// Lines without a level (the oldest format, or no known format): coloured by their words, as before API 13.
    private static func legacyColor(_ line: String) -> UIColor {
        let l = line.lowercased()
        if l.contains("failed") || l.contains("exception") || l.contains("error") || l.contains("cannot") { return Palette.bad }
        if l.contains("conflict") || l.contains("warning") || l.contains("missing") { return Palette.warn }
        if l.contains("] [ui] ") { return .secondaryLabel }
        return .label
    }
}
