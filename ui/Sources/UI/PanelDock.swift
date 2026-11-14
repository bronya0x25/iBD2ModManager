// PanelDock.swift — the row under the panel's card: the tabs in a capsule of their own and, a little to its right, a
// round close button (the panel's only Close: the pages' bars have none). Both rest on the blurred game, not
// on the panel's background. PanelViewController owns it (the tab bar controller's own bar is hidden) and keeps its
// items, badges and selection in step with the pages.
//
// Two looks, chosen once per launch by ChromeStyle.liquidGlass: where UIKit draws its iOS 26 look (Liquid Glass) the
// capsule is the system's glass material (UIGlassEffect) and the close button a glass button; in the older look (iOS
// before 26, or a game built against an older SDK: PlayCover stamps the game "sdk 14.0" on the Mac) both are a
// blurred material of the same shapes. The items are drawn here (an icon over a title, a pill behind the selected one,
// a red badge), not by a UITabBar: in the iOS 26 look a UITabBar outside a tab bar controller draws its own glass
// platter, sized to its items and padded for the screen's bottom edge, whatever its appearance says. The capsule is
// sized to its items, as the system's floating tab bar is. VoiceOver reads it as a tab bar (the .tabBar trait).
import UIKit
import MachO

/// Whether UIKit draws its iOS 26 look (Liquid Glass) in this process. UIKit picks the look by the SDK the main
/// executable was built against (its LC_BUILD_VERSION) unless the app opts out (UIDesignRequiresCompatibility). The
/// game on an iPhone is built with a current SDK; PlayCover rewrites it to 14.0 on the Mac.
enum ChromeStyle {
    static let liquidGlass: Bool = {
        guard #available(iOS 26.0, *) else { return false }
        if (Bundle.main.object(forInfoDictionaryKey: "UIDesignRequiresCompatibility") as? Bool) == true { return false }
        return (mainExecutableSDK() >> 16) >= 26
    }()

    /// The main executable's SDK version (xxxx.yy.zz in nibbles, as LC_BUILD_VERSION stores it); 0 when not found.
    private static func mainExecutableSDK() -> UInt32 {
        guard let header = _dyld_get_image_header(0), header.pointee.magic == MH_MAGIC_64 else { return 0 }
        var p = UnsafeRawPointer(header).advanced(by: MemoryLayout<mach_header_64>.size)
        for _ in 0..<header.pointee.ncmds {
            let lc = p.load(as: load_command.self)
            if lc.cmd == UInt32(LC_BUILD_VERSION) { return p.load(as: build_version_command.self).sdk }
            p = p.advanced(by: Int(lc.cmdsize))
        }
        return 0
    }
}

final class PanelDock: UIView {
    struct Item {
        let tag: Int
        let title: String
        let image: UIImage?
    }

    /// A tab was chosen (its item's tag), also when it was already the selected one.
    var onSelect: ((Int) -> Void)?
    var onClose: (() -> Void)?

    private let capsule: UIVisualEffectView
    private let strip = UIView()              // in the capsule: the pill and the items
    private let pill = UIView()               // behind the selected item
    private var buttons: [DockTabButton] = []
    private var selectedTag: Int?
    private let close = UIButton(type: .system)
    private var closeMaterial: UIVisualEffectView?
    /// The row's height: the system's floating tab bar in the iOS 26 look, a classic tab bar's plus a little otherwise.
    static let height: CGFloat = ChromeStyle.liquidGlass ? 62 : 52
    /// The space between the capsule and the close button; the pill's inset in the capsule; an item's width range.
    private static let spacing: CGFloat = 10
    private static let inset: CGFloat = 4
    private static let itemWidth: ClosedRange<CGFloat> = 72...104

