// Common.swift — small UIKit building blocks shared by the panel's pages: preference keys, system colors, haptics,
// the tab list, bar appearance, empty states, settings-style icon tiles, badges, the in-panel confirmation dialog and
// the two toasts (in the panel; over the game while the panel is closed).
//
// Why UIKit: PlayCover stamps the game binary "sdk 14.0", so UIKit and SwiftUI run in their linked-before-iOS-15
// mode inside the game. SwiftUI's Menu/Picker, .searchable, toolbars, sheets and List performance break there;
// plain UIKit (UITableView, UIMenu, UISearchBar, pushes inside the panel) behaves the same in both hosts.
import UIKit

/// Keys of the manager's preferences (Prefs: bd2ml_pref_get/set, manager.db table `settings`). The preview hosts' tab
/// route is not a preference: see PanelRoute.
enum UIPrefs {
    /// en | kr | jp | cn | tw (UI text and character names); absent = Automatic (the game's language, else the system's).
    static let language = "ui.language"
    /// Last tab (mods | characters | settings).
    static let tab = "ui.tab"
    /// The Logs page's level filter: "problems" = warnings and errors only; absent = every line.
    static let logLevel = "ui.log_level"
    static let charactersModdedOnly = "ui.characters_modded_only"
    /// The Mods tab's view: types | folders; absent = types.
    static let modsView = "ui.mods_view"
    /// The folders the Mods tab's Folders view shows open (JSON array of paths below mods/; absent = all closed).
    static let modsOpenFolders = "ui.mods_open_folders"
    static let hideButton = "ui.hide_button"
    /// Floating button position as fractions of the usable area.
    static let buttonX = "ui.button_x"
    static let buttonY = "ui.button_y"
    static let hintShown = "ui.hint_shown"
    /// The keyboard shortcut that opens and closes the manager, e.g. "cmd+shift+m"; absent = ⌘⇧M (KeyShortcut).
    static let toggleShortcut = "ui.toggle_shortcut"
    /// The three-finger gesture that does the same: double_tap | swipe_up | swipe_down | swipe_left | swipe_right;
    /// absent = double_tap (ToggleGesture).
    static let toggleGesture = "ui.toggle_gesture"
    /// The mod rels of the registry as the manager last saw it (JSON array): the launch summary compares with it
    /// (ModWatch, AutoRescan.swift).
    static let knownMods = "ui.known_mods"
    /// Archives in the top level of mods/ that could not be imported (JSON object by file name: size, modification
    /// time in ms, reason), so an unchanged one is not tried again at every launch (ArchiveSweep, ModsFolder.swift).
    static let archiveFailures = "ui.archive_failures"
    /// "Skip importing duplicate mods" on the Import page ("1"/"0", absent = on; ImportOptions).
    static let skipDuplicates = "ui.skip_duplicates"
    /// "Activate Imported Mods" on the Import page ("1"/"0", absent = on; ImportOptions).
    static let activateImported = "ui.activate_imported"
    /// Content hash per mod folder (JSON object rel -> "<sig hex> <sha-256 hex> <bytes>"; ModHashes).
    static let modHashes = "ui.mod_hashes"
    /// The import history (JSON array of {rel, name, target, source, time}; ImportHistory).
    static let importLog = "ui.import_log"
    /// When the user agreement was accepted, ISO 8601 ("2026-11-06T09:41:00Z"; Settings › About › User Agreement shows
    /// it). The core keeps the accepted version itself (`agreement`, bd2ml_agreement_accept).
    static let agreementAt = "ui.agreement_at"
    /// The one-time support prompt (SupportPrompt): when counting began (ISO 8601, the first import seen), the seconds
    /// of play with mods counted so far, and when the prompt was shown (it never shows again).
    static let supportSince = "ui.support_since"
    static let supportActiveSeconds = "ui.support_active_s"
    static let supportPrompted = "ui.support_prompted"
    /// The folder the Import page's pickers open in: where the last picked files or folder came from (a path; 0.7.1).
    static let importFolder = "ui.import_folder"
    /// The update check (UpdateCheck): when it last succeeded (ISO 8601), the site and ETag of versions.json, the file as
    /// fetched (so Settings and the sheet work offline), and the newest version whose sheet was dismissed (it shows
    /// again only for a newer one).
    static let updateChecked = "ui.update_checked"
    static let updateSite = "ui.update_site"
    static let updateETag = "ui.update_etag"
    static let updateManifest = "ui.update_manifest"
    static let updateDismissed = "ui.update_dismissed"

    /// Every key above (Export Diagnostics lists them in settings.txt).
    static let all = [language, tab, logLevel, charactersModdedOnly, modsView, modsOpenFolders, hideButton, buttonX,
                      buttonY, hintShown, toggleShortcut, toggleGesture, knownMods, archiveFailures, skipDuplicates, activateImported,
                      modHashes, importLog, agreementAt, supportSince, supportActiveSeconds, supportPrompted, importFolder,
                      updateChecked, updateSite, updateETag, updateManifest, updateDismissed]
}

