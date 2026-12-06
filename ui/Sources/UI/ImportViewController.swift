// ImportViewController.swift — adding mods to Documents/mods, pushed inside the panel from the Mods tab's "+".
// Top to bottom:
//  1. Add Mods: Choose Files, the system document picker for .zip / .7z / .rar files, several at once, opened in place
//     (OverlayManager.presentDocumentPicker; nested-folder detection in ModImporter), its footer linking to the mods
//     folder (Files on iPhone / iPad, Finder on the Mac); Choose Folder, a folder of mods (archives, unpacked mod
//     folders or both: ModImporter.folderItems), opened in place and read while its security scope is held. The Mods
//     folder itself, a folder inside it or one holding it is turned down (its mods are installed already). Both pickers
//     open in the folder the last picked items came from (UIPrefs.importFolder; the first time on a Mac: Downloads).
//  2. The options, two switches in one section without a header (ImportOptions), right under the pickers so that a
//     long list of results never pushes them away (owner, 2026-12-06): "Skip Importing Duplicate Mods" and "Activate
//     Imported Mods" (on: every imported mod becomes the one in use for its target and the mod that was in use is
//     switched off. Off: imported mods come in switched off. ModStore.didImport). An import never replaces a
//     folder: it goes next to one of the same name as "<name> 2" (ModImporter); identical content is what the
//     duplicate check catches. The duplicate sets themselves live on their own page (DuplicatesViewController, from
//     the Mods tab).
//  3. While an import runs: "Imported 3 of 12" with a progress bar under it (one step per finished item through
//     ModStore.runImport's progress callback; a picked folder counts what it holds).
//  4. Results (Clear on the header's right empties the list; Import History keeps every entry): a summary row ("5 imported · 2 duplicates · 1 failed", one count per picked item: imported something /
//     nothing but duplicates of installed mods / failed), then the items in that order — failed, already installed,
//     imported (an item that imported something and skipped duplicates counts as imported and still names them) —
//     newest first within each group.
//  5. Import History, the last row of the page.
// Archives sent from other apps (share sheet / Open In) are imported without this page (OpenIn.swift), and archives
// copied straight into mods/ are unpacked by the automatic rescan (ArchiveSweep, ModsFolder.swift); both only show a
// toast. The bar holds only Back and the title. BD2UI_PREVIEW_IMPORT=sample (tools/ui_preview.sh --import sample) shows
// an import in progress and a few results, for the preview hosts.
import UIKit
import UniformTypeIdentifiers

final class ImportViewController: FormViewController {
    private enum Busy: Equatable {
        case idle
        case archives(done: Int, total: Int)
    }

    private let store = ModStore.shared
    private var busy = Busy.idle
    private var reports: [ImportReport] = []

