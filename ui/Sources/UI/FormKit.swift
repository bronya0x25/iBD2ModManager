// FormKit.swift — the one list engine behind every page of the panel: an inset-grouped UITableView fed by a
// diffable data source whose items are stable row ids, plus row view models (FormRow) computed once per refresh.
//
// Update rule (no switch flicker, no full reloads): when a refresh keeps the same sections and row ids, the visible
// cells are re-configured in place (a UISwitch keeps its own animation; its value is only set when it differs).
// Only a change of the id structure applies a new snapshot (animated for small forms, unanimated for long lists),
// after which the surviving visible cells are re-configured in place as well.
//
// A row may bring its own content configuration (`content`, e.g. the memory chart of Settings) instead of the list
// cell's; `contentSignature` then says when it changed, and the row's title and accessibility label still describe it
// (a content view with controls of its own lists them through FormContentAccessibility, after the row's element).
//
// Outlines (the Mods tab's Folders view, drawn as Finder's list view draws nested folders) need three things a row can
// have: an indentation level (`indent`, the cell's own indentationLevel, so the separator moves in with the content),
// an open / closed disclosure chevron in the innermost level right before the symbol (`disclosure`), and quiet heading
// lines inside a section (style `.heading`). A row without them is drawn exactly as before.
//
// A row may carry a quiet tint over its background (`background`, Manage Mods Storage's mod in use): a translucent
// layer between the cell's own background and its content. A row without one gets no layer.
import UIKit

// MARK: - Row model

enum FormAccessory {
    case none
    case disclosure
    /// The row opens a web page outside the game (Settings › Buy Me a Coffee): an arrow in place of the chevron.
    case external
    case checkmark
    case toggle(Bool, @MainActor (Bool) -> Void)
    /// Capsule badge, optionally followed by a chevron.
    case badge(String, UIColor, chevron: Bool)
    /// Radio row: a checkmark when chosen, plus an info button (detail page). `badge`, when given, is a capsule badge in
    /// front of them (the version chooser's Compat tag).
    case choice(checked: Bool, detailLabel: String, detail: @MainActor () -> Void, badge: (String, UIColor)? = nil)
    case spinner
    /// UIStepper for a small whole number (the row's value text shows it); the handler gets the new value.
    case stepper(Int, ClosedRange<Int>, @MainActor (Int) -> Void)
    /// A small tinted capsule button ("Delete") with its own action; `label` is its accessibility label. The row
    /// keeps `action` (usually none) for taps elsewhere.
    case button(String, UIColor, label: String, @MainActor () -> Void)
    /// A small SF Symbol button in the tint colour with its own action (Settings › Version's check for updates), or a
    /// spinner in its place while `busy` (same frame, so the row keeps its layout; taps then do nothing). The row keeps
    /// `action` for taps elsewhere.
    case symbolButton(String, busy: Bool, @MainActor () -> Void)
    /// A determinate progress bar (0…1) under the title, e.g. "Imported 3 of 12" (ProgressRowContent: the title keeps
    /// the row's whole width, so it is never cut short).
    case progress(Float)
    /// A segmented control with one segment per title and `selected` chosen (out of range: none). `enabled` greys out
    /// single segments (nil or a missing entry: enabled); a disabled row greys out the whole control. The handler gets
    /// the index the user picked. The control takes at most half the row (FormCell.fitSegmented) and the title wraps
    /// beside it instead of being cut short. Give the row no `action`: a tap beside the control does nothing.
    case segmented([String], selected: Int, enabled: [Bool]? = nil, @MainActor (Int) -> Void)

    var signature: String {
        switch self {
        case .none: return "n"
        case .disclosure: return "d"
        case .external: return "e"
        case .checkmark: return "c"
        case .toggle(let on, _): return "t\(on)"
        case .badge(let t, let c, let ch): return "b\(t)\(c.hashValue)\(ch)"
        case .choice(let on, let l, _, let b): return "r\(on)\(l)" + (b.map { "b\($0.0)\($0.1.hashValue)" } ?? "")
        case .spinner: return "s"
        case .stepper(let v, let r, _): return "st\(v)/\(r.lowerBound)-\(r.upperBound)"
        case .button(let t, let c, let l, _): return "bt\(t)\(c.hashValue)\(l)"
        case .symbolButton(let s, let busy, _): return "sb\(s)\(busy)"
        case .progress(let v): return "p\(v)"
        case .segmented(let titles, let sel, let en, _):
            return "sg\(titles.joined(separator: "\u{1F}"))/\(sel)/" + (en ?? []).map { $0 ? "1" : "0" }.joined()
        }
    }
}

struct ThumbSpec: Hashable {
    /// Folder whose preview images (预览*.png, preview*.jpg …) are shown, up to two side by side.
    let folder: String
    /// Tile height in points; the slot is 4/3 of it wide.
    let height: CGFloat
    var slot: CGSize { CGSize(width: ceil(height * 4 / 3), height: height) }
}

struct FormRow {
    enum Style {
        case plain, value, subtitle, button, destructive
        /// A quiet line inside a section that heads the rows after it (the Folders view's mod types): the text in the
        /// section header's font, colour and case. Give it no action.
        case heading
    }

    var id: String
    var title: String
    var style: Style = .plain
    var subtitle: String? = nil
    var attributedSubtitle: NSAttributedString? = nil
    var value: String? = nil
    /// The value with colours of its own (the Folders view's two numbers), drawn in place of `value` in a row
    /// without a subtitle. Give `value` the same text. Parts without a colour or font take the value's.
    var attributedValue: NSAttributedString? = nil
    /// Colour of the value / subtitle text (default secondary label).
    var valueColor: UIColor? = nil
    /// Plain SF Symbol in front of the title (tinted), or a Settings-style tile when `tile` is set.
    var symbol: String? = nil
    var symbolColor: UIColor? = nil
    var symbolSize: CGFloat? = nil
    var tile: UIColor? = nil
    var tileSide: CGFloat = 29
    /// A ready image (e.g. a character head icon) drawn in a square of `imageSide` points; when nil the symbol / tile
    /// is shown instead (give it `imageSlot` of the same size so titles line up). With a `thumb` too it is the
    /// thumbnail's placeholder (instead of the symbol / tile), drawn inside the thumbnail's slot.
    var image: UIImage? = nil
    var imageSide: CGFloat = 44
    /// Async preview thumbnail; the symbol/tile is the placeholder (and stays when the folder has no preview).
    var thumb: ThumbSpec? = nil
    /// Tap on a loaded thumbnail (not on the placeholder): gets the tile index (0 = left, 1 = right of a pair). The
    /// rest of the row keeps `action`.
    var thumbTap: (@MainActor (Int) -> Void)? = nil
    /// Width reserved for the image column so titles line up (lists with thumbnails; without a symbol it indents the
    /// row under a tiled row above).
    var imageSlot: CGSize? = nil
    var titleColor: UIColor? = nil
    var titleFont: UIFont? = nil
    var monospaced = false
    var titleLines = 1
    var subtitleLines = 0
    var accessory: FormAccessory = .none
    /// Outline level: the content (and the separator under it) starts this many FormCell.indentStep further in.
    var indent = 0
    /// An outline's disclosure chevron in the innermost indentation level, right before the symbol: false = closed
    /// (pointing forward), true = open (pointing down), nil = none. Needs an `indent` of 1 or more.
    var disclosure: Bool? = nil
    var enabled = true
    /// A translucent colour laid over the row's background (its highlight and selection still show); nil = none.
    /// Give every row the same colour object, so an unchanged row keeps its signature.
    var background: UIColor? = nil
    /// Can be picked in the page's multi-select mode (FormViewController.setMultiSelect, e.g. the Mods tab's Edit).
    var selectable = false
    var action: (@MainActor () -> Void)? = nil
    var menu: (@MainActor () -> UIMenu?)? = nil
    var leadingSwipe: (@MainActor () -> [UIContextualAction])? = nil
    var trailingSwipe: (@MainActor () -> [UIContextualAction])? = nil
    var accessibilityLabel: String? = nil
    var accessibilityValue: String? = nil
    /// Drawn instead of the list content (the accessories still apply); give it a `contentSignature` that changes with it.
    var content: (any UIContentConfiguration)? = nil
    var contentSignature = 0

    init(id: String, title: String, style: Style = .plain) {
        self.id = id
        self.title = title
        self.style = style
    }

