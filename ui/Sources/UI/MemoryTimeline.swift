// MemoryTimeline.swift — Settings › Memory's timeline over the last hour (bd2ml_memory_history, API 21): the footprint
// as two stacked areas, the game's own memory (grey) under the mods' (blue: the loader's mod objects), so their ratio
// shows how the cache grows in calm spells and gives way under pressure; the usable limit (pink: the memory limit
// minus the margin every memory check keeps for the game's own bursts, the line the footprint is planned against);
// shaded spells of the phone's memory-pressure level (orange = warning, red = critical, unshaded = normal); a small
// orange triangle on the top edge at each memory warning iOS sent the app itself; and a ring on the footprint where
// mod textures were evicted, sized by how much (the core adds evictions up per 5 s sample). The pressure level is a
// state: the system reports each change (WARN, CRITICAL, back to NORMAL) and nothing while it stays, so a spell runs
// from the change into it to the next change (or to now). The app's warnings are single events (no "back to normal",
// and they can repeat), hence the markers. On a Mac, which has no per-app limit, the limit line is not drawn.
import UIKit

/// The core's memory history (bd2ml_memory_history): seconds on the core's own clock, oldest first.
struct MemoryHistory: Hashable {
    struct Sample: Hashable {
        var t: Double
        var footprint: Float
        var mods: Float = 0      // the loader's own mod objects, part of the footprint
        var limit: Float         // the memory limit; < 0: no limit
        var evicted: Float = 0   // mod objects evicted since the sample before (about 5 s)
    }
    enum Kind: Int, Hashable {
        case normal = 0, warning = 1, critical = 2, iosWarning = 3
    }
    struct Event: Hashable {
        var t: Double
        var kind: Kind
        var footprint: Float = 0
    }
    var samples: [Sample] = []
    var events: [Event] = []
    var now: Double = 0
    /// What the core keeps free for the game's own bursts (bd2ml_health_t.game_margin_mb): the usable limit is the
    /// memory limit minus this.
    var margin: Float = 0

    static let maxSamples = 720
    static let maxEvents = 64
    /// No sample for longer than this: the app was in the background, so the lines break there.
    static let gap: Double = 15

    var hasLimit: Bool { samples.contains { $0.limit > 0 } }

    /// The usable limit of a sample (the memory limit minus the margin); nil without a limit.
    func usable(_ s: Sample) -> Float? { s.limit > 0 ? max(0, s.limit - margin) : nil }

    /// The spells of the phone's pressure level that is not normal, within `w`: from each change into WARN or
    /// CRITICAL to the next change of the level (or to the window's end). The level at the window's start is the one
    /// of the last change before it (normal when none is known: the core starts listening at normal and keeps the
    /// last 64 events).
    func pressureSpells(in w: ClosedRange<Double>) -> [(from: Double, to: Double, kind: Kind)] {
        var level = Kind.normal, since = w.lowerBound
        var spells: [(from: Double, to: Double, kind: Kind)] = []
        for e in events where e.kind != .iosWarning && e.t <= w.upperBound {
            if e.t < w.lowerBound { level = e.kind; continue }
            if e.kind == level { continue }
            if level != .normal, e.t > since { spells.append((since, e.t, level)) }
            level = e.kind
            since = e.t
        }
        if level != .normal, w.upperBound > since { spells.append((since, w.upperBound, level)) }
        return spells
    }

    /// The span drawn: the last hour at most, at least a minute.
    var window: ClosedRange<Double> {
        let end = max(now, samples.last?.t ?? 0)
        let start = max(end - 3600, samples.first?.t ?? end)
        return min(start, end - 60)...end
    }

