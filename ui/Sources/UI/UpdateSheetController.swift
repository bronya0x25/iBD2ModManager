// UpdateSheetController.swift — the update sheet (UpdateCheck.swift): what changed between the player's version and the
// newest, and the way to the patcher page.
//
// Presented like the first-launch agreement (AgreementSheetController, OverlayWindow.swift): in a navigation controller
// (the title bar) as a form sheet, a bottom sheet on a phone and a card on iPad and the Mac, but this one can be swiped
// away, and × in the bar and Esc close it too. Top to bottom: the manager's tile with "iBD2ModManager <newest>" and the
// player's version, then one section per newer release, newest first (the version, a Beta badge for a pre-release, the
// date, the release's title, then its blocks: headings, bulleted items and paragraphs, in English as the site writes
// them), and pinned under the scroll view Get the Update (filled) with one line under it on how the update is put in.
// Every way it goes away reports once through `finished` (Get the Update, swipe, close button, Esc, closed with the
// panel), and UpdateCheck records the version.
import UIKit

final class UpdateSheetController: UIViewController, UIAdaptivePresentationControllerDelegate {
    private let current: String
    private let releases: [UpdateManifest.Release]
    private let get: @MainActor () -> Void
    private let finished: @MainActor (String) -> Void
    private let scrollView = UIScrollView()
    private let stack = UIStackView()
    private let tile = UIImageView()
    private let tray = UIView()
    private let getButton = FilledButton()
    private let note = UILabel()
    /// How it went away, once reported.
    private var done = false

    /// The sheet as it is presented: a form sheet in a navigation controller, like the agreement.
    static func make(current: String, releases: [UpdateManifest.Release], get: @escaping @MainActor () -> Void,
                     finished: @escaping @MainActor (String) -> Void) -> UIViewController {
        let vc = UpdateSheetController(current: current, releases: releases, get: get, finished: finished)
        let nav = UINavigationController(rootViewController: vc)
        BarStyle.apply(to: nav)
        nav.modalPresentationStyle = .formSheet
        nav.preferredContentSize = CGSize(width: 540, height: 620)
        nav.presentationController?.delegate = vc
        return nav
    }

    /// The sheet controller inside what `make` returned.
    static func root(of presented: UIViewController) -> UpdateSheetController? {
        (presented as? UINavigationController)?.viewControllers.first as? UpdateSheetController
    }