    override init(frame: CGRect) {
        var glass: UIVisualEffect = UIBlurEffect(style: .systemThickMaterial)
        if ChromeStyle.liquidGlass, #available(iOS 26.0, *) {
            let g = UIGlassEffect()
            g.isInteractive = true
            glass = g
        }
        capsule = UIVisualEffectView(effect: glass)
        super.init(frame: frame)
        backgroundColor = .clear
        capsule.clipsToBounds = true
        capsule.layer.cornerCurve = .continuous
        pill.backgroundColor = .tertiarySystemFill
        pill.layer.cornerCurve = .continuous
        pill.isUserInteractionEnabled = false
        strip.addSubview(pill)
        strip.accessibilityTraits = .tabBar
        strip.addInteraction(UILargeContentViewerInteraction())
        capsule.contentView.addSubview(strip)
        addSubview(capsule)
        let symbol = UIImage(systemName: "xmark", withConfiguration: UIImage.SymbolConfiguration(pointSize: 17, weight: .semibold))
        if ChromeStyle.liquidGlass, #available(iOS 26.0, *) {
            var c = UIButton.Configuration.glass()
            c.image = symbol
            c.cornerStyle = .capsule
            c.baseForegroundColor = .label
            close.configuration = c
        } else {
            capsule.layer.borderWidth = 1 / UIScreen.main.scale
            capsule.layer.borderColor = UIColor.separator.cgColor
            let cm = UIVisualEffectView(effect: UIBlurEffect(style: .systemThickMaterial))
            cm.isUserInteractionEnabled = false
            cm.clipsToBounds = true
            cm.layer.borderWidth = 1 / UIScreen.main.scale
            cm.layer.borderColor = UIColor.separator.cgColor
            addSubview(cm)
            closeMaterial = cm
            close.setImage(symbol, for: .normal)
            close.tintColor = .label
        }
        close.accessibilityLabel = L.close.s
        close.addAction(UIAction { [weak self] _ in self?.onClose?() }, for: .touchUpInside)
        addSubview(close)
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    func setItems(_ items: [Item]) {
        buttons.forEach { $0.removeFromSuperview() }
        buttons = items.map { item in
            let b = DockTabButton(item: item)
            b.addAction(UIAction { [weak self] _ in self?.onSelect?(item.tag) }, for: .touchUpInside)
            strip.addSubview(b)
            return b
        }
        applySelection(animated: false)
        setNeedsLayout()
    }

    func select(tag: Int) {
        guard tag != selectedTag else { return }
        selectedTag = tag
        applySelection(animated: window != nil && !strip.bounds.isEmpty)
    }

    /// The badge of an item ("3", "!"), and what VoiceOver says for it.
    func setBadge(_ text: String?, accessibilityValue: String? = nil, tag: Int) {
        guard let b = buttons.first(where: { $0.tag == tag }) else { return }
        b.badge = text
        b.accessibilityValue = accessibilityValue ?? text
    }

    func setCloseLabel(_ text: String) { close.accessibilityLabel = text }

    private func applySelection(animated: Bool) {
        for b in buttons { b.isSelected = b.tag == selectedTag }
        let target = pillFrame()
        pill.isHidden = target == nil
        guard let f = target else { return }
        if animated {
            UIView.animate(withDuration: 0.4, delay: 0, usingSpringWithDamping: 0.82, initialSpringVelocity: 0,
                           options: [.beginFromCurrentState, .allowUserInteraction]) { self.pill.frame = f }
        } else {
            pill.frame = f
        }
    }

    private func pillFrame() -> CGRect? {
        buttons.first { $0.tag == selectedTag }.map { $0.frame }
    }

    override func layoutSubviews() {
        super.layoutSubviews()
        let h = bounds.height
        let n = CGFloat(max(1, buttons.count))
        // the items' natural width (the widest title plus room), then what fits beside the close button
        let natural = buttons.map { $0.naturalWidth }.max() ?? Self.itemWidth.lowerBound
        let item = min(max(natural, Self.itemWidth.lowerBound), Self.itemWidth.upperBound)
        let room = bounds.width - h - Self.spacing - 2 * Self.inset
        let w = max(0, min(item, room / n))
        let cw = w * n + 2 * Self.inset
        let x0 = (bounds.width - (cw + Self.spacing + h)) / 2   // the capsule and the button, centred together
        capsule.frame = CGRect(x: x0, y: 0, width: cw, height: h)
        capsule.layer.cornerRadius = h / 2
        strip.frame = capsule.bounds.insetBy(dx: Self.inset, dy: Self.inset)
        for (i, b) in buttons.enumerated() { b.frame = CGRect(x: CGFloat(i) * w, y: 0, width: w, height: strip.bounds.height) }
        pill.layer.cornerRadius = strip.bounds.height / 2
        if let f = pillFrame() { pill.layer.removeAllAnimations(); pill.frame = f }
        let b = CGRect(x: capsule.frame.maxX + Self.spacing, y: 0, width: h, height: h)
        close.frame = b
        closeMaterial?.frame = b
        closeMaterial?.layer.cornerRadius = h / 2
    }

    override func traitCollectionDidChange(_ previous: UITraitCollection?) {
        super.traitCollectionDidChange(previous)
        if previous?.userInterfaceStyle != traitCollection.userInterfaceStyle {
            let c = UIColor.separator.resolvedColor(with: traitCollection).cgColor
            if capsule.layer.borderWidth > 0 { capsule.layer.borderColor = c }
            closeMaterial?.layer.borderColor = c
        }
    }
}