    /// Everything that is drawn, so an unchanged row is not re-configured.
    var signature: Int {
        var h = Hasher()
        h.combine(title); h.combine(style.hashValue); h.combine(subtitle); h.combine(attributedSubtitle?.string)
        h.combine(attributedSubtitle?.hashValue); h.combine(value); h.combine(symbol); h.combine(symbolColor?.hashValue)
        h.combine(tile?.hashValue); h.combine(thumb); h.combine(titleColor?.hashValue); h.combine(monospaced)
        h.combine(titleLines); h.combine(subtitleLines); h.combine(accessory.signature); h.combine(enabled)
        h.combine(action == nil); h.combine(accessibilityLabel); h.combine(accessibilityValue)
        h.combine(titleFont?.hashValue); h.combine(valueColor?.hashValue); h.combine(thumbTap == nil)
        h.combine(image.map { ObjectIdentifier($0) }); h.combine(imageSide)
        h.combine(content == nil); h.combine(contentSignature); h.combine(indent); h.combine(disclosure)
        h.combine(background.map { ObjectIdentifier($0) }); h.combine(attributedValue)
        return h.finalize()
    }
}

/// A row content view (FormRow.content) with controls of its own that accessibility reaches after the row's element.
@MainActor
protocol FormContentAccessibility: AnyObject {
    var formAccessibilityElements: [Any] { get }
}

/// A link inside a section footer (FormSection.footerLink): `text`, a part of the footer, in the link colour, and what
/// a tap on it does.
struct FormLink {
    let text: String
    let action: () -> Void
}

/// A text button at the trailing end of a section header (FormSection.headerButton), e.g. Results' "Clear".
struct FormHeaderButton {
    let title: String
    let accessibilityLabel: String
    let action: @MainActor () -> Void
}

struct FormSection {
    var id: String
    var header: String? = nil
    /// A button on the right of the header, as far from the right edge as the header text is from the left.
    var headerButton: FormHeaderButton? = nil
    var footer: String? = nil
    /// A part of the footer that is a link (FormLinkFooterView); nil for a plain footer.
    var footerLink: FormLink? = nil
    var rows: [FormRow]
    /// Short title for the table's section index.
    var indexTitle: String? = nil
    /// The header shows its text as written (a name such as "iBD2ModManager"), where the platform would capitalise it
    /// (Mac Catalyst's grouped headers are all capitals).
    var headerKeepsCase = false

    init(id: String, header: String? = nil, footer: String? = nil, rows: [FormRow], indexTitle: String? = nil) {
        self.id = id
        self.header = header
        self.footer = footer
        self.rows = rows
        self.indexTitle = indexTitle
    }
}

// MARK: - Cell

final class FormCell: UITableViewCell {
    static let reuseID = "FormCell"
    private(set) var rowID: String?
    private(set) var signature = 0
    private var thumbKey: String?
    private var onToggle: (@MainActor (Bool) -> Void)?
    private var onDetail: (@MainActor () -> Void)?
    private var onStep: (@MainActor (Int) -> Void)?
    private var onButton: (@MainActor () -> Void)?
    private var onSegment: (@MainActor (Int) -> Void)?
    private var onThumbTap: (@MainActor (Int) -> Void)?
    /// A loaded preview (not the placeholder tile) is on screen.
    private var thumbShown = false
    private var thumbGesture: UITapGestureRecognizer?
    private var axElements: [Any] = []
    private var toggle: UISwitch?
    private var stepper: UIStepper?
    private var segmented: UISegmentedControl?
    private var actionButton: CapsuleButton?
    private var symbolButton: SymbolButton?
    private var stack: AccessoryStack?
    private var spinner: UIActivityIndicatorView?
    private var externalArrow: UIImageView?
    /// One outline level (FormRow.indent), as wide as the disclosure chevron's place in it.
    static let indentStep: CGFloat = 18
    /// The outline's chevron (FormRow.disclosure): a view of the cell, not of the content view, which a new content
    /// configuration may replace.
    private var disclosureView: UIImageView?
    /// The row and open state the chevron last showed: it turns (animated) only when the same row opens or closes.
    private var disclosureShown: (id: String, open: Bool)?
    /// FormRow.background: made the first time the cell shows such a row, hidden for the others.
    private var tintView: UIView?
    /// Performs the row's current action (set by the controller; looked up by id at activation time).
    var activate: (@MainActor (String) -> Bool)?
    private lazy var axRow = RowAccessibilityElement(accessibilityContainer: self)
    private lazy var axThumb: RowAccessibilityElement = {
        let e = RowAccessibilityElement(accessibilityContainer: self)
        e.accessibilityLabel = L.previewImage.s
        e.accessibilityTraits = [.button, .image]
        e.onActivate = { [weak self] in self?.openThumb(index: 0) ?? false }
        // computed when asked: the list content view lays out its image view after the cell's layoutSubviews
        e.frameProvider = { [weak self] in
            guard let self = self else { return nil }
            self.contentView.layoutIfNeeded()
            return self.thumbFrame().map { self.contentView.convert($0, to: self) }
        }
        return e
    }()

    override func prepareForReuse() {
        super.prepareForReuse()
        if let k = thumbKey { ThumbnailLoader.shared.cancel(key: k, owner: self) }
        thumbKey = nil
        disclosureShown = nil   // another row's chevron is set, not turned
    }