    /// BD2UI_PREVIEW_MEMORY (tools/ui_preview.sh --memory): 20 minutes of a phone. The mods' share grows as characters
    /// are opened, with a small eviction on the way. "lowered": the footprint climbs into a system pressure warning, the
    /// limit is cut to 90 % of it, idle mod textures go at once, the level returns to normal and the limit grows back.
    /// Otherwise a flat limit under which the footprint settles.
    static func preview(lowered: Bool, ceiling: Float) -> MemoryHistory {
        var h = MemoryHistory()
        h.margin = 256
        let end = 1200.0
        let cutAt = 840.0, normalAt = 930.0, growAt = 1100.0, trimAt = 600.0
        var limit = ceiling
        var cut: Float = 0
        var mods: Float = 60
        var t = 0.0
        while t <= end {
            let p = Float(t / end)
            var game = 1150 + 1450 * min(1, p * 1.4) + 50 * Float(sin(t / 37))
            var evicted: Float = 0
            mods = min(mods + (t < 780 ? 2.4 : 0.6), lowered ? 460 : 420)
            if t == trimAt { evicted = 80; mods -= 80 }   // a set the game dropped, over the budget
            if lowered {
                if t >= cutAt { game -= Float(min(t - cutAt, 90)) * 4 }   // the game frees some after its warning
                if t >= cutAt && cut == 0 {
                    cut = 0.9 * (game + mods)
                    h.samples.append(Sample(t: t, footprint: game + mods, mods: mods, limit: limit))
                    limit = cut
                }
                if t == cutAt + 5 { evicted = mods - 110; mods = 110 }   // idle mod textures go at once
                if t >= growAt { limit = min(ceiling, cut + Float(t - growAt) / 60 * 128) }
            } else {
                game = min(game, ceiling - 256 - 520)
            }
            h.samples.append(Sample(t: t, footprint: game + mods, mods: mods, limit: limit, evicted: evicted))
            t += 5
        }
        if lowered {
            h.events = [Event(t: cutAt, kind: .warning), Event(t: cutAt + 5, kind: .iosWarning), Event(t: normalAt, kind: .normal)]
        }
        h.now = end
        return h
    }
}

/// The timeline row's content: a header line (title and span), the plot, the legend.
struct MemoryTimelineConfiguration: UIContentConfiguration, Hashable {
    var title: String
    var span: String
    var history: MemoryHistory

    init(history: MemoryHistory) {
        self.history = history
        title = history.hasLimit ? L.memTimeline.s : L.memFootprint.s
        let w = history.window
        span = L.memTimelineSpan.f("\(max(1, Int(((w.upperBound - w.lowerBound) / 60).rounded(.up))))")
    }

    func makeContentView() -> UIView & UIContentView { MemoryTimelineView(self) }
    func updated(for state: UIConfigurationState) -> MemoryTimelineConfiguration { self }

    /// "Footprint and Limit, last 20 min. Footprint 2650 MiB now, mods 412 MiB of it, highest 3150 MiB. Usable limit …"
    /// (VoiceOver and the macOS accessibility tree read the row as one element).
    var accessibilityText: String {
        let w = history.window
        let shown = history.samples.filter { w.contains($0.t) }
        guard let last = shown.last else { return title + ". " + L.memTimelineEmpty.s }
        let minutes = "\(max(1, Int(((w.upperBound - w.lowerBound) / 60).rounded(.up))))"
        let fpMax = shown.map(\.footprint).max() ?? last.footprint
        var limitText = ""
        let limits = shown.compactMap { history.usable($0) }
        if let now = limits.last, let low = limits.min() {
            limitText = L.memTimelineAXLimit.f(MemoryTimelineStyle.amount(Int(now)), MemoryTimelineStyle.amount(Int(low)))
        }
        let evicted = shown.reduce(Float(0)) { $0 + $1.evicted }
        let events = history.events.filter { w.contains($0.t) }
        let warnings = events.filter { $0.kind == .warning }.count
        let critical = events.filter { $0.kind == .critical }.count
        let normal = events.filter { $0.kind == .normal }.count
        let app = events.filter { $0.kind == .iosWarning }.count
        return L.memTimelineAX.f(title, minutes, MemoryTimelineStyle.amount(Int(last.footprint)), MemoryTimelineStyle.amount(Int(last.mods)),
                                 MemoryTimelineStyle.amount(Int(fpMax)), limitText, "\(warnings)", "\(critical)", "\(normal)", "\(app)",
                                 MemoryTimelineStyle.amount(Int(evicted)))
    }
}