    private init(current: String, releases: [UpdateManifest.Release], get: @escaping @MainActor () -> Void,
                 finished: @escaping @MainActor (String) -> Void) {
        self.current = current
        self.releases = releases
        self.get = get
        self.finished = finished
        super.init(nibName: nil, bundle: nil)
        title = L.updateAvailable.s
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    override func viewDidLoad() {
        super.viewDidLoad()
        view.backgroundColor = .systemBackground
        navigationItem.largeTitleDisplayMode = .never
        navigationItem.rightBarButtonItem = UIBarButtonItem(barButtonSystemItem: .close, target: self, action: #selector(closeTapped))

        scrollView.alwaysBounceVertical = true
        scrollView.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(scrollView)
        stack.axis = .vertical
        stack.spacing = 20
        stack.translatesAutoresizingMaskIntoConstraints = false
        scrollView.addSubview(stack)
        stack.addArrangedSubview(header())
        for r in releases {
            stack.addArrangedSubview(separator())
            stack.addArrangedSubview(section(r))
        }

        tray.backgroundColor = .systemBackground
        tray.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(tray)
        let line = separator()
        tray.addSubview(line)
        getButton.setTitle(L.getTheUpdate.s, for: .normal)
        getButton.addTarget(self, action: #selector(getTapped), for: .touchUpInside)
        getButton.translatesAutoresizingMaskIntoConstraints = false
        tray.addSubview(getButton)
        note.text = ModStore.isMac ? L.updateFootnoteMac.s : L.updateFootnote.s
        note.font = .preferredFont(forTextStyle: .footnote)
        note.adjustsFontForContentSizeCategory = true
        note.textColor = .secondaryLabel
        note.textAlignment = .center
        note.numberOfLines = 0
        note.translatesAutoresizingMaskIntoConstraints = false
        tray.addSubview(note)

        let content = scrollView.contentLayoutGuide
        let width = getButton.widthAnchor.constraint(equalToConstant: 400)
        width.priority = .defaultHigh
        NSLayoutConstraint.activate([
            scrollView.topAnchor.constraint(equalTo: view.topAnchor),
            scrollView.leadingAnchor.constraint(equalTo: view.leadingAnchor),
            scrollView.trailingAnchor.constraint(equalTo: view.trailingAnchor),
            scrollView.bottomAnchor.constraint(equalTo: tray.topAnchor),
            content.widthAnchor.constraint(equalTo: scrollView.frameLayoutGuide.widthAnchor),
            stack.topAnchor.constraint(equalTo: content.topAnchor, constant: 20),
            stack.bottomAnchor.constraint(equalTo: content.bottomAnchor, constant: -24),
            stack.leadingAnchor.constraint(equalTo: view.readableContentGuide.leadingAnchor),
            stack.trailingAnchor.constraint(equalTo: view.readableContentGuide.trailingAnchor),
            tray.leadingAnchor.constraint(equalTo: view.leadingAnchor),
            tray.trailingAnchor.constraint(equalTo: view.trailingAnchor),
            tray.bottomAnchor.constraint(equalTo: view.bottomAnchor),
            line.topAnchor.constraint(equalTo: tray.topAnchor),
            line.leadingAnchor.constraint(equalTo: tray.leadingAnchor),
            line.trailingAnchor.constraint(equalTo: tray.trailingAnchor),
            getButton.topAnchor.constraint(equalTo: tray.topAnchor, constant: 14),
            getButton.centerXAnchor.constraint(equalTo: tray.centerXAnchor),
            getButton.leadingAnchor.constraint(greaterThanOrEqualTo: tray.safeAreaLayoutGuide.leadingAnchor, constant: 20),
            getButton.trailingAnchor.constraint(lessThanOrEqualTo: tray.safeAreaLayoutGuide.trailingAnchor, constant: -20),
            width,
            note.topAnchor.constraint(equalTo: getButton.bottomAnchor, constant: 10),
            note.leadingAnchor.constraint(equalTo: getButton.leadingAnchor),
            note.trailingAnchor.constraint(equalTo: getButton.trailingAnchor),
            note.bottomAnchor.constraint(equalTo: tray.safeAreaLayoutGuide.bottomAnchor, constant: -12),
        ])
        updateTile()
    }

    // ---- content ----

    /// The manager's tile, "iBD2ModManager <newest>" and the player's version.
    private func header() -> UIView {
        tile.contentMode = .center
        tile.setContentHuggingPriority(.required, for: .horizontal)
        tile.setContentCompressionResistancePriority(.required, for: .horizontal)
        let name = Self.label("iBD2ModManager \(releases.first?.version ?? "")", font: .preferredFont(forTextStyle: .title3).withTraits(.traitBold))
        let mine = Self.label(L.yourVersion.f(current), font: .preferredFont(forTextStyle: .subheadline), color: .secondaryLabel)
        let texts = UIStackView(arrangedSubviews: [name, mine])
        texts.axis = .vertical
        texts.spacing = 2
        let row = UIStackView(arrangedSubviews: [tile, texts])
        row.axis = .horizontal
        row.alignment = .center
        row.spacing = 14
        return row
    }

    /// One release: version, Beta, date; the title; the blocks.
    private func section(_ r: UpdateManifest.Release) -> UIView {
        let version = Self.label(r.version, font: .preferredFont(forTextStyle: .headline))
        version.numberOfLines = 1
        version.setContentHuggingPriority(.required, for: .horizontal)
        version.setContentCompressionResistancePriority(.required, for: .horizontal)
        var line: [UIView] = [version]
        if r.prerelease {
            let beta = BadgeLabel()
            beta.set(L.beta.s, color: .systemOrange)
            beta.setContentHuggingPriority(.required, for: .horizontal)
            beta.setContentCompressionResistancePriority(.required, for: .horizontal)
            line.append(beta)
        }
        let date = Self.label(Self.date(r.date), font: .preferredFont(forTextStyle: .subheadline), color: .secondaryLabel)
        date.numberOfLines = 1
        date.textAlignment = .right
        date.setContentHuggingPriority(.defaultLow, for: .horizontal)
        line.append(date)
        let top = UIStackView(arrangedSubviews: line)
        top.axis = .horizontal
        top.alignment = .center
        top.spacing = 8

        let s = UIStackView(arrangedSubviews: [top])
        s.axis = .vertical
        s.spacing = 8
        if !r.title.isEmpty {
            let title = Self.label(r.title, font: .preferredFont(forTextStyle: .body))
            s.addArrangedSubview(title)
            s.setCustomSpacing(4, after: top)
        }
        var previous: UIView? = s.arrangedSubviews.last
        for b in r.blocks {
            let v: UIView
            switch b.kind {
            case .heading:
                v = Self.label(b.text, font: .preferredFont(forTextStyle: .subheadline).withTraits(.traitBold))
                if let p = previous { s.setCustomSpacing(16, after: p) }
            case .item:
                v = Self.item(b.text)
            case .text:
                v = Self.label(b.text, font: .preferredFont(forTextStyle: .subheadline))
                if let p = previous, p !== top { s.setCustomSpacing(12, after: p) }
            }
            s.addArrangedSubview(v)
            previous = v
        }
        return s
    }

    /// A bulleted item: the bullet hangs, wrapped lines start under the text.
    private static func item(_ text: String) -> UIView {
        let font = UIFont.preferredFont(forTextStyle: .subheadline)
        let bullet = label("•", font: font, color: .secondaryLabel)
        bullet.numberOfLines = 1
        bullet.setContentHuggingPriority(.required, for: .horizontal)
        bullet.setContentCompressionResistancePriority(.required, for: .horizontal)
        let row = UIStackView(arrangedSubviews: [bullet, label(text, font: font)])
        row.axis = .horizontal
        row.alignment = .firstBaseline
        row.spacing = 8
        return row
    }

    private static func label(_ text: String, font: UIFont, color: UIColor = .label) -> UILabel {
        let l = UILabel()
        l.text = text
        l.font = font
        l.adjustsFontForContentSizeCategory = true
        l.textColor = color
        l.numberOfLines = 0
        return l
    }

    private func separator() -> UIView {
        let v = UIView()
        v.backgroundColor = .separator
        v.translatesAutoresizingMaskIntoConstraints = false
        v.heightAnchor.constraint(equalToConstant: 1 / max(1, traitCollection.displayScale)).isActive = true
        return v
    }

    /// "Dec 14, 2026" in the manager's language; the text as written when it is not a yyyy-MM-dd date.
    private static func date(_ s: String?) -> String {
        guard let s = s, !s.isEmpty else { return "" }
        let parse = DateFormatter()
        parse.locale = Locale(identifier: "en_US_POSIX")
        parse.timeZone = TimeZone(identifier: "UTC")
        parse.dateFormat = "yyyy-MM-dd"
        guard let d = parse.date(from: s) else { return s }
        let f = DateFormatter()
        f.locale = L10n.locale
        f.timeZone = TimeZone(identifier: "UTC")
        f.dateStyle = .medium
        f.timeStyle = .none
        return f.string(from: d)
    }

    private func updateTile() {
        let side: CGFloat = 52
        tile.image = ["puzzlepiece.extension.fill", "puzzlepiece.fill"].lazy
            .compactMap { Tiles.image($0, color: .systemIndigo, side: side, traits: self.traitCollection) }.first
        tile.frame.size = CGSize(width: side, height: side)
    }

    override func traitCollectionDidChange(_ previous: UITraitCollection?) {
        super.traitCollectionDidChange(previous)
        if previous?.userInterfaceStyle != traitCollection.userInterfaceStyle { updateTile() }
    }

    // ---- going away ----

    @objc private func getTapped() {
        guard !done else { return }
        get()
        close("Get the Update")
    }

    @objc private func closeTapped() { close("close button") }

    @objc private func escapePressed() { close("Esc") }

    /// Reports `how` and dismisses the sheet.
    func close(_ how: String) {
        report(how)
        let presented = navigationController ?? self
        if presented.presentingViewController != nil, !presented.isBeingDismissed { presented.dismiss(animated: how != "preview route") }
    }

    private func report(_ how: String) {
        guard !done else { return }
        done = true
        finished(how)
    }

    nonisolated func presentationControllerDidDismiss(_ presentationController: UIPresentationController) {
        MainActor.assumeIsolated { report("swipe") }
    }

    override func viewDidDisappear(_ animated: Bool) {
        super.viewDidDisappear(animated)
        guard navigationController?.isBeingDismissed ?? isBeingDismissed else { return }
        // after a swipe the presentation controller's delegate says so first
        DispatchQueue.main.async { MainActor.assumeIsolated { self.report("closed with the panel") } }
    }

    // ---- keyboard ----

    /// First responder, so Esc closes the sheet and the shortcut's key command (on the root view controller, up the
    /// responder chain) still reaches the overlay.
    override var canBecomeFirstResponder: Bool { true }

    override var keyCommands: [UIKeyCommand]? {
        [UIKeyCommand(input: UIKeyCommand.inputEscape, modifierFlags: [], action: #selector(escapePressed))]
    }

    override func viewDidAppear(_ animated: Bool) {
        super.viewDidAppear(animated)
        becomeFirstResponder()
    }
}