/// System colors only, so light/dark mode and increased contrast work everywhere.
enum Palette {
    static let ok = UIColor.systemGreen
    static let warn = UIColor.systemOrange
    static let bad = UIColor.systemRed
    static let info = UIColor.systemBlue
    static let muted = UIColor.systemGray
}

/// Native haptics; no-ops on the Mac.
@MainActor
enum Haptics {
    static func success() { UINotificationFeedbackGenerator().notificationOccurred(.success) }
    static func warning() { UINotificationFeedbackGenerator().notificationOccurred(.warning) }
    static func tap() { UISelectionFeedbackGenerator().selectionChanged() }
}

enum PanelTab: String, CaseIterable {
    case mods, characters, settings

    var title: String {
        switch self {
        case .mods: return L.tabMods.s
        case .characters: return L.tabCharacters.s
        case .settings: return L.tabSettings.s
        }
    }

    var symbol: String {
        switch self {
        case .mods: return "square.stack.3d.up.fill"
        case .characters: return "person.2.fill"
        case .settings: return "gearshape.fill"
        }
    }
}

/// Filter of the Mods tab ("Show" part of the filter menu), per target.
enum ModStateFilter: String, CaseIterable {
    case all, enabled, off, problems, compat

    var label: String {
        switch self {
        case .all: return L.filterAll.s
        case .enabled: return L.filterInUse.s
        case .off: return L.filterOff.s
        case .problems: return L.filterProblems.s
        case .compat: return L.filterCompat.s
        }
    }

    var symbol: String {
        switch self {
        case .all: return "square.stack.3d.up"
        case .enabled: return "checkmark.circle"
        case .off: return "circle.slash"
        case .problems: return "exclamationmark.triangle"
        case .compat: return ModCompat.symbol
        }
    }
}

/// The mark of a mod made for an older game version (ModEntry.compat): one tint and one symbol wherever it shows.
/// Cautionary orange, not the error red, because such a mod loads and works. On a row that shows an error the
/// error wins and the mark stays off.
enum ModCompat {
    static let color = Palette.warn
    static let symbol = "clock.arrow.circlepath"

    /// A Spine version as the core gives it (major * 100 + minor) in the form the mod page's note shows: 401 -> "4.1".
    static func version(_ v: Int) -> String { "\(v / 100).\(v % 100)" }
}

/// Explicit bar appearances: in the legacy (sdk 14) mode the defaults differ from a modern app (transparent
/// scroll-edge bars, odd tab bar background), so every bar the panel owns is configured on the instance. Instance
/// level on purpose: global appearance proxies would leak into the game's own UIKit, if it has any.
@MainActor
enum BarStyle {
    static func apply(to nav: UINavigationController) {
        let a = UINavigationBarAppearance()
        a.configureWithDefaultBackground()
        nav.navigationBar.standardAppearance = a
        nav.navigationBar.compactAppearance = a
        nav.navigationBar.scrollEdgeAppearance = a
        if #available(iOS 15.0, *) { nav.navigationBar.compactScrollEdgeAppearance = a }
        nav.navigationBar.prefersLargeTitles = false
    }

    static func apply(to bar: UITabBar) {
        let a = UITabBarAppearance()
        a.configureWithDefaultBackground()
        bar.standardAppearance = a
        if #available(iOS 15.0, *) { bar.scrollEdgeAppearance = a }
    }
}

extension UIViewController {
    var isOnScreen: Bool { isViewLoaded && view.window != nil }
}

// MARK: - Confirmations

@MainActor
enum Alerts {
    struct Choice {
        let title: String
        let style: UIAlertAction.Style
        let handler: @MainActor () -> Void
        init(_ title: String, _ style: UIAlertAction.Style = .default, _ handler: @escaping @MainActor () -> Void) {
            self.title = title
            self.style = style
            self.handler = handler
        }
    }

    /// Centered dialog with the choices and Cancel, drawn by the panel itself (ConfirmationController) over the whole
    /// overlay window. Never UIAlertController: see ConfirmationController for why.
    static func confirm(_ vc: UIViewController, title: String, message: String?, choices: [Choice],
                        onCancel: (@MainActor () -> Void)? = nil) {
        present(ConfirmationController(title: title, message: message, choices: choices,
                                       cancel: Choice(L.cancel.s, .cancel) { onCancel?() }), from: vc)
    }

    /// Centered dialog with a single OK button (a failure the user should notice).
    static func notice(_ vc: UIViewController, title: String, message: String?) {
        present(ConfirmationController(title: title, message: message, choices: [], cancel: Choice(L.ok.s, .cancel) {}),
                from: vc)
    }

    /// From the top of the window's presentation chain, so the dialog covers the panel and its backdrop.
    private static func present(_ c: ConfirmationController, from vc: UIViewController) {
        var presenter: UIViewController = vc.view.window?.rootViewController ?? vc
        while let p = presenter.presentedViewController, !p.isBeingDismissed { presenter = p }
        if presenter is ConfirmationController { return }   // one dialog at a time (double tap on a row)
        presenter.present(c, animated: true)
    }
}