/// The colours, shared by the plot and the legend.
enum MemoryTimelineStyle {
    static let game = UIColor.systemGray     // the game's own memory
    static let mods = UIColor.systemBlue     // the mods' share, and the footprint's line on top of both
    static let limit = UIColor.systemPink    // the usable limit

    /// "412 MiB", "10.5 GiB" (GiB from 10 GiB on).
    static func amount(_ mib: Int) -> String {
        mib < 10 * 1024 ? L.mib.f("\(mib)") : L.gib.f(String(format: "%.1f", Double(mib) / 1024))
    }
    static func event(_ k: MemoryHistory.Kind) -> UIColor {
        switch k {
        case .warning, .iosWarning: return .systemOrange
        case .critical: return .systemRed
        case .normal: return .systemGreen
        }
    }
}

final class MemoryTimelineView: UIView, UIContentView {
    private var current: MemoryTimelineConfiguration
    private let titleLabel = UILabel()
    private let spanLabel = UILabel()
    private let plot = MemoryTimelinePlot()
    private let legend = UIStackView()

    var configuration: UIContentConfiguration {
        get { current }
        set {
            guard let c = newValue as? MemoryTimelineConfiguration, c != current else { return }
            let legendChanged = c.history.hasLimit != current.history.hasLimit
            current = c
            apply(legend: legendChanged)
        }
    }

    init(_ c: MemoryTimelineConfiguration) {
        current = c
        super.init(frame: .zero)
        preservesSuperviewLayoutMargins = true
        directionalLayoutMargins = NSDirectionalEdgeInsets(top: 12, leading: 0, bottom: 12, trailing: 0)
        titleLabel.font = .preferredFont(forTextStyle: .body)
        titleLabel.adjustsFontForContentSizeCategory = true
        titleLabel.textColor = .label
        spanLabel.font = .preferredFont(forTextStyle: .body)
        spanLabel.adjustsFontForContentSizeCategory = true
        spanLabel.textColor = .secondaryLabel
        spanLabel.textAlignment = .right
        spanLabel.setContentCompressionResistancePriority(.required, for: .horizontal)
        titleLabel.setContentHuggingPriority(.defaultLow, for: .horizontal)
        let header = UIStackView(arrangedSubviews: [titleLabel, spanLabel])
        header.axis = .horizontal
        header.spacing = 8
        legend.axis = .vertical
        legend.spacing = 6   // rows fill the width and pack their items left with a spacer (as the bar chart's legend):
                             // left-aligned rows left their heights loose and a third row made the cell unmeasurable
        let stack = UIStackView(arrangedSubviews: [header, plot, legend])
        stack.axis = .vertical
        stack.spacing = 10
        stack.setCustomSpacing(8, after: plot)
        stack.translatesAutoresizingMaskIntoConstraints = false
        addSubview(stack)
        let g = layoutMarginsGuide
        NSLayoutConstraint.activate([
            stack.topAnchor.constraint(equalTo: g.topAnchor),
            stack.bottomAnchor.constraint(equalTo: g.bottomAnchor),
            stack.leadingAnchor.constraint(equalTo: g.leadingAnchor),
            stack.trailingAnchor.constraint(equalTo: g.trailingAnchor),
        ])
        isAccessibilityElement = false
        accessibilityElementsHidden = true   // the cell's row element reads it (accessibilityText)
        apply(legend: true)
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    private func apply(legend rebuild: Bool) {
        titleLabel.text = current.title
        spanLabel.text = current.span
        plot.history = current.history
        guard rebuild else { return }
        for v in legend.arrangedSubviews { v.removeFromSuperview() }
        var series = [Self.item(AreaSwatch(color: MemoryTimelineStyle.game), L.memSeriesGame.s),
                      Self.item(AreaSwatch(color: MemoryTimelineStyle.mods), L.memSeriesMods.s)]
        if current.history.hasLimit { series.append(Self.item(LineSwatch(color: MemoryTimelineStyle.limit), L.memUsableLimit.s)) }
        let spells: [(MemoryHistory.Kind, String)] = [(.warning, L.memEventWarning.s), (.critical, L.memEventCritical.s)]
        let marks = [Self.item(TriangleSwatch(color: MemoryTimelineStyle.event(.iosWarning)), L.memEventAppWarning.s),
                     Self.item(RingSwatch(color: MemoryTimelineStyle.mods), L.memEventEvicted.s)]
        for row in [series, spells.map { Self.item(BandSwatch(color: MemoryTimelineStyle.event($0.0)), $0.1) }, marks] {
            let spacer = UIView()
            spacer.setContentHuggingPriority(.defaultLow, for: .horizontal)
            let r = UIStackView(arrangedSubviews: row + [spacer])
            r.axis = .horizontal
            r.alignment = .center
            r.spacing = 16
            legend.addArrangedSubview(r)
        }
    }

    /// Swatch and name.
    private static func item(_ swatch: UIView, _ title: String) -> UIView {
        let name = UILabel()
        name.text = title
        name.font = .preferredFont(forTextStyle: .footnote)
        name.adjustsFontForContentSizeCategory = true
        name.textColor = .label
        let v = UIStackView(arrangedSubviews: [swatch, name])
        v.axis = .horizontal
        v.alignment = .center
        v.spacing = 6
        return v
    }
}

/// A small filled square in an area's colour (as the plot fills it).
private final class AreaSwatch: UIView {
    init(color: UIColor) {
        super.init(frame: .zero)
        backgroundColor = color.withAlphaComponent(0.55)
        layer.cornerRadius = 2
        layer.borderWidth = 1
        layer.borderColor = color.cgColor
        translatesAutoresizingMaskIntoConstraints = false
        NSLayoutConstraint.activate([widthAnchor.constraint(equalToConstant: 12), heightAnchor.constraint(equalToConstant: 12)])
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    override func traitCollectionDidChange(_ previous: UITraitCollection?) {
        super.traitCollectionDidChange(previous)
        if previous?.userInterfaceStyle != traitCollection.userInterfaceStyle, let c = backgroundColor {
            layer.borderColor = c.withAlphaComponent(1).resolvedColor(with: traitCollection).cgColor
        }
    }
}

/// A small ring: mod textures evicted (the legend's swatch; the plot draws it larger for more).
private final class RingSwatch: UIView {
    private let color: UIColor