    init() {
        super.init(style: .insetGrouped)
        title = L.importMods.s
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    override func viewDidLoad() {
        super.viewDidLoad()
        if ProcessInfo.processInfo.environment["BD2UI_PREVIEW_IMPORT"] == "sample" {
            busy = .archives(done: 3, total: 12)
            reports = [
                ImportReport(source: "Summer Costumes Pack (2026).zip", ok: true, message: "Imported 2 mods", rels: [],
                             targets: ["char000101", "char000302"], warnings: []),
                ImportReport(source: "Damaged.7z", ok: false, message: "The archive is damaged", rels: [], targets: [],
                             warnings: []),
            ]
        }
        store.observe(self) { [weak self] c in
            guard let self = self, c.contains(.importLog), self.isOnScreen else { return }
            self.reload()   // the history row's count
        }
        reload()
    }

    override func viewWillAppear(_ animated: Bool) {
        super.viewWillAppear(animated)
        if isViewLoaded { reload() }
    }

    private func reload() {
        var sections: [FormSection] = []
        let idle = busy == .idle

        // 1. add
        var zip = FormRow(id: "zip", title: L.chooseFiles.s, style: .button)
        zip.symbol = "doc.zipper"
        zip.enabled = idle
        zip.action = { [weak self] in self?.pickArchives() }
        var files = FormSection(id: "add", header: L.addMods.s, footer: L.addModsFooter.f(L.modsFolderLink.s), rows: [zip])
        files.footerLink = FormLink(text: L.modsFolderLink.s) {
            if ModStore.isMac { ModStore.shared.revealInFinder(Core.modsDir) } else { ModStore.shared.openInFiles(Core.modsDir) }
        }
        sections.append(files)
        var folder = FormRow(id: "folder", title: L.chooseFolder.s, style: .button)
        folder.symbol = "folder"
        folder.enabled = idle
        folder.action = { [weak self] in self?.pickFolder() }
        sections.append(FormSection(id: "addFolder", footer: ModStore.isMac ? L.chooseFolderFooterMac.s : L.chooseFolderFooter.s,
                                    rows: [folder]))

        // 2. the options
        var skip = FormRow(id: "skipdup", title: L.skipDuplicates.s)
        skip.symbol = "equal.square"
        skip.titleLines = 0
        skip.accessory = .toggle(ImportOptions.skipDuplicates) { on in
            ImportOptions.skipDuplicates = on
            Core.log(.ui, "settings: ui.skip_duplicates = \(on ? "on" : "off")")
        }
        var activate = FormRow(id: "activate", title: L.activateImported.s)
        activate.symbol = "checkmark.circle"
        activate.titleLines = 0
        activate.accessory = .toggle(ImportOptions.activateImported) { on in
            ImportOptions.activateImported = on
            Core.log(.ui, "settings: ui.activate_imported = \(on ? "on" : "off")")
        }
        sections.append(FormSection(id: "options", rows: [skip, activate]))

        // 3. progress
        switch busy {
        case .idle: break
        case .archives(let done, let total):
            var r = FormRow(id: "busy", title: L.importProgress.f("\(done)", "\(total)"))
            r.titleColor = .secondaryLabel
            r.accessory = .progress(total > 0 ? Float(done) / Float(total) : 0)
            sections.append(FormSection(id: "busy", rows: [r]))
        }

        // 4. results
        if !reports.isEmpty { sections.append(resultsSection()) }

        // 5. history
        var history = FormRow(id: "history", title: L.importHistory.s, style: .value)
        history.symbol = "clock.arrow.circlepath"
        let count = ImportHistory.shared.entries.count
        history.value = count > 0 ? "\(count)" : nil
        history.accessory = .disclosure
        history.action = { [weak self] in
            self?.navigationController?.pushViewController(ImportHistoryViewController(), animated: true)
        }
        sections.append(FormSection(id: "historyLink", rows: [history]))
        setSections(sections)
    }

    // ---- results ----

    private enum Outcome: Int { case failed = 0, duplicates = 1, imported = 2 }

    private static func outcome(_ r: ImportReport) -> Outcome {
        if !r.ok { return .failed }
        return r.onlyDuplicates ? .duplicates : .imported
    }

    private func resultsSection() -> FormSection {
        let byOutcome = Dictionary(grouping: reports, by: { Self.outcome($0) })
        let imported = byOutcome[.imported]?.count ?? 0
        let duplicates = byOutcome[.duplicates]?.count ?? 0
        let failed = byOutcome[.failed]?.count ?? 0
        var summary = FormRow(id: "summary", title: [L.sumImported.n(imported), L.sumDuplicates.n(duplicates),
                                                      L.sumFailed.n(failed)].joined(separator: " · "))
        summary.titleFont = UIFont.preferredFont(forTextStyle: .headline)
        summary.titleLines = 0
        summary.symbol = failed > 0 ? "exclamationmark.triangle.fill" : "checkmark.seal.fill"
        summary.symbolColor = failed > 0 ? Palette.warn : Palette.ok
        // failed -> already installed -> imported; newest first within each (reports are kept newest first)
        let ordered = reports.enumerated().sorted { a, b in
            let oa = Self.outcome(a.element).rawValue, ob = Self.outcome(b.element).rawValue
            return oa != ob ? oa < ob : a.offset < b.offset
        }.map { $0.element }
        let small = UIFont.preferredFont(forTextStyle: .footnote)
        let rows = ordered.map { rep -> FormRow in
            var r = FormRow(id: "rep:" + rep.id.uuidString, title: rep.source, style: .subtitle)
            let sub = NSMutableAttributedString(string: rep.message, attributes: [.font: small, .foregroundColor: UIColor.secondaryLabel])
            if !rep.targets.isEmpty {
                sub.append(NSAttributedString(string: "\n" + L.replacesList.f(rep.targets.joined(separator: ", ")),
                                              attributes: [.font: small, .foregroundColor: UIColor.secondaryLabel]))
            }
            for n in rep.notes {
                sub.append(NSAttributedString(string: "\n" + n, attributes: [.font: small, .foregroundColor: UIColor.secondaryLabel]))
            }
            for w in rep.warnings {
                sub.append(NSAttributedString(string: "\n⚠︎ " + w, attributes: [.font: small, .foregroundColor: Palette.warn]))
            }
            r.attributedSubtitle = sub
            switch Self.outcome(rep) {
            case .failed: r.symbol = "xmark.octagon.fill"; r.symbolColor = Palette.bad
            case .duplicates: r.symbol = "equal.circle.fill"; r.symbolColor = Palette.muted
            case .imported: r.symbol = "checkmark.circle.fill"; r.symbolColor = Palette.ok
            }
            return r
        }
        var section = FormSection(id: "results", header: L.results.s, rows: [summary] + rows)
        section.headerButton = FormHeaderButton(title: L.clear.s, accessibilityLabel: L.clearResults.s) { [weak self] in
            guard let self = self else { return }
            self.reports = []
            self.reload()
        }
        return section
    }

    // ---- actions ----

    private func pickArchives() {
        // 7z and RAR have no system type: the IPA imports org.7-zip.7z-archive and com.rarlab.rar-archive
        // (web/lib/bd2ipa.js); elsewhere (PlayCover, a Mac with an archiver installed) the extension resolves to
        // whatever type is registered, or a dynamic one.
        var types: [UTType] = [.zip]
        let more = [UTType("org.7-zip.7z-archive"), UTType(filenameExtension: "7z"),
                    UTType("com.rarlab.rar-archive"), UTType(filenameExtension: "rar")]
        for t in more.compactMap({ $0 }) where !types.contains(t) { types.append(t) }
        // opened where they are (owner, 2026-11-08: no copy of a large pack first; ModImporter.importPicked)
        OverlayManager.shared.presentDocumentPicker(types: types, asCopy: false, startIn: Self.startFolder) { [weak self] urls in
            Self.remember(urls.first?.deletingLastPathComponent())
            self?.run(urls)
        }
    }

    /// A folder of mods, opened in place (a copy of a whole mods folder would come first otherwise).
    private func pickFolder() {
        OverlayManager.shared.presentDocumentPicker(types: [.folder], asCopy: false, startIn: Self.startFolder) { [weak self] urls in
            Self.remember(urls.first?.deletingLastPathComponent())   // where the folder lies, so it shows to pick again
            guard let self = self else { return }
            if let own = urls.first(where: Self.touchesModsFolder) {
                Core.log(.imports, "folder '\(own.lastPathComponent)': not imported: it is the mods folder, inside it or holds it")
                Alerts.notice(self, title: L.folderIsModsTitle.s, message: L.folderIsModsMessage.s)
                return
            }
            self.run(urls)
        }
    }

    // ---- where the pickers open (owner, 2026-11-08) ----

    /// The folder the last picked files or folder came from (UIPrefs.importFolder); the first time on a Mac the user's
    /// Downloads (the container's Downloads link points there), on an iPhone or iPad the system's choice (an app has no
    /// path to the Files app's Downloads until something is picked from it).
    private static var startFolder: URL? {
        if let p = Prefs.string(UIPrefs.importFolder), !p.isEmpty { return URL(fileURLWithPath: p, isDirectory: true) }
        guard ModStore.isMac, let d = FileManager.default.urls(for: .downloadsDirectory, in: .userDomainMask).first else { return nil }
        return d.resolvingSymlinksInPath()
    }

    private static func remember(_ folder: URL?) {
        guard let f = folder?.standardizedFileURL, f.path != "/" else { return }
        guard Prefs.string(UIPrefs.importFolder) != f.path else { return }
        Prefs.set(UIPrefs.importFolder, f.path)
        Core.log(.ui, "import: the pickers open in '\(Core.logPath(f.path))' from now on")
    }

    /// The mods folder itself, a folder inside it, or one that holds it (Documents): its mods are installed already.
    private static func touchesModsFolder(_ url: URL) -> Bool {
        func norm(_ u: URL) -> String { u.resolvingSymlinksInPath().standardizedFileURL.path }
        let mods = norm(URL(fileURLWithPath: Core.modsDir, isDirectory: true))
        let p = norm(url)
        return p == mods || p.hasPrefix(mods + "/") || mods.hasPrefix(p + "/")
    }

    private func run(_ urls: [URL]) {
        guard !urls.isEmpty, busy == .idle else { return }
        busy = .archives(done: 0, total: urls.count)
        reload()
        let progress: @MainActor (Int, Int) -> Void = { [weak self] done, total in
            guard let self = self, case .archives = self.busy else { return }
            self.busy = .archives(done: done, total: total)
            self.reload()
        }
        store.runImport(urls, progress: progress) { [weak self] out in
            guard let self = self else { return }
            ThumbnailLoader.shared.invalidate()
            self.reports.insert(contentsOf: out, at: 0)
            self.busy = .idle
            self.reload()
        }
    }
}