/// One tab in the dock: the icon over the title, the accent colour when selected, a red badge at the icon's corner.
private final class DockTabButton: UIControl {
    private let icon = UIImageView()
    private let title = UILabel()
    private let badgeLabel = UILabel()
    private let content = UIView()          // icon and title, scaled down while pressed
    private static let titleFont = UIFont.systemFont(ofSize: 10, weight: .semibold)

    var badge: String? {
        didSet {
            badgeLabel.text = badge
            badgeLabel.isHidden = badge?.isEmpty ?? true
            setNeedsLayout()
        }
    }

    /// The width the title needs, with room on both sides.
    var naturalWidth: CGFloat { ceil((title.text ?? "").size(withAttributes: [.font: Self.titleFont]).width) + 24 }

    init(item: PanelDock.Item) {
        super.init(frame: .zero)
        tag = item.tag
        content.isUserInteractionEnabled = false
        icon.image = item.image?.applyingSymbolConfiguration(UIImage.SymbolConfiguration(pointSize: 18, weight: .medium))
        icon.contentMode = .center
        title.text = item.title
        title.font = Self.titleFont
        title.textAlignment = .center
        title.adjustsFontSizeToFitWidth = true
        title.minimumScaleFactor = 0.75
        badgeLabel.font = .monospacedDigitSystemFont(ofSize: 11, weight: .semibold)
        badgeLabel.textColor = .white
        badgeLabel.backgroundColor = .systemRed
        badgeLabel.textAlignment = .center
        badgeLabel.clipsToBounds = true
        badgeLabel.isHidden = true
        content.addSubview(icon)
        content.addSubview(title)
        content.addSubview(badgeLabel)
        addSubview(content)
        isAccessibilityElement = true
        accessibilityLabel = item.title
        showsLargeContentViewer = true
        largeContentTitle = item.title
        largeContentImage = item.image
        scalesLargeContentImage = true
        updateColors()
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    override var isSelected: Bool { didSet { updateColors() } }

    override var isHighlighted: Bool {
        didSet {
            guard isHighlighted != oldValue else { return }
            UIView.animate(withDuration: 0.15, delay: 0, options: [.beginFromCurrentState, .allowUserInteraction]) {
                self.content.transform = self.isHighlighted ? CGAffineTransform(scaleX: 0.9, y: 0.9) : .identity
                self.content.alpha = self.isHighlighted ? 0.7 : 1
            }
        }
    }

    override var accessibilityTraits: UIAccessibilityTraits {
        get { isSelected ? [.button, .selected] : .button }
        set {}
    }

    override func tintColorDidChange() {
        super.tintColorDidChange()
        updateColors()
    }

    /// Selected: the accent colour. Otherwise the label colour on glass (as the iOS 26 tab bar) and grey in the older look.
    private func updateColors() {
        let c: UIColor = isSelected ? tintColor : (ChromeStyle.liquidGlass ? .label : .secondaryLabel)
        icon.tintColor = c
        title.textColor = c
    }

    override func layoutSubviews() {
        super.layoutSubviews()
        content.transform = .identity
        content.frame = bounds
        let iconH: CGFloat = 26, gap: CGFloat = 2, titleH = ceil(Self.titleFont.lineHeight)
        let top = floor((bounds.height - iconH - gap - titleH) / 2)
        icon.frame = CGRect(x: 0, y: top, width: bounds.width, height: iconH)
        title.frame = CGRect(x: 4, y: top + iconH + gap, width: bounds.width - 8, height: titleH)
        if !badgeLabel.isHidden {
            let bw = max(18, ceil(badgeLabel.intrinsicContentSize.width) + 10)
            badgeLabel.frame = CGRect(x: bounds.midX + 5, y: top - 4, width: bw, height: 18)
            badgeLabel.layer.cornerRadius = 9
        }
        if isHighlighted {
            content.transform = CGAffineTransform(scaleX: 0.9, y: 0.9)
        }
    }
}