    init(color: UIColor) {
        self.color = color
        super.init(frame: .zero)
        isOpaque = false
        backgroundColor = .clear
        translatesAutoresizingMaskIntoConstraints = false
        NSLayoutConstraint.activate([widthAnchor.constraint(equalToConstant: 12), heightAnchor.constraint(equalToConstant: 12)])
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    override func draw(_ rect: CGRect) {
        MemoryTimelinePlot.drawRing(center: CGPoint(x: bounds.midX, y: bounds.midY), radius: 4, color: color)
    }

    override func traitCollectionDidChange(_ previous: UITraitCollection?) {
        super.traitCollectionDidChange(previous)
        if previous?.userInterfaceStyle != traitCollection.userInterfaceStyle { setNeedsDisplay() }
    }
}

/// A short horizontal line in a series' colour.
private final class LineSwatch: UIView {
    init(color: UIColor) {
        super.init(frame: .zero)
        backgroundColor = color
        layer.cornerRadius = 1.25
        translatesAutoresizingMaskIntoConstraints = false
        NSLayoutConstraint.activate([widthAnchor.constraint(equalToConstant: 14), heightAnchor.constraint(equalToConstant: 2.5)])
    }

    required init?(coder: NSCoder) { fatalError("not used") }
}

/// A small shaded block with edges in a pressure level's colour, as the plot draws a spell of that level.
private final class BandSwatch: UIView {
    private let color: UIColor