/// The panel's alert. Mac Catalyst turns a UIAlertController into a native AppKit sheet on the window; under PlayCover,
/// PlayTools converts every mouse click into a touch in the key UIWindow (the overlay) at the cursor position, so the
/// sheet's buttons never receive a click and the dialog can neither be cancelled nor confirmed (the touch lands on
/// UIKit's empty presentation container behind the sheet). This dialog is plain UIKit inside the overlay window:
/// touches, VoiceOver / macOS AXPress and the keyboard (Esc = cancel, Return = the only non-destructive choice) reach
/// it, and drawHierarchy snapshots show it.
final class ConfirmationController: UIViewController {
    private let titleText: String
    private let message: String?
    private let choices: [Alerts.Choice]
    private let cancel: Alerts.Choice
    private var resolved = false
    private let card = UIVisualEffectView(effect: UIBlurEffect(style: .systemThickMaterial))

    init(title: String, message: String?, choices: [Alerts.Choice], cancel: Alerts.Choice) {
        titleText = title
        self.message = message
        self.choices = choices
        self.cancel = cancel
        super.init(nibName: nil, bundle: nil)
        modalPresentationStyle = .overFullScreen
        modalTransitionStyle = .crossDissolve
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    override func viewDidLoad() {
        super.viewDidLoad()
        view.backgroundColor = UIColor.black.withAlphaComponent(0.32)

        card.layer.cornerRadius = 14
        card.layer.cornerCurve = .continuous
        card.layer.masksToBounds = true
        card.accessibilityViewIsModal = true
        card.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(card)

        let titleLabel = UILabel()
        titleLabel.text = titleText
        titleLabel.font = UIFont.preferredFont(forTextStyle: .headline)
        titleLabel.textColor = .label
        titleLabel.textAlignment = .center
        titleLabel.numberOfLines = 0
        titleLabel.accessibilityTraits = .header
        let texts = UIStackView(arrangedSubviews: [titleLabel])
        texts.axis = .vertical
        texts.spacing = 6
        if let m = message, !m.isEmpty {
            let messageLabel = UILabel()
            messageLabel.text = m
            messageLabel.font = .preferredFont(forTextStyle: .footnote)
            messageLabel.textColor = .label
            messageLabel.textAlignment = .center
            messageLabel.numberOfLines = 0
            texts.addArrangedSubview(messageLabel)
        }
        texts.isLayoutMarginsRelativeArrangement = true
        texts.directionalLayoutMargins = NSDirectionalEdgeInsets(top: 20, leading: 16, bottom: 18, trailing: 16)

        // Two buttons side by side (Cancel first, like iOS); one or three and more stacked with Cancel last.
        let buttons = UIStackView()
        if choices.count == 1 {
            buttons.axis = .horizontal
            buttons.distribution = .fillEqually
            buttons.addArrangedSubview(button(cancel, index: -1, lineAbove: false))
            buttons.addArrangedSubview(button(choices[0], index: 0, lineAbove: false))
        } else {
            buttons.axis = .vertical
            for (i, c) in choices.enumerated() { buttons.addArrangedSubview(button(c, index: i, lineAbove: i > 0)) }
            buttons.addArrangedSubview(button(cancel, index: -1, lineAbove: !choices.isEmpty))
        }
        let column = UIStackView(arrangedSubviews: [texts, hairline(), buttons])
        column.axis = .vertical
        column.translatesAutoresizingMaskIntoConstraints = false
        card.contentView.addSubview(column)

        let width = card.widthAnchor.constraint(equalToConstant: 300)
        width.priority = .defaultHigh
        NSLayoutConstraint.activate([
            card.centerXAnchor.constraint(equalTo: view.centerXAnchor),
            card.centerYAnchor.constraint(equalTo: view.centerYAnchor),
            width,
            card.widthAnchor.constraint(lessThanOrEqualTo: view.widthAnchor, constant: -40),
            card.heightAnchor.constraint(lessThanOrEqualTo: view.heightAnchor, constant: -40),
            column.topAnchor.constraint(equalTo: card.contentView.topAnchor),
            column.bottomAnchor.constraint(equalTo: card.contentView.bottomAnchor),
            column.leadingAnchor.constraint(equalTo: card.contentView.leadingAnchor),
            column.trailingAnchor.constraint(equalTo: card.contentView.trailingAnchor),
        ])
        if choices.count == 1 {
            let line = hairline(vertical: true)
            buttons.addSubview(line)
            NSLayoutConstraint.activate([
                line.centerXAnchor.constraint(equalTo: buttons.centerXAnchor),
                line.topAnchor.constraint(equalTo: buttons.topAnchor),
                line.bottomAnchor.constraint(equalTo: buttons.bottomAnchor),
            ])
        }
    }

    /// A full-width text button (tag = choice index, -1 = cancel), optionally under a hairline.
    private func button(_ c: Alerts.Choice, index: Int, lineAbove: Bool) -> UIView {
        var cfg = UIButton.Configuration.plain()
        cfg.title = c.title
        cfg.titleAlignment = .center
        cfg.contentInsets = NSDirectionalEdgeInsets(top: 11, leading: 12, bottom: 11, trailing: 12)
        if c.style == .destructive { cfg.baseForegroundColor = .systemRed }
        let body = UIFont.preferredFont(forTextStyle: .body)
        let font = c.style == .cancel ? body.withTraits(.traitBold) : body
        cfg.titleTextAttributesTransformer = UIConfigurationTextAttributesTransformer { a in
            var out = a
            out.font = font
            return out
        }
        let b = UIButton(configuration: cfg)
        b.tag = index
        b.accessibilityLabel = c.title
        b.addTarget(self, action: #selector(tapped(_:)), for: .touchUpInside)
        b.heightAnchor.constraint(greaterThanOrEqualToConstant: 44).isActive = true
        guard lineAbove else { return b }
        let wrap = UIView()
        b.translatesAutoresizingMaskIntoConstraints = false
        wrap.addSubview(b)
        let line = hairline()
        wrap.addSubview(line)
        NSLayoutConstraint.activate([
            b.topAnchor.constraint(equalTo: wrap.topAnchor),
            b.bottomAnchor.constraint(equalTo: wrap.bottomAnchor),
            b.leadingAnchor.constraint(equalTo: wrap.leadingAnchor),
            b.trailingAnchor.constraint(equalTo: wrap.trailingAnchor),
            line.topAnchor.constraint(equalTo: wrap.topAnchor),
            line.leadingAnchor.constraint(equalTo: wrap.leadingAnchor),
            line.trailingAnchor.constraint(equalTo: wrap.trailingAnchor),
        ])
        return wrap
    }

    private func hairline(vertical: Bool = false) -> UIView {
        let v = UIView()
        v.backgroundColor = .separator
        v.isUserInteractionEnabled = false
        v.translatesAutoresizingMaskIntoConstraints = false
        let w = 1 / max(1, traitCollection.displayScale)
        if vertical {
            v.widthAnchor.constraint(equalToConstant: w).isActive = true
        } else {
            v.heightAnchor.constraint(equalToConstant: w).isActive = true
        }
        return v
    }

    @objc private func tapped(_ b: UIButton) {
        finish(b.tag < 0 ? cancel : choices[b.tag])
    }

    private func finish(_ c: Alerts.Choice) {
        guard !resolved else { return }
        resolved = true
        let h = c.handler
        // The handler runs once the dialog is gone, so it may present another one or pop the page below.
        dismiss(animated: true) { h() }
    }

    // ---- keyboard ----

    override var canBecomeFirstResponder: Bool { true }

    override func viewDidAppear(_ animated: Bool) {
        super.viewDidAppear(animated)
        becomeFirstResponder()
        UIAccessibility.post(notification: .screenChanged, argument: card)
    }

    override var keyCommands: [UIKeyCommand]? {
        [UIKeyCommand(input: UIKeyCommand.inputEscape, modifierFlags: [], action: #selector(escapePressed)),
         UIKeyCommand(input: "\r", modifierFlags: [], action: #selector(returnPressed))]
    }

    @objc private func escapePressed() { finish(cancel) }

    /// Return: OK on a notice, the choice when there is exactly one and it is not destructive; nothing otherwise.
    @objc private func returnPressed() {
        if choices.isEmpty { finish(cancel) } else if choices.count == 1, choices[0].style != .destructive { finish(choices[0]) }
    }

    override func accessibilityPerformEscape() -> Bool {
        finish(cancel)
        return true
    }

    /// Closed without a choice (the panel was hidden, which dismisses whatever it presents): counts as Cancel.
    override func viewDidDisappear(_ animated: Bool) {
        super.viewDidDisappear(animated)
        if !resolved {
            resolved = true
            cancel.handler()
        }
    }
}

// MARK: - Empty state (ContentUnavailableView look)

final class EmptyStateView: UIView {
    private let stack = UIStackView()
    private let icon = UIImageView()
    private let titleLabel = UILabel()
    /// The message: a text view (TextKit 1, for the tap's hit test) so a part of it can be a link (EmptyState.link).
    private let messageView: UITextView = {
        if #available(iOS 16.0, *) { return UITextView(usingTextLayoutManager: false) }
        return UITextView()
    }()
    private let button = UIButton(type: .system)
    private var action: (@MainActor () -> Void)?
    private var message = ""
    private var link: FormLink?
    private var linkRange = NSRange(location: NSNotFound, length: 0)

    init() {
        super.init(frame: .zero)
        icon.preferredSymbolConfiguration = UIImage.SymbolConfiguration(pointSize: 44, weight: .regular)
        icon.tintColor = .secondaryLabel
        icon.contentMode = .scaleAspectFit
        titleLabel.font = UIFont.preferredFont(forTextStyle: .title2).withTraits(.traitBold)
        titleLabel.textColor = .label
        titleLabel.textAlignment = .center
        titleLabel.numberOfLines = 0
        messageView.isEditable = false
        messageView.isSelectable = false
        messageView.isScrollEnabled = false
        messageView.backgroundColor = .clear
        messageView.textContainerInset = .zero
        messageView.textContainer.lineFragmentPadding = 0
        messageView.addGestureRecognizer(UITapGestureRecognizer(target: self, action: #selector(messageTapped(_:))))
        button.titleLabel?.font = .preferredFont(forTextStyle: .body)
        button.addTarget(self, action: #selector(tapped), for: .touchUpInside)
        stack.axis = .vertical
        stack.alignment = .center
        stack.spacing = 10
        for v in [icon, titleLabel, messageView, button] as [UIView] { stack.addArrangedSubview(v) }
        stack.setCustomSpacing(16, after: messageView)
        stack.translatesAutoresizingMaskIntoConstraints = false
        addSubview(stack)
        NSLayoutConstraint.activate([
            stack.centerXAnchor.constraint(equalTo: centerXAnchor),
            stack.centerYAnchor.constraint(equalTo: centerYAnchor),
            stack.leadingAnchor.constraint(greaterThanOrEqualTo: leadingAnchor, constant: 32),
            stack.trailingAnchor.constraint(lessThanOrEqualTo: trailingAnchor, constant: -32),
            stack.widthAnchor.constraint(lessThanOrEqualToConstant: 420),
        ])
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    func configure(_ s: EmptyState) {
        icon.image = UIImage(systemName: s.symbol)
        titleLabel.text = s.title
        message = s.message
        link = s.link
        renderMessage()
        button.setTitle(s.buttonTitle, for: .normal)
        button.isHidden = s.buttonTitle == nil
        button.accessibilityLabel = s.buttonTitle
        action = s.action
    }

    @objc private func tapped() { action?() }

    private func renderMessage() {
        let p = NSMutableParagraphStyle()
        p.alignment = .center
        let font = UIFont.preferredFont(forTextStyle: .callout, compatibleWith: traitCollection)
        let s = NSMutableAttributedString(string: message, attributes: [.font: font, .foregroundColor: UIColor.secondaryLabel,
                                                                        .paragraphStyle: p])
        if let l = link, let r = message.range(of: l.text) {
            linkRange = NSRange(r, in: message)
            s.addAttribute(.foregroundColor, value: UIColor.link, range: linkRange)
        } else {
            linkRange = NSRange(location: NSNotFound, length: 0)
        }
        messageView.attributedText = s
        messageView.isAccessibilityElement = true
        messageView.accessibilityLabel = message
        messageView.accessibilityTraits = link == nil ? .staticText : .link
    }

    override func traitCollectionDidChange(_ previous: UITraitCollection?) {
        super.traitCollectionDidChange(previous)
        if previous?.preferredContentSizeCategory != traitCollection.preferredContentSizeCategory { renderMessage() }
    }

    /// A tap on the link's part of the message runs the link (as FormLinkFooterView).
    @objc private func messageTapped(_ g: UITapGestureRecognizer) {
        guard linkRange.location != NSNotFound else { return }
        let lm = messageView.layoutManager, tc = messageView.textContainer
        let p = g.location(in: messageView)
        let glyph = lm.glyphIndex(for: p, in: tc)
        let box = lm.boundingRect(forGlyphRange: NSRange(location: glyph, length: 1), in: tc)
        guard box.insetBy(dx: -8, dy: -6).contains(p), NSLocationInRange(lm.characterIndexForGlyph(at: glyph), linkRange) else { return }
        link?.action()
    }

    override func accessibilityActivate() -> Bool {
        guard let l = link else { return false }
        l.action()
        return true
    }
}

struct EmptyState {
    var symbol: String
    var title: String
    var message: String
    var buttonTitle: String? = nil
    var action: (@MainActor () -> Void)? = nil
    /// A part of the message that is a link (in the link colour; a tap runs its action).
    var link: FormLink? = nil
}

extension UIFont {
    func withTraits(_ t: UIFontDescriptor.SymbolicTraits) -> UIFont {
        guard let d = fontDescriptor.withSymbolicTraits(t) else { return self }
        return UIFont(descriptor: d, size: 0)
    }

    /// The log's text size, for Logs and Status: three quarters of `style` at the default text size (owner,
    /// 2026-11-07: the caption size was too big for the log, half of it too small; 2026-11-08: Status the same),
    /// following Dynamic Type from there.
    static func logSized(_ style: UIFont.TextStyle, _ make: (CGFloat) -> UIFont) -> UIFont {
        let base = UIFont.preferredFont(forTextStyle: style,
                                        compatibleWith: UITraitCollection(preferredContentSizeCategory: .large)).pointSize
        return UIFontMetrics(forTextStyle: style).scaledFont(for: make(base * 0.75))
    }

    static func monospaced(_ style: UIFont.TextStyle, weight: UIFont.Weight = .regular) -> UIFont {
        let size = UIFont.preferredFont(forTextStyle: style).pointSize
        return UIFontMetrics(forTextStyle: style).scaledFont(for: .monospacedSystemFont(ofSize: size, weight: weight))
    }
}

// MARK: - Settings-style icon tiles

@MainActor
enum Tiles {
    private static var cache: [String: UIImage] = [:]

    /// A white SF Symbol (or a `Glyphs` name) on a rounded square of `color`, rendered once per
    /// symbol/color/size/appearance.
    static func image(_ symbol: String, color: UIColor, side: CGFloat = 29, traits: UITraitCollection) -> UIImage? {
        let dark = traits.userInterfaceStyle == .dark
        let resolved = color.resolvedColor(with: traits)
        let key = "\(symbol)|\(resolved.hashValue)|\(side)|\(dark)"
        if let i = cache[key] { return i }
        let glyph = Glyphs.path(symbol, side: side * 0.62)
        let cfg = UIImage.SymbolConfiguration(pointSize: side * 0.48, weight: .semibold)
        let sym = glyph == nil ? UIImage(systemName: symbol, withConfiguration: cfg)?.withTintColor(.white, renderingMode: .alwaysOriginal) : nil
        guard glyph != nil || sym != nil else { return nil }
        let fmt = UIGraphicsImageRendererFormat()
        fmt.scale = max(2, traits.displayScale)
        let img = UIGraphicsImageRenderer(size: CGSize(width: side, height: side), format: fmt).image { _ in
            resolved.setFill()
            UIBezierPath(roundedRect: CGRect(x: 0, y: 0, width: side, height: side), cornerRadius: side * 0.24).fill()
            if let g = glyph {
                let b = g.bounds
                g.apply(CGAffineTransform(translationX: (side - b.width) / 2 - b.minX, y: (side - b.height) / 2 - b.minY))
                UIColor.white.setFill()
                g.fill()
            } else if let sym = sym {
                let s = sym.size
                sym.draw(in: CGRect(x: (side - s.width) / 2, y: (side - s.height) / 2, width: s.width, height: s.height))
            }
        }
        cache[key] = img
        return img
    }

    static func image(for type: ModType, side: CGFloat = 29, traits: UITraitCollection) -> UIImage? {
        image(type.symbol, color: type.color, side: side, traits: traits)
    }
}

/// Marks SF Symbols does not have, drawn from SVG path data (no image files). Use the name as `FormRow.symbol` with a
/// `tile`, and Tiles draws it white in the tile.
enum Glyphs {
    static let gitlab = "glyph.gitlab"
    static let gitlabTile = UIColor(red: 0.99, green: 0.43, blue: 0.15, alpha: 1)

    static let github = "glyph.github"
    /// GitHub's mark color: near-black, lifted in dark mode so the tile stands out from the cell.
    static let githubTile = UIColor { $0.userInterfaceStyle == .dark ? UIColor(red: 0.27, green: 0.30, blue: 0.34, alpha: 1)
                                                                      : UIColor(red: 0.14, green: 0.16, blue: 0.18, alpha: 1) }

    /// Both marks use a 16×16 box with arcs written as curves.
    private static let paths: [String: String] = [
        github: "M8 0C3.58 0 0 3.58 0 8c0 3.54 2.29 6.53 5.47 7.59.4.07.55-.17.55-.38 0-.19-.01-.82-.01-1.49-2.01.37-2.53-.49-2.69-.94-.09-.23-.48-.94-.82-1.13-.28-.15-.68-.52-.01-.53.63-.01 1.08.58 1.23.82.72 1.21 1.87.87 2.33.66.07-.52.28-.87.51-1.07-1.78-.2-3.64-.89-3.64-3.95 0-.87.31-1.59.82-2.15-.08-.2-.36-1.02.08-2.12 0 0 .67-.21 2.2.82.64-.18 1.32-.27 2-.27.68 0 1.36.09 2 .27 1.53-1.04 2.2-.82 2.2-.82.44 1.1.16 1.92.08 2.12.51.56.82 1.27.82 2.15 0 3.07-1.87 3.75-3.65 3.95.29.25.54.73.54 1.48 0 1.07-.01 1.93-.01 2.2 0 .21.15.46.55.38C13.71 14.53 16 11.54 16 8c0-4.42-3.58-8-8-8z",
        gitlab: "M15.734 6.395L15.711 6.338L13.533 0.654C13.489 0.543 13.411 0.448 13.309 0.384C13.101 0.255 12.835 0.27 12.643 0.42C12.55 0.496 12.482 0.598 12.449 0.713L10.979 5.212L5.025 5.212L3.555 0.713C3.523 0.598 3.455 0.495 3.361 0.419C3.169 0.269 2.902 0.255 2.695 0.384C2.594 0.448 2.515 0.542 2.471 0.653L0.289 6.334L0.267 6.392C-0.377 8.075 0.17 9.98 1.608 11.065L1.616 11.071L1.636 11.085L4.953 13.57L6.595 14.812L7.594 15.567C7.835 15.749 8.167 15.749 8.407 15.567L9.407 14.812L11.048 13.57L14.386 11.07L14.394 11.064C15.829 9.979 16.375 8.076 15.734 6.395Z"
    ]
    private static let viewBox: CGFloat = 16

    /// The glyph `name` scaled to `side` points (origin top left), or nil when `name` is not a glyph.
    static func path(_ name: String, side: CGFloat) -> UIBezierPath? {
        guard let d = paths[name] else { return nil }
        let p = parse(d)
        p.apply(CGAffineTransform(scaleX: side / viewBox, y: side / viewBox))
        return p
    }

    /// The subset of SVG path syntax the glyphs use: M L H V C Z, absolute and relative, with repeated arguments.
    private static func parse(_ d: String) -> UIBezierPath {
        let re = try! NSRegularExpression(pattern: "[MmLlHhVvCcZz]|[-+]?(?:\\d*\\.\\d+|\\d+\\.?)(?:[eE][-+]?\\d+)?")
        let ns = d as NSString
        let tokens = re.matches(in: d, range: NSRange(location: 0, length: ns.length)).map { ns.substring(with: $0.range) }
        let p = UIBezierPath()
        var i = 0, cmd: Character = "M"
        var cur = CGPoint.zero, start = CGPoint.zero
        func num() -> CGFloat { defer { i += 1 }; return i < tokens.count ? CGFloat(Double(tokens[i]) ?? 0) : 0 }
        func pt(_ rel: Bool) -> CGPoint { let x = num(), y = num(); return rel ? CGPoint(x: cur.x + x, y: cur.y + y) : CGPoint(x: x, y: y) }
        while i < tokens.count {
            if let c = tokens[i].first, c.isLetter {
                cmd = c
                i += 1
                if c == "Z" || c == "z" { p.close(); cur = start; continue }
            }
            let rel = cmd.isLowercase
            switch cmd {
            case "M", "m":
                cur = pt(rel); start = cur; p.move(to: cur)
                cmd = rel ? "l" : "L"
            case "L", "l": cur = pt(rel); p.addLine(to: cur)
            case "H", "h": let x = num(); cur.x = rel ? cur.x + x : x; p.addLine(to: cur)
            case "V", "v": let y = num(); cur.y = rel ? cur.y + y : y; p.addLine(to: cur)
            case "C", "c":
                let c1 = pt(rel), c2 = pt(rel), e = pt(rel)
                p.addCurve(to: e, controlPoint1: c1, controlPoint2: c2)
                cur = e
            default: return p
            }
        }
        return p
    }
}

// MARK: - Badges

/// Small tinted capsule ("2 on", "Error", "3 mods").
final class BadgeLabel: UILabel {
    private let insets = UIEdgeInsets(top: 2, left: 7, bottom: 2, right: 7)

    override init(frame: CGRect) {
        super.init(frame: frame)
        font = UIFont.preferredFont(forTextStyle: .caption1).withTraits(.traitBold)
        layer.cornerRadius = 9
        layer.masksToBounds = true
        textAlignment = .center
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    func set(_ text: String, color: UIColor) {
        self.text = text
        textColor = color
        backgroundColor = color.withAlphaComponent(0.16)
        invalidateIntrinsicContentSize()
    }

    override func drawText(in rect: CGRect) { super.drawText(in: rect.inset(by: insets)) }

    override var intrinsicContentSize: CGSize {
        let s = super.intrinsicContentSize
        return CGSize(width: s.width + insets.left + insets.right, height: max(18, s.height + insets.top + insets.bottom))
    }

    override func layoutSubviews() {
        super.layoutSubviews()
        layer.cornerRadius = bounds.height / 2
    }
}

// MARK: - Toast

/// Transient confirmation at the bottom of the panel (store messages).
final class ToastView: UIView {
    private let blur = UIVisualEffectView(effect: UIBlurEffect(style: .systemMaterial))
    private let label = UILabel()

    override init(frame: CGRect) {
        super.init(frame: frame)
        layer.shadowColor = UIColor.black.cgColor
        layer.shadowOpacity = 0.2
        layer.shadowRadius = 10
        layer.shadowOffset = CGSize(width: 0, height: 4)
        blur.layer.masksToBounds = true
        addSubview(blur)
        label.font = UIFont.preferredFont(forTextStyle: .subheadline).withTraits(.traitBold)
        label.textColor = .label
        label.numberOfLines = 0
        label.textAlignment = .center
        blur.contentView.addSubview(label)
        isAccessibilityElement = true
        accessibilityTraits = [.staticText, .updatesFrequently]
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    var text: String? {
        get { label.text }
        set { label.text = newValue; accessibilityLabel = newValue }
    }

    /// Lays itself out centered above `bottom` inside `width`.
    func layout(in container: CGRect, bottom: CGFloat) {
        let maxW = min(container.width - 48, 520)
        let s = label.sizeThatFits(CGSize(width: maxW - 32, height: .greatestFiniteMagnitude))
        let w = min(maxW, ceil(s.width) + 32)
        let h = ceil(s.height) + 20
        frame = CGRect(x: container.midX - w / 2, y: bottom - h, width: w, height: h).integral
        blur.frame = bounds
        blur.layer.cornerRadius = min(h / 2, 20)
        label.frame = bounds.insetBy(dx: 16, dy: 10)
        layer.shadowPath = UIBezierPath(roundedRect: bounds, cornerRadius: min(h / 2, 20)).cgPath
    }
}

/// Symbol and tint of the overlay toast (the in-panel toast shows text only).
struct ToastIcon {
    let symbol: String
    let color: UIColor

    /// Automatic rescan found added or removed mods.
    static let modsChanged = ToastIcon(symbol: "arrow.triangle.2.circlepath", color: .white)
    /// An archive from another app, or one lying in mods/, was imported.
    static let imported = ToastIcon(symbol: "checkmark.circle.fill", color: Palette.ok)
    /// An import failed or a mod could not be switched on.
    static let problem = ToastIcon(symbol: "exclamationmark.triangle.fill", color: Palette.warn)
}

/// The toast over the game while the panel is closed (FloatingButtonLayer.showToast via OverlayManager.showToast): a
/// dark blurred capsule with a hairline border, like the floating button, white text (three lines at most: the rescan
/// summary can add a line about archives) and an optional symbol. Only its own bounds take touches; a tap (or the
/// accessibility activate action) dismisses it.
final class OverlayToastView: UIView {
    private let blur = UIVisualEffectView(effect: UIBlurEffect(style: .systemThinMaterialDark))
    private let icon = UIImageView()
    private let label = UILabel()
    var onDismiss: (() -> Void)?

    private static let padH: CGFloat = 16
    private static let padV: CGFloat = 10
    private static let iconSide: CGFloat = 18
    private static let gap: CGFloat = 8
    private static let minHeight: CGFloat = 38

    override init(frame: CGRect) {
        super.init(frame: frame)
        overrideUserInterfaceStyle = .dark
        layer.shadowColor = UIColor.black.cgColor
        layer.shadowOpacity = 0.3
        layer.shadowRadius = 12
        layer.shadowOffset = CGSize(width: 0, height: 4)
        blur.layer.masksToBounds = true
        blur.layer.cornerCurve = .continuous
        blur.layer.borderWidth = 0.5
        blur.layer.borderColor = UIColor.white.withAlphaComponent(0.2).cgColor
        blur.isUserInteractionEnabled = false
        addSubview(blur)
        icon.contentMode = .center
        icon.preferredSymbolConfiguration = UIImage.SymbolConfiguration(pointSize: 15, weight: .semibold)
        blur.contentView.addSubview(icon)
        label.font = UIFontMetrics(forTextStyle: .subheadline)
            .scaledFont(for: .systemFont(ofSize: 14, weight: .semibold), maximumPointSize: 19)
        label.textColor = .white
        label.numberOfLines = 3
        label.lineBreakMode = .byTruncatingTail
        blur.contentView.addSubview(label)
        isAccessibilityElement = true
        accessibilityTraits = [.staticText, .updatesFrequently]
        addGestureRecognizer(UITapGestureRecognizer(target: self, action: #selector(tapped)))
        addInteraction(UIPointerInteraction(delegate: nil))
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    func configure(text: String, icon i: ToastIcon?) {
        label.text = text
        accessibilityLabel = text
        if let i = i {
            icon.image = UIImage(systemName: i.symbol)
            icon.tintColor = i.color
            icon.isHidden = icon.image == nil
        } else {
            icon.image = nil
            icon.isHidden = true
        }
        setNeedsLayout()
    }

    /// The size for `text` within `maxWidth` (hugging the text, three lines at most).
    func fittingSize(maxWidth: CGFloat) -> CGSize {
        let iconW = icon.isHidden ? 0 : Self.iconSide + Self.gap
        let textMax = max(40, maxWidth - 2 * Self.padH - iconW)
        let t = label.sizeThatFits(CGSize(width: textMax, height: .greatestFiniteMagnitude))
        let w = min(maxWidth, ceil(min(t.width, textMax)) + 2 * Self.padH + iconW)
        let h = max(Self.minHeight, ceil(t.height) + 2 * Self.padV)
        return CGSize(width: w, height: h)
    }

    override func layoutSubviews() {
        super.layoutSubviews()
        blur.frame = bounds
        let r = min(bounds.height / 2, 19)
        blur.layer.cornerRadius = r
        layer.shadowPath = UIBezierPath(roundedRect: bounds, cornerRadius: r).cgPath
        var x = Self.padH
        if !icon.isHidden {
            icon.frame = CGRect(x: x, y: (bounds.height - Self.iconSide) / 2, width: Self.iconSide, height: Self.iconSide)
            x += Self.iconSide + Self.gap
        }
        label.frame = CGRect(x: x, y: Self.padV, width: max(0, bounds.width - x - Self.padH),
                             height: max(0, bounds.height - 2 * Self.padV))
    }

    @objc private func tapped() { onDismiss?() }

    override func accessibilityActivate() -> Bool {
        onDismiss?()
        return true
    }
}