    func configure(_ row: FormRow) {
        rowID = row.id
        signature = row.signature
        // A disabled checkmark row (covered by an "all" switch) draws its mark greyed; everything else inherits.
        if case .checkmark = row.accessory, !row.enabled { tintColor = .tertiaryLabel } else { tintColor = nil }
        var c: UIListContentConfiguration
        switch row.style {
        case .value: c = .valueCell()
        case .subtitle: c = .subtitleCell()
        default: c = .cell()
        }
        c.text = row.title
        c.textProperties.numberOfLines = row.titleLines
        // beside a segmented control the title wraps: the control keeps its width, the title is never cut short
        if case .segmented = row.accessory { c.textProperties.numberOfLines = 0 }
        if let f = row.titleFont { c.textProperties.font = f }
        if row.monospaced { c.textProperties.font = .monospaced(.body) }
        switch row.style {
        case .button: c.textProperties.color = row.enabled ? tintColor : .tertiaryLabel
        case .destructive: c.textProperties.color = row.enabled ? .systemRed : .tertiaryLabel
        case .heading:   // as the section headers of the same table draw it (all capitals on the Mac)
            let h = UIListContentConfiguration.groupedHeader().textProperties
            c.textProperties.font = h.font
            c.textProperties.color = h.color
            c.textProperties.transform = h.transform
            c.directionalLayoutMargins.top = 12
            c.directionalLayoutMargins.bottom = 6
        default: c.textProperties.color = row.titleColor ?? (row.enabled ? .label : .tertiaryLabel)
        }
        if let a = row.attributedSubtitle {
            c.secondaryAttributedText = a
        } else if let a = row.attributedValue, row.subtitle == nil {
            c.secondaryAttributedText = a
        } else if let s = row.subtitle ?? row.value {
            c.secondaryText = s
        }
        if row.style == .subtitle || row.subtitle != nil || row.attributedSubtitle != nil {
            c.secondaryTextProperties.numberOfLines = row.subtitleLines
            c.textToSecondaryTextVerticalPadding = 3
        }
        if row.style == .value { c.prefersSideBySideTextAndSecondaryText = true; c.secondaryTextProperties.numberOfLines = 0 }
        if let vc = row.valueColor { c.secondaryTextProperties.color = vc }

        // image: tile / symbol / thumbnail
        var placeholder: UIImage?
        if let s = row.symbol {
            if let tc = row.tile {
                placeholder = Tiles.image(s, color: tc, side: row.tileSide, traits: traitCollection)
            } else {
                placeholder = UIImage(systemName: s)
                c.imageProperties.tintColor = row.symbolColor ?? tintColor
                if let sz = row.symbolSize {
                    c.imageProperties.preferredSymbolConfiguration = UIImage.SymbolConfiguration(pointSize: sz, weight: .regular)
                }
            }
        }
        c.image = placeholder
        if let img = row.image {
            let side = CGSize(width: row.imageSide, height: row.imageSide)
            c.image = img
            if let slot = row.thumb?.slot {   // the thumbnail's placeholder, in its slot
                let edge = min(side.width, slot.width, slot.height)
                c.imageProperties.reservedLayoutSize = slot
                c.imageProperties.maximumSize = CGSize(width: edge, height: edge)
            } else {
                c.imageProperties.reservedLayoutSize = side
                c.imageProperties.maximumSize = side
            }
            c.imageProperties.tintColor = nil
        }
        if row.image == nil, let slot = row.imageSlot ?? row.thumb?.slot {
            c.imageProperties.reservedLayoutSize = slot
            c.imageProperties.maximumSize = slot
            // a nil image reserves nothing: an empty slot gets a transparent spacer
            if c.image == nil && row.thumb == nil { c.image = FormCell.blank(slot) }
        }
        let oldKey = thumbKey
        thumbKey = nil
        thumbShown = false
        if let t = row.thumb {
            let scale = max(2, traitCollection.displayScale)
            let key = ThumbnailLoader.key(t, scale: scale)
            if let o = oldKey, o != key { ThumbnailLoader.shared.cancel(key: o, owner: self) }
            switch ThumbnailLoader.shared.cached(key) {
            case .image(let img):
                c.image = img
                c.imageProperties.maximumSize = t.slot
                thumbShown = true
            case .none: break
            case .unknown:
                thumbKey = key
                if oldKey == key { break }   // still waiting for this one (in-place refresh)
                ThumbnailLoader.shared.load(t, scale: scale, owner: self) { [weak self] img in
                    guard let self = self, self.thumbKey == key, let img = img,
                          var cc = self.contentConfiguration as? UIListContentConfiguration else { return }
                    cc.image = img
                    cc.imageProperties.maximumSize = t.slot
                    self.contentConfiguration = cc
                    self.thumbShown = true
                    self.applyAccessibilityElements()
                }
            }
        } else if let o = oldKey {
            ThumbnailLoader.shared.cancel(key: o, owner: self)
        }
        if case .progress(let v) = row.accessory, row.content == nil {
            contentConfiguration = ProgressRowContent(text: row.title, color: c.textProperties.color, font: c.textProperties.font,
                                                      progress: max(0, min(1, v)))
        } else {
            contentConfiguration = row.content ?? c
        }

        // Outline level: the cell's own indentation widens its leading layout margin, which the list content keeps,
        // so the symbol, the text and the separator all move in. A cell that never shows an outline row is not touched.
        if indentationLevel != row.indent {
            indentationWidth = Self.indentStep
            indentationLevel = row.indent
            setNeedsLayout()
        }
        configureDisclosure(row)
        if let bg = row.background {
            let v = tintView ?? makeTintView()
            v.backgroundColor = bg
            v.isHidden = false
            setNeedsLayout()
        } else {
            tintView?.isHidden = true
        }

        // accessories
        accessoryView = nil
        accessoryType = .none
        onToggle = nil
        onDetail = nil
        onStep = nil
        onButton = nil
        onSegment = nil
        onThumbTap = nil
        if row.thumb != nil { onThumbTap = row.thumbTap }
        if onThumbTap != nil && thumbGesture == nil {
            let g = UITapGestureRecognizer(target: self, action: #selector(thumbTapped(_:)))
            g.delegate = self
            contentView.addGestureRecognizer(g)
            thumbGesture = g
        }
        switch row.accessory {
        case .none: break
        case .disclosure: accessoryType = .disclosureIndicator
        case .external: accessoryView = externalArrow ?? makeExternalArrow()
        case .checkmark: accessoryType = .checkmark
        case .toggle(let on, let h):
            let sw = toggle ?? makeToggle()
            if sw.isOn != on { sw.setOn(on, animated: window != nil) }
            sw.isEnabled = row.enabled
            sw.accessibilityLabel = row.title
            onToggle = h
            accessoryView = sw
        case .badge(let t, let col, let chevron):
            let s = stack ?? makeStack()
            s.set(badge: (t, col), checked: false, detailLabel: nil, chevron: chevron)
            accessoryView = s
        case .choice(let checked, let label, let detail, let badge):
            let s = stack ?? makeStack()
            s.set(badge: badge, checked: checked, detailLabel: label, chevron: false)
            onDetail = detail
            accessoryView = s
        case .spinner:
            let sp = spinner ?? UIActivityIndicatorView(style: .medium)
            spinner = sp
            sp.startAnimating()
            accessoryView = sp
        case .stepper(let v, let range, let h):
            let st = stepper ?? makeStepper()
            st.minimumValue = Double(range.lowerBound)
            st.maximumValue = Double(range.upperBound)
            if Int(st.value) != v { st.value = Double(v) }
            st.isEnabled = row.enabled
            st.accessibilityLabel = row.title
            onStep = h
            accessoryView = st
        case .button(let t, let col, let label, let h):
            let b = actionButton ?? makeActionButton()
            b.set(t, color: col)
            b.isEnabled = row.enabled
            b.accessibilityLabel = label
            onButton = h
            accessoryView = b
        case .symbolButton(let s, let busy, let h):
            let b = symbolButton ?? makeSymbolButton()
            b.set(s, busy: busy)
            b.isEnabled = row.enabled
            if !busy { onButton = h }   // a tap on the spinner does nothing
            accessoryView = b
        case .progress:
            break   // drawn under the title by ProgressRowContent
        case .segmented(let titles, let sel, let en, let h):
            let sc = segmented ?? makeSegmented()
            // the segments are rebuilt only when their titles change (another row, another language)
            let current = (0..<sc.numberOfSegments).map { sc.titleForSegment(at: $0) ?? "" }
            if current != titles {
                sc.removeAllSegments()
                for (i, t) in titles.enumerated() { sc.insertSegment(withTitle: t, at: i, animated: false) }
            }
            for i in 0..<titles.count { sc.setEnabled(en.map { i >= $0.count || $0[i] } ?? true, forSegmentAt: i) }
            sc.isEnabled = row.enabled
            // set only when it differs, so a pick the user just made is not set again
            let want = titles.indices.contains(sel) ? sel : UISegmentedControl.noSegment
            if sc.selectedSegmentIndex != want { sc.selectedSegmentIndex = want }
            onSegment = h
            accessoryView = sc
            fitSegmented(cellWidth: bounds.width)
        }
        let tappable = row.action != nil && row.enabled
        selectionStyle = tappable ? .default : .none
        isUserInteractionEnabled = true

        // Accessibility (the panel is tested through macOS accessibility). The row is its own element whose
        // activation (VoiceOver double-tap, macOS AXPress) runs the row action directly instead of a synthesized
        // click, which PlayTools would re-route to the cursor position. Switches and info buttons stay separate
        // elements after it.
        let sub = row.attributedSubtitle?.string ?? row.subtitle ?? row.value
        var traits: UIAccessibilityTraits = []
        if tappable {
            if case .external = row.accessory { traits.insert(.link) } else { traits.insert(.button) }
        }
        if case .checkmark = row.accessory { traits.insert(.selected) }
        if case .choice(let on, _, _, _) = row.accessory, on { traits.insert(.selected) }
        if !row.enabled { traits.insert(.notEnabled) }
        axRow.accessibilityLabel = row.accessibilityLabel ?? [row.title, sub].compactMap { $0 }.joined(separator: ", ")
        axRow.accessibilityValue = row.accessibilityValue
        axRow.accessibilityTraits = traits
        axRow.rowID = tappable ? row.id : nil
        axRow.cell = self
        isAccessibilityElement = false
        var elements: [Any] = [axRow]
        switch row.accessory {
        case .toggle: if let sw = toggle { elements = [sw] }   // the switch carries the row's title
        case .choice(_, let label, _, _): if !label.isEmpty, let st = stack { elements.append(st.info) }
        case .stepper: if let st = stepper { elements.append(st) }
        case .button: if let b = actionButton { elements.append(b) }
        default: break
        }
        // a row's own content may bring controls of its own (the live preview's transport bar): after the row
        if row.content != nil, let extra = (contentView as? FormContentAccessibility)?.formAccessibilityElements { elements += extra }
        axElements = elements
        applyAccessibilityElements()
    }

    /// The row's elements, plus "Preview image" while a loaded thumbnail can be opened.
    private func applyAccessibilityElements() {
        accessibilityElements = onThumbTap != nil && thumbShown ? [axThumb] + axElements : axElements
    }

    override func layoutSubviews() {
        fitSegmented(cellWidth: bounds.width)   // before the cell places its accessory and content view
        super.layoutSubviews()
        axRow.accessibilityFrameInContainerSpace = bounds
        layoutDisclosure()
        if let v = tintView, !v.isHidden {
            v.frame = bounds
            insertSubview(v, belowSubview: contentView)   // over the cell's background (and its highlight), under the content
        }
    }

    private func makeTintView() -> UIView {
        let v = UIView()
        v.isUserInteractionEnabled = false
        insertSubview(v, belowSubview: contentView)
        tintView = v
        return v
    }

    // ---- outline disclosure ----

    /// The chevron points forward when closed and down when open; when the same row opens or closes in place (the
    /// page re-configures the visible cells after its update) it turns, as Finder's triangle does.
    private func configureDisclosure(_ row: FormRow) {
        guard let open = row.disclosure, row.indent > 0 else {
            disclosureView?.isHidden = true
            disclosureShown = nil
            return
        }
        let v = disclosureView ?? makeDisclosure()
        v.isHidden = false
        let down = effectiveUserInterfaceLayoutDirection == .rightToLeft ? -CGFloat.pi / 2 : CGFloat.pi / 2
        let turn = { v.transform = open ? CGAffineTransform(rotationAngle: down) : .identity }
        if let last = disclosureShown, last.id == row.id, last.open != open, window != nil {
            UIView.animate(withDuration: 0.25, delay: 0, options: [.beginFromCurrentState, .curveEaseInOut], animations: turn)
        } else {
            turn()
        }
        disclosureShown = (row.id, open)
        setNeedsLayout()
    }

    private func makeDisclosure() -> UIImageView {
        let cfg = UIImage.SymbolConfiguration(pointSize: 13, weight: .semibold)
        let v = UIImageView(image: UIImage(systemName: "chevron.forward", withConfiguration: cfg))
        v.tintColor = .secondaryLabel
        v.contentMode = .center
        v.isUserInteractionEnabled = false   // a tap on it is a tap on the row
        addSubview(v)
        disclosureView = v
        return v
    }

    /// The chevron fills the innermost indentation level: the one step right before where the content starts.
    private func layoutDisclosure() {
        guard let v = disclosureView, !v.isHidden else { return }
        let step = Self.indentStep
        let lead = contentView.directionalLayoutMargins.leading
        let f = contentView.frame
        let x = effectiveUserInterfaceLayoutDirection == .rightToLeft ? f.maxX - lead + step / 2 : f.minX + lead - step / 2
        v.bounds = CGRect(x: 0, y: 0, width: step, height: step)   // bounds and center, not frame: it may be turned
        v.center = CGPoint(x: x, y: f.midY)
        bringSubviewToFront(v)
    }

    /// The table measures a row at its real width here: the segmented control is sized for that width first, so the
    /// title wraps where it will be drawn.
    override func systemLayoutSizeFitting(_ targetSize: CGSize, withHorizontalFittingPriority h: UILayoutPriority,
                                          verticalFittingPriority v: UILayoutPriority) -> CGSize {
        fitSegmented(cellWidth: targetSize.width)
        return super.systemLayoutSizeFitting(targetSize, withHorizontalFittingPriority: h, verticalFittingPriority: v)
    }

    /// Multi-select mode: the row's element says whether it is picked.
    override func setSelected(_ selected: Bool, animated: Bool) {
        super.setSelected(selected, animated: animated)
        if isEditing && selected { axRow.accessibilityTraits.insert(.selected) } else if isEditing { axRow.accessibilityTraits.remove(.selected) }
    }

    override func setEditing(_ editing: Bool, animated: Bool) {
        super.setEditing(editing, animated: animated)
        if !editing { axRow.accessibilityTraits.remove(.selected) }
    }

    // ---- thumbnail tap ----

    /// The list configuration's image view (the thumbnail) in content-view coordinates.
    private func thumbFrame() -> CGRect? {
        var pending: [UIView] = [contentView]
        while let v = pending.popLast() {
            if let iv = v as? UIImageView, iv.image != nil, !iv.isHidden, iv.bounds.width > 0 {
                return iv.convert(iv.bounds, to: contentView)
            }
            pending.append(contentsOf: v.subviews)
        }
        return nil
    }

    /// The cell is the thumbnail recognizer's delegate (UITableViewCell already is a UIGestureRecognizerDelegate).
    override func gestureRecognizerShouldBegin(_ g: UIGestureRecognizer) -> Bool {
        guard g === thumbGesture else { return super.gestureRecognizerShouldBegin(g) }
        guard !isEditing, onThumbTap != nil, thumbShown, let r = thumbFrame() else { return false }
        return r.insetBy(dx: -4, dy: -4).contains(g.location(in: contentView))
    }

    @objc private func thumbTapped(_ g: UITapGestureRecognizer) {
        guard g.state == .ended, let r = thumbFrame() else { return }
        _ = openThumb(index: g.location(in: contentView).x >= r.midX ? 1 : 0)
    }

    private func openThumb(index: Int) -> Bool {
        guard let h = onThumbTap, thumbShown else { return false }
        h(index)
        return true
    }

    fileprivate func performActivate(_ id: String) -> Bool { activate?(id) ?? false }

    private func makeToggle() -> UISwitch {
        let s = UISwitch()
        s.addTarget(self, action: #selector(toggled(_:)), for: .valueChanged)
        toggle = s
        return s
    }

    private static var blanks: [String: UIImage] = [:]

    private static func blank(_ size: CGSize) -> UIImage {
        let key = "\(size.width)x\(size.height)"
        if let i = blanks[key] { return i }
        let i = UIGraphicsImageRenderer(size: size).image { _ in }
        blanks[key] = i
        return i
    }

    /// The `.external` accessory: an arrow pointing out, drawn like the chevron it replaces.
    private func makeExternalArrow() -> UIImageView {
        let cfg = UIImage.SymbolConfiguration(pointSize: 13, weight: .semibold)
        let v = UIImageView(image: UIImage(systemName: "arrow.up.forward", withConfiguration: cfg)
                            ?? UIImage(systemName: "arrow.up.right", withConfiguration: cfg))
        v.tintColor = .tertiaryLabel
        v.contentMode = .center
        v.isAccessibilityElement = false   // the row says it (the link trait)
        externalArrow = v
        return v
    }

    private func makeStepper() -> UIStepper {
        let s = UIStepper()
        s.addTarget(self, action: #selector(stepped(_:)), for: .valueChanged)
        stepper = s
        return s
    }

    private func makeSegmented() -> UISegmentedControl {
        let s = UISegmentedControl()
        s.addTarget(self, action: #selector(segmentChanged(_:)), for: .valueChanged)
        segmented = s
        return s
    }

    /// The share of the row a segmented control may take at most: the symbol and the title keep the rest.
    private static let segmentedShare: CGFloat = 0.5

    /// Sizes the segmented control (when it is the accessory) for a cell `cellWidth` points wide: equal segments as
    /// wide as the widest title, as UIKit draws them. When that is more than half the row, each segment is as wide as
    /// its own title, and the whole is at most half the row (UIKit then cuts the titles short).
    private func fitSegmented(cellWidth: CGFloat) {
        guard let sc = segmented, accessoryView === sc, cellWidth > 0 else { return }
        let cap = floor(cellWidth * Self.segmentedShare)
        sc.apportionsSegmentWidthsByContent = false
        var size = sc.intrinsicContentSize
        if size.width > cap {
            sc.apportionsSegmentWidthsByContent = true
            size = sc.intrinsicContentSize
        }
        let fit = CGSize(width: min(ceil(size.width), cap), height: ceil(size.height))
        if sc.frame.size != fit { sc.frame.size = fit }
    }

    private func makeActionButton() -> CapsuleButton {
        let b = CapsuleButton(type: .system)
        b.addTarget(self, action: #selector(buttonTapped), for: .touchUpInside)
        actionButton = b
        return b
    }

    private func makeSymbolButton() -> SymbolButton {
        let b = SymbolButton(type: .system)
        b.addTarget(self, action: #selector(buttonTapped), for: .touchUpInside)
        symbolButton = b
        return b
    }

    private func makeStack() -> AccessoryStack {
        let s = AccessoryStack()
        s.info.addTarget(self, action: #selector(detailTapped), for: .touchUpInside)
        stack = s
        return s
    }

    @objc private func toggled(_ s: UISwitch) { onToggle?(s.isOn) }
    @objc private func detailTapped() { onDetail?() }
    @objc private func stepped(_ s: UIStepper) { onStep?(Int(s.value.rounded())) }
    @objc private func segmentChanged(_ s: UISegmentedControl) {
        if s.selectedSegmentIndex != UISegmentedControl.noSegment { onSegment?(s.selectedSegmentIndex) }
    }
    @objc private func buttonTapped() { onButton?() }
}

/// The `.button` accessory: bold caption text on a tinted capsule, like BadgeLabel but tappable. Padding comes from
/// its size methods (UIButton.contentEdgeInsets is deprecated since iOS 15; UIButton.Configuration is avoided so it
/// looks the same in the legacy sdk-14 mode PlayCover forces).
final class CapsuleButton: UIButton {
    private static let pad = UIEdgeInsets(top: 4, left: 12, bottom: 4, right: 12)

    func set(_ title: String, color: UIColor) {
        titleLabel?.font = UIFont.preferredFont(forTextStyle: .subheadline).withTraits(.traitBold)
        titleLabel?.adjustsFontForContentSizeCategory = true
        setTitle(title, for: .normal)
        setTitleColor(color, for: .normal)
        setTitleColor(color.withAlphaComponent(0.5), for: .highlighted)
        setTitleColor(.tertiaryLabel, for: .disabled)
        backgroundColor = color.withAlphaComponent(0.14)
        layer.masksToBounds = true
        sizeToFit()
    }

    override func sizeThatFits(_ size: CGSize) -> CGSize {
        let t = titleLabel?.sizeThatFits(size) ?? .zero
        return CGSize(width: ceil(t.width) + Self.pad.left + Self.pad.right,
                      height: max(28, ceil(t.height) + Self.pad.top + Self.pad.bottom))
    }

    override var intrinsicContentSize: CGSize { sizeThatFits(CGSize(width: CGFloat.greatestFiniteMagnitude, height: .greatestFiniteMagnitude)) }

    override func layoutSubviews() {
        super.layoutSubviews()
        layer.cornerRadius = bounds.height / 2
    }
}

/// The `.symbolButton` accessory: an SF Symbol in the tint colour on a square of `side` points, whose touch area reaches
/// 8 pt further on every side. While busy a spinner turns in the symbol's place: the button stays under it and takes
/// the taps (the cell drops them), so the row neither moves nor runs its own action. No UIButton.Configuration, so it
/// looks the same in the legacy sdk-14 mode PlayCover forces.
final class SymbolButton: UIButton {
    static let side: CGFloat = 28
    private static let symbolConfig = UIImage.SymbolConfiguration(pointSize: 16, weight: .medium)
    private let spinner = UIActivityIndicatorView(style: .medium)

    override init(frame: CGRect) {
        super.init(frame: CGRect(x: 0, y: 0, width: Self.side, height: Self.side))
        spinner.hidesWhenStopped = true
        spinner.isUserInteractionEnabled = false
        addSubview(spinner)
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    func set(_ symbol: String, busy: Bool) {
        setImage(busy ? nil : UIImage(systemName: symbol, withConfiguration: Self.symbolConfig), for: .normal)
        if busy { spinner.startAnimating() } else { spinner.stopAnimating() }
        frame.size = CGSize(width: Self.side, height: Self.side)
        setNeedsLayout()
    }

    override func layoutSubviews() {
        super.layoutSubviews()
        spinner.center = CGPoint(x: bounds.midX, y: bounds.midY)
        bringSubviewToFront(spinner)
    }

    override func point(inside point: CGPoint, with event: UIEvent?) -> Bool {
        bounds.insetBy(dx: -8, dy: -8).contains(point)
    }
}

/// The row as one accessibility element; activating it performs the row action (or `onActivate`).
final class RowAccessibilityElement: UIAccessibilityElement {
    var rowID: String?
    weak var cell: FormCell?
    var onActivate: (@MainActor () -> Bool)?
    /// Frame in the container's coordinates, computed when asked (nil: the stored one).
    var frameProvider: (@MainActor () -> CGRect?)?

    override var accessibilityFrameInContainerSpace: CGRect {
        get { frameProvider?() ?? super.accessibilityFrameInContainerSpace }
        set { super.accessibilityFrameInContainerSpace = newValue }
    }

    override func accessibilityActivate() -> Bool {
        if let a = onActivate { return a() }
        guard let id = rowID, let c = cell else { return false }
        return c.performActivate(id)
    }
}

/// Badge / checkmark / info button / chevron in one accessory view.
final class AccessoryStack: UIView {
    let badge = BadgeLabel()
    let check = UIImageView(image: UIImage(systemName: "checkmark", withConfiguration: UIImage.SymbolConfiguration(pointSize: 16, weight: .semibold)))
    let info = UIButton(type: .detailDisclosure)
    let chevron = UIImageView(image: UIImage(systemName: "chevron.right", withConfiguration: UIImage.SymbolConfiguration(pointSize: 13, weight: .semibold)))
    private let row = UIStackView()

    init() {
        super.init(frame: .zero)
        check.tintColor = nil
        check.contentMode = .center
        check.isAccessibilityElement = false
        chevron.tintColor = .tertiaryLabel
        chevron.contentMode = .center
        row.axis = .horizontal
        row.alignment = .center
        row.spacing = 10
        for v in [badge, check, info, chevron] as [UIView] { row.addArrangedSubview(v) }
        addSubview(row)
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    func set(badge b: (String, UIColor)?, checked: Bool, detailLabel: String?, chevron chev: Bool) {
        if let (t, c) = b { badge.set(t, color: c); badge.isHidden = false } else { badge.isHidden = true }
        // the checkmark keeps its space in radio rows so the info buttons line up
        check.isHidden = detailLabel == nil && !checked
        check.alpha = checked ? 1 : 0
        // an empty label keeps the info button's space (alignment with the other radio rows) without the button
        info.isHidden = detailLabel == nil
        let placeholder = detailLabel?.isEmpty ?? false
        info.alpha = placeholder ? 0 : 1
        info.isUserInteractionEnabled = !placeholder
        info.accessibilityElementsHidden = placeholder
        info.accessibilityLabel = detailLabel
        chevron.isHidden = !chev
        let s = row.systemLayoutSizeFitting(UIView.layoutFittingCompressedSize)
        frame = CGRect(origin: .zero, size: CGSize(width: ceil(s.width), height: max(28, ceil(s.height))))
        row.frame = bounds
    }

    override func layoutSubviews() {
        super.layoutSubviews()
        row.frame = bounds
    }
}

/// Section header/footer with list content configurations (updatable in place). A header may carry a text button
/// (FormHeaderButton) on its right: its right edge is as far from the view's right edge as the header text is from the
/// left one, and the text keeps clear of it.
final class FormHeaderFooterView: UITableViewHeaderFooterView {
    static let headerID = "FormHeader"
    static let footerID = "FormFooter"
    var text: String?
    private(set) var buttonTitle: String?
    private var button: UIButton?
    private var onButton: (@MainActor () -> Void)?
    /// Space the button's own insets add around its title (keeps the tap area larger than the text).
    private static let buttonInset: CGFloat = 8

    func configure(_ text: String, footer: Bool, button spec: FormHeaderButton? = nil, keepsCase: Bool = false) {
        self.text = text
        var c: UIListContentConfiguration = footer ? .groupedFooter() : .groupedHeader()
        c.text = text
        if keepsCase { c.textProperties.transform = .none }
        buttonTitle = spec?.title
        onButton = spec?.action
        if let spec = spec {
            let b = button ?? makeButton()
            var bc = b.configuration ?? .plain()
            var title = AttributedString(spec.title)
            title.font = c.textProperties.font
            bc.attributedTitle = title
            b.configuration = bc
            b.accessibilityLabel = spec.accessibilityLabel
            b.isHidden = false
            b.sizeToFit()
            c.directionalLayoutMargins.trailing += b.bounds.width - 2 * Self.buttonInset + 8   // the text never runs under it
        } else {
            button?.isHidden = true
        }
        contentConfiguration = c
        setNeedsLayout()
    }

    private func makeButton() -> UIButton {
        var bc = UIButton.Configuration.plain()
        bc.baseForegroundColor = .link   // a header inherits a dimmed tint
        bc.contentInsets = NSDirectionalEdgeInsets(top: 6, leading: Self.buttonInset, bottom: 6, trailing: Self.buttonInset)
        let b = UIButton(configuration: bc, primaryAction: UIAction { [weak self] _ in self?.onButton?() })
        addSubview(b)
        button = b
        return b
    }

    override func layoutSubviews() {
        super.layoutSubviews()
        guard let b = button, !b.isHidden else { return }
        contentView.layoutIfNeeded()   // the list content view places its label in its own layout pass
        guard let label = Self.label(in: contentView, text: text) else { return }
        let lf = label.convert(label.bounds, to: self)
        b.sizeToFit()
        let w = b.bounds.width, h = b.bounds.height
        b.frame = CGRect(x: bounds.width - lf.minX - w + Self.buttonInset, y: lf.midY - h / 2, width: w, height: h)
        bringSubviewToFront(b)   // the content view comes back on top when the header is configured, and took the taps
    }

    /// The list content view's text label.
    private static func label(in view: UIView, text: String?) -> UILabel? {
        var pending: [UIView] = [view]
        while let v = pending.popLast() {
            if let l = v as? UILabel, l.text != nil, !l.isHidden { return l }
            pending.append(contentsOf: v.subviews)
        }
        return nil
    }
}

/// The content of a `.progress` row: its title (all lines it needs) with the progress bar under it.
struct ProgressRowContent: UIContentConfiguration, Hashable {
    var text: String
    var color: UIColor
    var font: UIFont
    var progress: Float

    func makeContentView() -> UIView & UIContentView { ProgressRowContentView(self) }
    func updated(for state: UIConfigurationState) -> ProgressRowContent { self }
}

final class ProgressRowContentView: UIView, UIContentView {
    private let label = UILabel()
    private let bar = UIProgressView(progressViewStyle: .default)
    private var current: ProgressRowContent

    init(_ c: ProgressRowContent) {
        current = c
        super.init(frame: .zero)
        directionalLayoutMargins = UIListContentConfiguration.cell().directionalLayoutMargins
        label.numberOfLines = 0
        label.adjustsFontForContentSizeCategory = true
        bar.isAccessibilityElement = false   // the row's title says it ("Imported 3 of 12")
        let stack = UIStackView(arrangedSubviews: [label, bar])
        stack.axis = .vertical
        stack.spacing = 8
        stack.translatesAutoresizingMaskIntoConstraints = false
        addSubview(stack)
        let g = layoutMarginsGuide
        NSLayoutConstraint.activate([
            stack.leadingAnchor.constraint(equalTo: g.leadingAnchor),
            stack.trailingAnchor.constraint(equalTo: g.trailingAnchor),
            stack.topAnchor.constraint(equalTo: g.topAnchor),
            stack.bottomAnchor.constraint(equalTo: g.bottomAnchor),
        ])
        apply(c, animated: false)
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    var configuration: UIContentConfiguration {
        get { current }
        set {
            guard let c = newValue as? ProgressRowContent else { return }
            apply(c, animated: window != nil && c.progress > current.progress)
        }
    }

    private func apply(_ c: ProgressRowContent, animated: Bool) {
        current = c
        label.text = c.text
        label.textColor = c.color
        label.font = c.font
        bar.setProgress(c.progress, animated: animated)
    }
}

/// A section footer with a link in it (FormSection.footerLink): the footer's text as a plain footer sets it, with the
/// link's part in the link colour. A tap on that part runs the link's action. VoiceOver reads the footer as one link.
final class FormLinkFooterView: UITableViewHeaderFooterView {
    static let reuseID = "FormLinkFooter"
    private(set) var text: String?
    private var link: FormLink?
    private var linkRange = NSRange(location: NSNotFound, length: 0)
    private let textView: UITextView = {
        if #available(iOS 16.0, *) { return UITextView(usingTextLayoutManager: false) }   // TextKit 1: the tap's hit test
        return UITextView()
    }()

    override init(reuseIdentifier: String?) {
        super.init(reuseIdentifier: reuseIdentifier)
        textView.isEditable = false
        textView.isSelectable = false
        textView.isScrollEnabled = false
        textView.backgroundColor = .clear
        textView.textContainerInset = .zero
        textView.textContainer.lineFragmentPadding = 0
        textView.isAccessibilityElement = false
        textView.translatesAutoresizingMaskIntoConstraints = false
        contentView.addSubview(textView)
        let m = UIListContentConfiguration.groupedFooter().directionalLayoutMargins
        let g = contentView.layoutMarginsGuide
        let bottom = textView.bottomAnchor.constraint(equalTo: contentView.bottomAnchor, constant: -m.bottom)
        bottom.priority = .defaultHigh   // the table's first, estimated height
        NSLayoutConstraint.activate([
            textView.leadingAnchor.constraint(equalTo: g.leadingAnchor),
            textView.trailingAnchor.constraint(equalTo: g.trailingAnchor),
            textView.topAnchor.constraint(equalTo: contentView.topAnchor, constant: m.top),
            bottom,
        ])
        textView.addGestureRecognizer(UITapGestureRecognizer(target: self, action: #selector(tapped(_:))))
        isAccessibilityElement = true
        accessibilityTraits = .link
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    func configure(_ text: String, link: FormLink) {
        self.text = text
        self.link = link
        accessibilityLabel = text
        render()
    }

    private func render() {
        guard let text = text else { return }
        let font = UIFont.preferredFont(forTextStyle: .footnote, compatibleWith: traitCollection)
        let s = NSMutableAttributedString(string: text, attributes: [.font: font, .foregroundColor: UIColor.secondaryLabel])
        if let l = link, let r = text.range(of: l.text) {
            linkRange = NSRange(r, in: text)
            s.addAttribute(.foregroundColor, value: UIColor.link, range: linkRange)
        } else {
            linkRange = NSRange(location: NSNotFound, length: 0)
        }
        textView.attributedText = s
    }

    override func traitCollectionDidChange(_ previous: UITraitCollection?) {
        super.traitCollectionDidChange(previous)
        if previous?.preferredContentSizeCategory != traitCollection.preferredContentSizeCategory { render() }
    }

    @objc private func tapped(_ g: UITapGestureRecognizer) {
        guard linkRange.location != NSNotFound else { return }
        let lm = textView.layoutManager, tc = textView.textContainer
        let p = g.location(in: textView)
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

// MARK: - Data source

final class FormDataSource: UITableViewDiffableDataSource<String, String> {
    weak var owner: FormViewController?

    override func tableView(_ tableView: UITableView, canEditRowAt indexPath: IndexPath) -> Bool {
        guard let o = owner, let r = o.row(at: indexPath) else { return false }
        if o.multiSelecting { return r.selectable }
        return r.leadingSwipe != nil || r.trailingSwipe != nil
    }

    override func sectionIndexTitles(for tableView: UITableView) -> [String]? {
        owner?.indexTitles
    }

    override func tableView(_ tableView: UITableView, sectionForSectionIndexTitle title: String, at index: Int) -> Int {
        owner?.section(forIndexTitleAt: index) ?? 0
    }
}

// MARK: - Controller

class FormViewController: UIViewController, UITableViewDelegate, UISearchBarDelegate {
    let tableView: UITableView
    private(set) var dataSource: FormDataSource!
    private(set) var sections: [FormSection] = []
    private var rowsByID: [String: FormRow] = [:]
    private(set) var searchBar: UISearchBar?
    private let emptyView = EmptyStateView()
    /// Lists longer than this apply structure changes without animation.
    var animationLimit = 60
    /// Shown as the table's section index when non-nil (long lists only).
    var indexTitles: [String]?
    private var indexSections: [Int] = []
    private let searchPlaceholder: String?
    /// The real heights of rows (by id) and of section headers and footers (by section id) once shown. They are the
    /// table's estimates from then on: with the default estimate, an update while scrolled down re-measured the
    /// sections above with wrong heights and the scroll position jumped.
    private var rowHeights: [String: CGFloat] = [:]
    private var headerHeights: [String: CGFloat] = [:]
    /// Multi-select mode (setMultiSelect): rows with `selectable` get selection circles, taps pick them.
    private(set) var multiSelecting = false
    private var footerHeights: [String: CGFloat] = [:]

    init(style: UITableView.Style = .insetGrouped, searchPlaceholder: String? = nil) {
        tableView = UITableView(frame: .zero, style: style)
        self.searchPlaceholder = searchPlaceholder
        super.init(nibName: nil, bundle: nil)
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    override func viewDidLoad() {
        super.viewDidLoad()
        view.backgroundColor = .systemGroupedBackground
        tableView.backgroundColor = tableView.style == .plain ? .systemBackground : .systemGroupedBackground
        tableView.register(FormCell.self, forCellReuseIdentifier: FormCell.reuseID)
        tableView.register(FormHeaderFooterView.self, forHeaderFooterViewReuseIdentifier: FormHeaderFooterView.headerID)
        tableView.register(FormHeaderFooterView.self, forHeaderFooterViewReuseIdentifier: FormHeaderFooterView.footerID)
        tableView.register(FormLinkFooterView.self, forHeaderFooterViewReuseIdentifier: FormLinkFooterView.reuseID)
        tableView.estimatedRowHeight = 52
        tableView.rowHeight = UITableView.automaticDimension
        tableView.estimatedSectionHeaderHeight = 28
        tableView.estimatedSectionFooterHeight = 28
        tableView.sectionHeaderHeight = UITableView.automaticDimension
        tableView.sectionFooterHeight = UITableView.automaticDimension
        tableView.keyboardDismissMode = .onDrag
        tableView.cellLayoutMarginsFollowReadableWidth = false
        tableView.sectionIndexBackgroundColor = .clear
        tableView.delegate = self
        let ds = FormDataSource(tableView: tableView) { [weak self] tv, ip, id in
            let cell = tv.dequeueReusableCell(withIdentifier: FormCell.reuseID, for: ip) as! FormCell
            if cell.activate == nil {
                cell.activate = { [weak self] id in self?.performRow(id) ?? false }
            }
            if let r = self?.rowsByID[id] { cell.configure(r) }
            return cell
        }
        ds.owner = self
        ds.defaultRowAnimation = .fade
        dataSource = ds

        tableView.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(tableView)
        var top = view.topAnchor
        if let p = searchPlaceholder {
            let sb = UISearchBar()
            sb.searchBarStyle = .minimal
            sb.placeholder = p
            sb.autocapitalizationType = .none
            sb.autocorrectionType = .no
            sb.spellCheckingType = .no
            sb.returnKeyType = .search
            sb.enablesReturnKeyAutomatically = false
            sb.delegate = self
            sb.accessibilityLabel = L.search.s
            sb.searchTextField.accessibilityLabel = L.search.s
            sb.backgroundColor = tableView.backgroundColor
            sb.translatesAutoresizingMaskIntoConstraints = false
            view.addSubview(sb)
            NSLayoutConstraint.activate([
                sb.topAnchor.constraint(equalTo: view.safeAreaLayoutGuide.topAnchor),
                sb.leadingAnchor.constraint(equalTo: view.safeAreaLayoutGuide.leadingAnchor, constant: 8),
                sb.trailingAnchor.constraint(equalTo: view.safeAreaLayoutGuide.trailingAnchor, constant: -8),
            ])
            searchBar = sb
            top = sb.bottomAnchor
        }
        NSLayoutConstraint.activate([
            tableView.topAnchor.constraint(equalTo: top),
            tableView.leadingAnchor.constraint(equalTo: view.leadingAnchor),
            tableView.trailingAnchor.constraint(equalTo: view.trailingAnchor),
            tableView.bottomAnchor.constraint(equalTo: view.keyboardLayoutGuide.topAnchor),
        ])
        if searchBar != nil {
            // the search bar sits outside the scroll view: the table's own top inset would double the gap
            tableView.contentInsetAdjustmentBehavior = .automatic
        }
    }

    // ---- data ----

    func row(at ip: IndexPath) -> FormRow? {
        guard let id = dataSource.itemIdentifier(for: ip) else { return nil }
        return rowsByID[id]
    }

    func row(id: String) -> FormRow? { rowsByID[id] }

    func section(forIndexTitleAt index: Int) -> Int {
        index < indexSections.count ? indexSections[index] : 0
    }

    /// Replaces the content. Same ids → visible cells are updated in place; otherwise a snapshot is applied.
    func setSections(_ newSections: [FormSection], animated: Bool? = nil) {
        loadViewIfNeeded()
        // diffable data sources require unique ids; drop duplicates defensively
        var seenRows = Set<String>()
        var seenSections = Set<String>()
        var clean: [FormSection] = []
        var byID: [String: FormRow] = [:]
        var dropped: [String] = []
        for var s in newSections {
            guard seenSections.insert(s.id).inserted else { dropped.append("section " + s.id); continue }
            s.rows = s.rows.filter { r in
                if seenRows.insert(r.id).inserted { return true }
                dropped.append(r.id)
                return false
            }
            for r in s.rows { byID[r.id] = r }
            clean.append(s)
        }
        if !dropped.isEmpty { Core.log(.ui, "\(type(of: self)): duplicate row ids dropped: \(dropped.prefix(5).joined(separator: ", "))", level: .warning) }
        let sameStructure = clean.count == sections.count
            && zip(clean, sections).allSatisfy { a, b in a.id == b.id && a.rows.count == b.rows.count && a.rows.map(\.id) == b.rows.map(\.id) }
        sections = clean
        rowsByID = byID
        let titles = clean.compactMap { $0.indexTitle }
        let hadIndex = indexTitles != nil
        if titles.count >= 2 {
            indexTitles = titles
            indexSections = clean.enumerated().compactMap { $0.element.indexTitle == nil ? nil : $0.offset }
        } else {
            indexTitles = nil
            indexSections = []
        }

        if !sameStructure {
            var snap = NSDiffableDataSourceSnapshot<String, String>()
            for s in clean {
                snap.appendSections([s.id])
                snap.appendItems(s.rows.map(\.id), toSection: s.id)
            }
            let total = byID.count
            let hadRows = dataSource.snapshot().numberOfItems > 0
            let animate = (animated ?? true) && hadRows && total <= animationLimit && isOnScreen
            // A row whose content changed while the table animates rows in or out keeps its old height: the re-measure
            // that refreshVisible asks for below does not take during the animation, so it is asked again after it.
            dataSource.apply(snap, animatingDifferences: animate) { [weak self] in
                if animate { self?.remeasureIfNeeded() }
            }
            tableView.reloadSectionIndexTitles()
            // Cells laid out before the index appeared (or after it went away) keep their old inset-grouped width;
            // only a reload lays them out again. Lists with an index have no switches, so nothing can flicker.
            if hadIndex != (indexTitles != nil) {
                UIView.performWithoutAnimation { tableView.reloadData() }
            }
        }
        refreshVisible(force: false)
    }

    /// Re-configures visible cells whose row changed and updates visible headers/footers in place. The table measures
    /// its rows again only when one of them now needs another height (a value that changes every 2 s does not), and
    /// then keeps the row at the top of the screen where it was, so content above it cannot push the page around.
    func refreshVisible(force: Bool) {
        var heightsChanged = false
        // Each cell is refreshed with its own row (by id), never with whatever row its index path holds now: right after
        // an animated apply the cell at an index path can still be the one of the row that was there before, and giving
        // it another row's content mixed rows up (0.8.1: a version row turned into a second preview row, which took the
        // session's views from the real one). Cells of rows that are gone are left to the apply.
        for case let cell as FormCell in tableView.visibleCells {
            guard let id = cell.rowID, let r = rowsByID[id] else { continue }
            if force || cell.signature != r.signature {
                cell.configure(r)
                if !heightsChanged && needsNewHeight(cell) { heightsChanged = true }
            }
        }
        for (i, s) in sections.enumerated() where i < tableView.numberOfSections {
            if let h = tableView.headerView(forSection: i) as? FormHeaderFooterView, let t = s.header,
               h.text != t || h.buttonTitle != s.headerButton?.title {
                h.configure(t, footer: false, button: s.headerButton, keepsCase: s.headerKeepsCase); heightsChanged = true
            }
            if let f = tableView.footerView(forSection: i) as? FormHeaderFooterView, let t = s.footer, f.text != t {
                f.configure(t, footer: true); heightsChanged = true
            }
            if let f = tableView.footerView(forSection: i) as? FormLinkFooterView, let t = s.footer, let l = s.footerLink, f.text != t {
                f.configure(t, link: l); heightsChanged = true
            }
        }
        if heightsChanged && isOnScreen {
            keepingTopRowInPlace {
                UIView.performWithoutAnimation { tableView.performBatchUpdates(nil) }
            }
        }
    }

    /// After an animated apply: the table measures its rows again when a visible one no longer fits its height.
    private func remeasureIfNeeded() {
        guard isOnScreen, tableView.visibleCells.contains(where: { needsNewHeight($0) }) else { return }
        keepingTopRowInPlace { UIView.performWithoutAnimation { tableView.performBatchUpdates(nil) } }
    }

    /// Whether a configured cell's content no longer fits the height the table gave it.
    private func needsNewHeight(_ cell: UITableViewCell) -> Bool {
        let content = cell.contentView
        guard content.bounds.width > 0 else { return true }
        let fit = content.systemLayoutSizeFitting(CGSize(width: content.bounds.width, height: UIView.layoutFittingCompressedSize.height),
                                                  withHorizontalFittingPriority: .required,
                                                  verticalFittingPriority: .fittingSizeLevel).height
        return abs(fit - content.bounds.height) > 0.5
    }

    /// Runs `update` and then scrolls by however far it moved the row at the top edge of the screen (none at the very
    /// top of the list, where the page simply grows downwards).
    private func keepingTopRowInPlace(_ update: () -> Void) {
        let top = tableView.contentOffset.y + tableView.adjustedContentInset.top
        guard top > 1, let ip = (tableView.indexPathsForVisibleRows ?? []).first(where: { tableView.rectForRow(at: $0).maxY > top }),
              let id = dataSource.itemIdentifier(for: ip) else { update(); return }
        let before = tableView.rectForRow(at: ip).minY - tableView.contentOffset.y
        update()
        guard let now = dataSource.indexPath(for: id) else { return }
        let shift = tableView.rectForRow(at: now).minY - tableView.contentOffset.y - before
        guard abs(shift) > 0.5 else { return }
        let maxY = max(-tableView.adjustedContentInset.top,
                       tableView.contentSize.height - tableView.bounds.height + tableView.adjustedContentInset.bottom)
        let y = min(max(tableView.contentOffset.y + shift, -tableView.adjustedContentInset.top), maxY)
        tableView.contentOffset = CGPoint(x: tableView.contentOffset.x, y: y)
    }

    /// Scrolls the section `id` to the top (as far as the content allows); no-op for an unknown id.
    func scrollToSection(_ id: String, animated: Bool = false) {
        guard let i = sections.firstIndex(where: { $0.id == id }), i < tableView.numberOfSections else { return }
        tableView.layoutIfNeeded()
        tableView.scrollToRow(at: IndexPath(row: NSNotFound, section: i), at: .top, animated: animated)
    }

    func setEmptyState(_ e: EmptyState?) {
        loadViewIfNeeded()
        if let e = e {
            emptyView.configure(e)
            tableView.backgroundView = emptyView
        } else if tableView.backgroundView != nil {
            tableView.backgroundView = nil
        }
    }

    override func traitCollectionDidChange(_ previous: UITraitCollection?) {
        super.traitCollectionDidChange(previous)
        // The controller gets the new appearance before its cells. Let their traits update before rendering tiles.
        if previous?.userInterfaceStyle != traitCollection.userInterfaceStyle, isViewLoaded {
            DispatchQueue.main.async { [weak self] in self?.refreshVisible(force: true) }
        }
    }

    // ---- multi-select ----

    /// Enters or leaves multi-select mode (the table's editing state with multiple selection). Leaving clears the
    /// selection.
    func setMultiSelect(_ on: Bool, animated: Bool) {
        loadViewIfNeeded()
        guard on != multiSelecting else { return }
        multiSelecting = on
        tableView.allowsMultipleSelectionDuringEditing = on
        tableView.setEditing(on, animated: animated)
    }

    /// The ids of the picked rows that are in the table now.
    var selectedRowIDs: [String] {
        (tableView.indexPathsForSelectedRows ?? []).compactMap { dataSource.itemIdentifier(for: $0) }
    }

    /// Picks or unpicks rows by id (rows not in the table are ignored); no change callback.
    func setSelected(_ ids: Set<String>) {
        guard multiSelecting else { return }
        for s in sections {
            for r in s.rows where r.selectable {
                guard let ip = dataSource.indexPath(for: r.id) else { continue }
                let picked = tableView.indexPathsForSelectedRows?.contains(ip) ?? false
                if ids.contains(r.id) && !picked { tableView.selectRow(at: ip, animated: false, scrollPosition: .none) }
                if !ids.contains(r.id) && picked { tableView.deselectRow(at: ip, animated: false) }
            }
        }
    }

    /// Subclasses hear every pick and unpick of multi-select mode here.
    func multiSelectionChanged() {}

    // ---- search ----

    /// Subclasses filter here.
    func searchTextChanged(_ text: String) {}

    /// Subclasses start work here for a row that is about to be shown (e.g. fetching its image).
    func willDisplayRow(_ id: String) {}

    // Measured heights are only kept when real. A page rebuilt while it is not on screen (another tab, under a pushed
    // page) is laid out at no size, so its first header measures 0; an estimate of 0 then makes UIKit treat the
    // section as having no header for good (the Standing header went missing after all mods were removed and new
    // ones imported).
    private static let minMeasured: CGFloat = 2

    func tableView(_ tableView: UITableView, willDisplay cell: UITableViewCell, forRowAt indexPath: IndexPath) {
        guard let id = dataSource.itemIdentifier(for: indexPath) else { return }
        if cell.bounds.height >= Self.minMeasured { rowHeights[id] = cell.bounds.height }
        willDisplayRow(id)
    }

    func tableView(_ tableView: UITableView, didEndDisplaying cell: UITableViewCell, forRowAt indexPath: IndexPath) {
        if let id = (cell as? FormCell)?.rowID, cell.bounds.height >= Self.minMeasured { rowHeights[id] = cell.bounds.height }
    }

    func tableView(_ tableView: UITableView, estimatedHeightForRowAt indexPath: IndexPath) -> CGFloat {
        dataSource.itemIdentifier(for: indexPath).flatMap { rowHeights[$0] } ?? tableView.estimatedRowHeight
    }

    func tableView(_ tableView: UITableView, willDisplayHeaderView view: UIView, forSection section: Int) {
        if section < sections.count, view.bounds.height >= Self.minMeasured { headerHeights[sections[section].id] = view.bounds.height }
    }

    func tableView(_ tableView: UITableView, willDisplayFooterView view: UIView, forSection section: Int) {
        if section < sections.count, view.bounds.height >= Self.minMeasured { footerHeights[sections[section].id] = view.bounds.height }
    }

    func tableView(_ tableView: UITableView, estimatedHeightForHeaderInSection section: Int) -> CGFloat {
        guard section < sections.count else { return 0 }
        if sections[section].header == nil { return section == 0 ? 12 : 8 }
        return headerHeights[sections[section].id] ?? tableView.estimatedSectionHeaderHeight
    }

    func tableView(_ tableView: UITableView, estimatedHeightForFooterInSection section: Int) -> CGFloat {
        guard section < sections.count else { return 0 }
        if sections[section].footer == nil { return 12 }
        return footerHeights[sections[section].id] ?? tableView.estimatedSectionFooterHeight
    }

    func searchBar(_ searchBar: UISearchBar, textDidChange searchText: String) { searchTextChanged(searchText) }
    func searchBarSearchButtonClicked(_ searchBar: UISearchBar) { searchBar.resignFirstResponder() }

    // ---- delegate ----

    func tableView(_ tableView: UITableView, viewForHeaderInSection section: Int) -> UIView? {
        guard section < sections.count, let t = sections[section].header else { return nil }
        let v = tableView.dequeueReusableHeaderFooterView(withIdentifier: FormHeaderFooterView.headerID) as! FormHeaderFooterView
        v.configure(t, footer: false, button: sections[section].headerButton, keepsCase: sections[section].headerKeepsCase)
        return v
    }

    func tableView(_ tableView: UITableView, viewForFooterInSection section: Int) -> UIView? {
        guard section < sections.count, let t = sections[section].footer else { return nil }
        if let l = sections[section].footerLink {
            let v = tableView.dequeueReusableHeaderFooterView(withIdentifier: FormLinkFooterView.reuseID) as! FormLinkFooterView
            v.configure(t, link: l)
            return v
        }
        let v = tableView.dequeueReusableHeaderFooterView(withIdentifier: FormHeaderFooterView.footerID) as! FormHeaderFooterView
        v.configure(t, footer: true)
        return v
    }

    func tableView(_ tableView: UITableView, heightForHeaderInSection section: Int) -> CGFloat {
        guard section < sections.count else { return 0 }
        if sections[section].header == nil { return section == 0 ? 12 : 8 }
        return UITableView.automaticDimension
    }

    func tableView(_ tableView: UITableView, heightForFooterInSection section: Int) -> CGFloat {
        guard section < sections.count else { return 0 }
        return sections[section].footer == nil ? 12 : UITableView.automaticDimension
    }

    func tableView(_ tableView: UITableView, shouldHighlightRowAt indexPath: IndexPath) -> Bool {
        guard let r = row(at: indexPath) else { return false }
        if multiSelecting { return r.selectable }
        return r.action != nil && r.enabled
    }

    func tableView(_ tableView: UITableView, willSelectRowAt indexPath: IndexPath) -> IndexPath? {
        if multiSelecting, row(at: indexPath)?.selectable != true { return nil }
        return indexPath
    }

    func tableView(_ tableView: UITableView, didSelectRowAt indexPath: IndexPath) {
        if multiSelecting { multiSelectionChanged(); return }
        tableView.deselectRow(at: indexPath, animated: true)
        guard let id = dataSource.itemIdentifier(for: indexPath) else { return }
        _ = performRow(id)
    }

    func tableView(_ tableView: UITableView, didDeselectRowAt indexPath: IndexPath) {
        if multiSelecting { multiSelectionChanged() }
    }

    /// Runs the current action of a row (tap, VoiceOver / macOS accessibility press); in multi-select mode it picks or
    /// unpicks the row instead.
    @discardableResult func performRow(_ id: String) -> Bool {
        if multiSelecting {
            guard rowsByID[id]?.selectable == true, let ip = dataSource.indexPath(for: id) else { return false }
            if tableView.indexPathsForSelectedRows?.contains(ip) == true {
                tableView.deselectRow(at: ip, animated: false)
            } else {
                tableView.selectRow(at: ip, animated: false, scrollPosition: .none)
            }
            multiSelectionChanged()
            return true
        }
        guard let r = rowsByID[id], r.enabled, let a = r.action else { return false }
        a()
        return true
    }

    func tableView(_ tableView: UITableView, leadingSwipeActionsConfigurationForRowAt indexPath: IndexPath) -> UISwipeActionsConfiguration? {
        guard !multiSelecting, let acts = row(at: indexPath)?.leadingSwipe?(), !acts.isEmpty else { return nil }
        let c = UISwipeActionsConfiguration(actions: acts)
        c.performsFirstActionWithFullSwipe = true
        return c
    }

    func tableView(_ tableView: UITableView, trailingSwipeActionsConfigurationForRowAt indexPath: IndexPath) -> UISwipeActionsConfiguration? {
        guard !multiSelecting, let acts = row(at: indexPath)?.trailingSwipe?(), !acts.isEmpty else { return nil }
        let c = UISwipeActionsConfiguration(actions: acts)
        c.performsFirstActionWithFullSwipe = false
        return c
    }

    func tableView(_ tableView: UITableView, contextMenuConfigurationForRowAt indexPath: IndexPath, point: CGPoint) -> UIContextMenuConfiguration? {
        guard !multiSelecting, let r = row(at: indexPath), let make = r.menu else { return nil }
        return UIContextMenuConfiguration(identifier: r.id as NSString, previewProvider: nil) { _ in make() }
    }
}

// MARK: - Swipe action helper

@MainActor
func swipe(_ title: String, symbol: String, color: UIColor, style: UIContextualAction.Style = .normal,
           _ handler: @escaping @MainActor () -> Void) -> UIContextualAction {
    let a = UIContextualAction(style: style, title: title) { _, _, done in
        handler()
        done(true)
    }
    a.image = UIImage(systemName: symbol)
    a.backgroundColor = color
    return a
}