    init(color: UIColor) {
        self.color = color
        super.init(frame: .zero)
        isOpaque = false
        backgroundColor = .clear
        translatesAutoresizingMaskIntoConstraints = false
        NSLayoutConstraint.activate([widthAnchor.constraint(equalToConstant: 12), heightAnchor.constraint(equalToConstant: 12)])
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    override func draw(_ rect: CGRect) {
        MemoryTimelinePlot.drawSpell(bounds, color: color, traits: traitCollection)
    }

    override func traitCollectionDidChange(_ previous: UITraitCollection?) {
        super.traitCollectionDidChange(previous)
        if previous?.userInterfaceStyle != traitCollection.userInterfaceStyle { setNeedsDisplay() }
    }
}

/// A small orange triangle pointing down: an app memory warning (the legend's swatch and the plot's marker).
private final class TriangleSwatch: UIView {
    private let color: UIColor

    init(color: UIColor) {
        self.color = color
        super.init(frame: .zero)
        isOpaque = false
        backgroundColor = .clear
        translatesAutoresizingMaskIntoConstraints = false
        NSLayoutConstraint.activate([widthAnchor.constraint(equalToConstant: 9), heightAnchor.constraint(equalToConstant: 7)])
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    static func path(in r: CGRect) -> UIBezierPath {
        let p = UIBezierPath()
        p.move(to: CGPoint(x: r.minX, y: r.minY))
        p.addLine(to: CGPoint(x: r.maxX, y: r.minY))
        p.addLine(to: CGPoint(x: r.midX, y: r.maxY))
        p.close()
        return p
    }

    override func draw(_ rect: CGRect) {
        color.setFill()
        Self.path(in: bounds).fill()
    }

    override func traitCollectionDidChange(_ previous: UITraitCollection?) {
        super.traitCollectionDidChange(previous)
        if previous?.userInterfaceStyle != traitCollection.userInterfaceStyle { setNeedsDisplay() }
    }
}

/// The plot: gridlines with their amounts on the left, the spells of the phone's pressure level as shaded bands
/// behind everything, the game's and the mods' memory stacked (the footprint along the top), the usable limit (a
/// line), rings where mod textures were evicted, the app's own memory warnings as triangles on the top edge, the
/// window's start time and "Now" under it.
final class MemoryTimelinePlot: UIView {
    static let plotHeight: CGFloat = 120
    private static let axisHeight: CGFloat = 16

    var history = MemoryHistory() {
        didSet { if history != oldValue { setNeedsDisplay() } }
    }

    private let timeFormat: DateFormatter = {
        let f = DateFormatter()
        f.locale = L10n.locale
        f.dateStyle = .none
        f.timeStyle = .short
        return f
    }()

    override init(frame: CGRect) {
        super.init(frame: frame)
        isOpaque = false
        backgroundColor = .clear
        contentMode = .redraw
        isAccessibilityElement = false
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    override var intrinsicContentSize: CGSize {
        CGSize(width: UIView.noIntrinsicMetric, height: Self.plotHeight + Self.axisHeight)
    }

    override func traitCollectionDidChange(_ previous: UITraitCollection?) {
        super.traitCollectionDidChange(previous)
        if previous?.userInterfaceStyle != traitCollection.userInterfaceStyle { setNeedsDisplay() }
    }

    override func draw(_ rect: CGRect) {
        let small = UIFont.preferredFont(forTextStyle: .caption2)
        let axisAttrs: [NSAttributedString.Key: Any] = [.font: small, .foregroundColor: UIColor.secondaryLabel]
        let h = history
        let w = h.window
        let shown = h.samples.filter { w.contains($0.t) }
        guard shown.count >= 2, bounds.width > 80 else {
            let text = NSAttributedString(string: L.memTimelineEmpty.s, attributes: axisAttrs)
            let size = text.size()
            text.draw(at: CGPoint(x: (bounds.width - size.width) / 2, y: (Self.plotHeight - size.height) / 2))
            return
        }

        // the scale: the next whole GiB above the highest value (so the middle line is a round half), at least 1 GiB
        let top = shown.map { max($0.footprint, h.usable($0) ?? 0) }.max() ?? 1024
        let yMax = max(1024, (Double(top) * 1.04 / 1024).rounded(.up) * 1024)
        let gridLabels = [yMax, yMax / 2].map { NSAttributedString(string: Self.amount($0), attributes: axisAttrs) }
        let gutter = (gridLabels.map { $0.size().width }.max() ?? 30) + 6
        let area = CGRect(x: gutter, y: 4, width: bounds.width - gutter, height: Self.plotHeight - 4)
        let span = max(1, w.upperBound - w.lowerBound)
        func x(_ t: Double) -> CGFloat { area.minX + CGFloat((t - w.lowerBound) / span) * area.width }
        func y(_ v: Float) -> CGFloat { area.maxY - CGFloat(Double(v) / yMax) * area.height }

        // gridlines and their amounts
        let hair = 1 / max(1, traitCollection.displayScale)
        for (i, v) in [yMax, yMax / 2, 0].enumerated() {
            let gy = y(Float(v))
            let line = UIBezierPath()
            line.move(to: CGPoint(x: area.minX, y: gy))
            line.addLine(to: CGPoint(x: area.maxX, y: gy))
            line.lineWidth = hair
            UIColor.separator.setStroke()
            line.stroke()
            if i < 2 {
                let l = gridLabels[i]
                let s = l.size()
                l.draw(at: CGPoint(x: gutter - 6 - s.width, y: gy - s.height / 2))
            }
        }

        // the runs of samples without a gap
        var runs: [[MemoryHistory.Sample]] = []
        for s in shown {
            if let prev = runs.last?.last, s.t - prev.t <= MemoryHistory.gap { runs[runs.count - 1].append(s) } else { runs.append([s]) }
        }

        // the phone's pressure level, behind the lines: a band for each spell of WARN or CRITICAL, drawn only where
        // there are samples (in the background nothing is known, and the lines break there too)
        for spell in h.pressureSpells(in: w) {
            for run in runs {
                guard let first = run.first?.t, let last = run.last?.t else { continue }
                let from = max(spell.from, first), to = min(spell.to, last)
                guard to > from else { continue }
                let band = CGRect(x: x(from), y: area.minY, width: max(1, x(to) - x(from)), height: area.height)
                Self.drawSpell(band, color: MemoryTimelineStyle.event(spell.kind), traits: traitCollection,
                               leftEdge: from == spell.from, rightEdge: to == spell.to && to < w.upperBound)
            }
        }

        // the footprint as two stacked areas: the game's own memory from the baseline, the mods' share on top of it;
        // the line along the top is the footprint
        let dark = traitCollection.userInterfaceStyle == .dark
        for run in runs {
            let gameTop = run.map { CGPoint(x: x($0.t), y: y(max(0, $0.footprint - $0.mods))) }
            let fpTop = run.map { CGPoint(x: x($0.t), y: y($0.footprint)) }
            guard let g0 = gameTop.first, let g1 = gameTop.last else { continue }
            if run.count >= 2 {
                let game = UIBezierPath()
                game.move(to: CGPoint(x: g0.x, y: area.maxY))
                for p in gameTop { game.addLine(to: p) }
                game.addLine(to: CGPoint(x: g1.x, y: area.maxY))
                game.close()
                MemoryTimelineStyle.game.withAlphaComponent(dark ? 0.38 : 0.30).setFill()
                game.fill()
                let mods = UIBezierPath()
                mods.move(to: fpTop[0])
                for p in fpTop.dropFirst() { mods.addLine(to: p) }
                for p in gameTop.reversed() { mods.addLine(to: p) }
                mods.close()
                MemoryTimelineStyle.mods.withAlphaComponent(dark ? 0.45 : 0.38).setFill()
                mods.fill()
            }
            let edge = UIBezierPath()
            for (i, p) in gameTop.enumerated() { if i == 0 { edge.move(to: p) } else { edge.addLine(to: p) } }
            edge.lineWidth = 1
            edge.lineJoinStyle = .round
            MemoryTimelineStyle.game.setStroke()
            edge.stroke()
            let line = UIBezierPath()
            for (i, p) in fpTop.enumerated() { if i == 0 { line.move(to: p) } else { line.addLine(to: p) } }
            line.lineWidth = 1.75
            line.lineJoinStyle = .round
            line.lineCapStyle = .round
            MemoryTimelineStyle.mods.setStroke()
            line.stroke()
        }

        // the usable limit: the memory limit minus the game's margin (a cut shows as a step: the core samples both sides)
        for run in runs {
            let line = UIBezierPath()
            var open = false
            for s in run {
                guard let u = h.usable(s) else { open = false; continue }
                let pt = CGPoint(x: x(s.t), y: y(u))
                if open { line.addLine(to: pt) } else { line.move(to: pt); open = true }
            }
            line.lineWidth = 1.5
            line.lineJoinStyle = .round
            MemoryTimelineStyle.limit.setStroke()
            line.stroke()
        }

        // evictions: a ring on the footprint where mod textures went (per 5 s sample), larger for more; rings closer
        // than 8 pt are one
        var rings: [(x: CGFloat, y: CGFloat, mb: Float)] = []
        for s in shown where s.evicted >= 1 {
            let px = x(s.t)
            if let last = rings.last, px - last.x < 8 { rings[rings.count - 1].mb += s.evicted; continue }
            rings.append((px, y(s.footprint), s.evicted))
        }
        for r in rings {
            Self.drawRing(center: CGPoint(x: r.x, y: r.y), radius: 3 + CGFloat(min(3.5, Double(r.mb) / 100)), color: MemoryTimelineStyle.mods)
        }

        // the memory warnings iOS sent the app itself: a small triangle on the top edge, pointing down
        for e in h.events where w.contains(e.t) && e.kind == .iosWarning {
            MemoryTimelineStyle.event(e.kind).setFill()
            TriangleSwatch.path(in: CGRect(x: x(e.t) - 4.5, y: area.minY - 2, width: 9, height: 7)).fill()
        }

        // now: a dot on the footprint
        if let last = shown.last {
            let c = CGPoint(x: x(last.t), y: y(last.footprint))
            MemoryTimelineStyle.mods.setFill()
            UIBezierPath(arcCenter: c, radius: 3, startAngle: 0, endAngle: .pi * 2, clockwise: true).fill()
        }

        // the window's start time and "Now"
        let startDate = Date(timeIntervalSinceNow: -(h.now - w.lowerBound))
        let start = NSAttributedString(string: timeFormat.string(from: startDate), attributes: axisAttrs)
        let now = NSAttributedString(string: L.memTimelineNow.s, attributes: axisAttrs)
        let ay = Self.plotHeight + 2
        start.draw(at: CGPoint(x: area.minX, y: ay))
        now.draw(at: CGPoint(x: area.maxX - now.size().width, y: ay))
    }

    /// A ring around `center`: mod textures evicted (and the legend's swatch). Filled with the cell's background so it
    /// reads over the areas.
    static func drawRing(center c: CGPoint, radius r: CGFloat, color: UIColor) {
        let p = UIBezierPath(arcCenter: c, radius: r, startAngle: 0, endAngle: .pi * 2, clockwise: true)
        UIColor.secondarySystemGroupedBackground.setFill()
        p.fill()
        p.lineWidth = 1.5
        color.setStroke()
        p.stroke()
    }

    /// A spell of a pressure level (and the legend's swatch): a light fill, and a hairline at each edge that is a change
    /// of the level (none where the band only stops at a gap or at now).
    static func drawSpell(_ r: CGRect, color: UIColor, traits: UITraitCollection, leftEdge: Bool = true, rightEdge: Bool = true) {
        let c = color.resolvedColor(with: traits)
        let dark = traits.userInterfaceStyle == .dark
        c.withAlphaComponent(dark ? 0.22 : 0.16).setFill()
        UIRectFill(r)
        let w: CGFloat = 1
        c.withAlphaComponent(dark ? 0.7 : 0.6).setFill()
        if leftEdge { UIRectFill(CGRect(x: r.minX, y: r.minY, width: w, height: r.height)) }
        if rightEdge { UIRectFill(CGRect(x: r.maxX - w, y: r.minY, width: w, height: r.height)) }
    }

    /// "4.0 GiB", "512 MiB".
    private static func amount(_ mib: Double) -> String {
        mib >= 1024 ? L.gib.f(String(format: "%.1f", mib / 1024)) : L.mib.f("\(Int(mib))")
    }
}
