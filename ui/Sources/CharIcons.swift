// CharIcons.swift — the costume art of the manager, fetched from the game at runtime by the core (core API 9:
// bd2ml_icon_cached / bd2ml_icon_request / bd2ml_icon_set_callback, keyed by the asset's file name). Nothing is
// embedded in the dylib.
//
// WHAT
// Two kinds of art, each keyed by its own file name. The Characters and Mods tabs show a costume's upper-body
// portrait, the art of the game's inventory cards (Costume.portrait, "illust_inven_char000708_170.png", 256x256 on a
// transparent background), or the placeholder card. The character button beside the floating button
// (OverlayWindow.swift) shows the round head icon (Costume.icon, "icon_char000708_173.png", 128x128 with transparent
// corners). The tabs never show the head icon. Both kinds share the requests in flight, the failures, the deliveries
// and the core's callback (their file names never collide). Each has its own memory cache: the cards, and a few
// rendered head icons. The core writes <Documents>/cache/icons/<file name>, so a new revision of the art is a new file.
//
// HOW
// A lookup (`image`, used while the page builds its rows, and `head`) only asks the memory cache (NSCache of the
// rendered images) and the core's disk cache (bd2ml_icon_cached: a stat, no game call). A row that is about to be
// displayed asks for its art (`request`, FormViewController.willDisplayRow), the character button for its icon when it
// is about to show (`requestHead`): 1 = already on disk -> decoded at once; 0 = queued -> the core loads the texture on
// the Unity main thread, writes the PNG and calls back on the main thread with the same key, after which `.icons` is
// posted and the page gives the rows of the delivered keys their card (visible cells are re-configured in place, no
// full reload), the character button its icon; -1 (no engine: preview host, not ready, queue full) -> placeholder,
// asked again when the row or the button shows again. A NULL callback (no such texture, load failed) marks the key
// failed for the session: the costume keeps the placeholder and is not asked for again.
//
// LOOK
// `card` draws the art aspect-filled (top-aligned, so the head stays in) into a rounded square with a soft grey fill
// and a hairline edge: the portraits are transparent, the fill gives the tile its card shape in light and dark mode
// (translucent grey over whatever is behind). The placeholder is the same card with a person silhouette. `headImage`
// draws the head icon aspect-filled into a circle the size of the floating button, clipped round, on nothing (the
// button's blur shows through the corners). Main thread.
import UIKit
import CBD2ML

private let iconCallback: @convention(c) (UnsafePointer<CChar>?, UnsafePointer<CChar>?, UnsafeMutableRawPointer?) -> Void = { key, path, _ in
    guard let key = key else { return }
    let name = String(cString: key)
    let file = path.map { String(cString: $0) }
    let deliver = { MainActor.assumeIsolated { CharIcons.shared.delivered(name, path: file) } }
    if Thread.isMainThread { deliver() } else { DispatchQueue.main.async(execute: deliver) }
}

@MainActor
final class CharIcons {
    static let shared = CharIcons()

    /// Side of a card (points): the Characters tab's rows.
    nonisolated static let cardSide: CGFloat = 52

    /// Rendered cards by asset file name.
    private let cache = NSCache<NSString, UIImage>()
    /// Rendered head icons by asset file name (the character button shows one at a time).
    private let heads = NSCache<NSString, UIImage>()
    /// Keys asked for as head icons: their delivery is rendered round, into `heads`.
    private var headKeys = Set<String>()
    /// Requested, waiting for the core's callback.
    private var pending = Set<String>()
    /// No such texture this session (the game had none, or loading it failed).
    private var failed = Set<String>()
    /// PNGs the core delivered that could not be decoded (the log's count).
    private var unreadable = 0
    /// Every key delivered this session, in order. Each page keeps its own position in it (`arrived(since:)`), so the
    /// Characters and Mods tabs each touch only the rows of new arrivals, and the character button only its icon.
    private var deliveries: [String] = []
    private var callbackInstalled = false

    private init() {
        cache.countLimit = 400
        cache.totalCostLimit = 24 << 20   // cards are ~40–100 KB each (52 pt at 2x / 3x)
        heads.countLimit = 8              // ~35–80 KB each (46 pt at 2x / 3x)
    }

    /// The asset a costume shows: its portrait's file name (nil = the placeholder).
    static func key(_ c: Costume) -> String? { c.portrait }

    /// The card if its art is in memory or in the core's disk cache; never asks the game.
    func image(for c: Costume) -> UIImage? { lookup(Self.key(c), head: false) }

    /// A row with this costume is about to be shown: ask the game for its art unless it is known or on its way.
    /// Returns true when the card became available right away (the caller may refresh the row).
    @discardableResult func request(_ c: Costume) -> Bool { ask(Self.key(c), head: false) }

    /// The costume's head icon, rendered round (`headImage`), if it is in memory or in the core's disk cache; never
    /// asks the game. nil = the character button keeps its silhouette.
    func head(for c: Costume) -> UIImage? { lookup(c.icon, head: true) }

    /// The character button is about to show this costume: ask the game for its head icon unless it is known or on its
    /// way. Returns true when the icon became available right away.
    @discardableResult func requestHead(_ c: Costume) -> Bool { ask(c.icon, head: true) }

    private func lookup(_ key: String?, head: Bool) -> UIImage? {
        guard let key = key else { return nil }
        if let img = (head ? heads : cache).object(forKey: key as NSString) { return img }
        guard !failed.contains(key), let path = cachedPath(key) else { return nil }
        return load(key, path: path, head: head)
    }

    private func ask(_ key: String?, head: Bool) -> Bool {
        guard let key = key, (head ? heads : cache).object(forKey: key as NSString) == nil, !pending.contains(key),
              !failed.contains(key) else { return false }
        installCallback()
        if head { headKeys.insert(key) }
        switch key.withCString({ bd2ml_icon_request($0) }) {
        case 1:
            guard cachedPath(key).flatMap({ load(key, path: $0, head: head) }) != nil else { return false }
            deliveries.append(key)
            return true
        case 0:
            pending.insert(key)
            return false
        default:
            return false   // no engine (preview host), not ready or queue full: placeholder, asked again next time
        }
    }

    // ---- core callback ----

    fileprivate func delivered(_ key: String, path: String?) {
        pending.remove(key)
        guard let p = path, load(key, path: p, head: headKeys.contains(key)) != nil else {
            failed.insert(key)   // placeholder for the rest of the session
            // no PNG: the core logged it ("icons: <key>: no texture", the first 8, and its running count); a PNG the
            // manager cannot read is the manager's own finding: the first 8 by name, then a count at 16, 32, 64 …
            if path != nil {
                unreadable += 1
                if unreadable <= 8 { Core.log(.chars, "icons: \(key): the PNG the loader wrote could not be read", level: .warning) }
                else if unreadable & (unreadable - 1) == 0 { Core.log(.chars, "icons: \(unreadable) PNG(s) could not be read so far", level: .warning) }
            }
            return
        }
        deliveries.append(key)
        ModStore.shared.iconsChanged()
    }

    /// File names delivered since `cursor` (the caller's position, moved to the end): portraits and head icons.
    func arrived(since cursor: inout Int) -> Set<String> {
        defer { cursor = deliveries.count }
        return cursor < deliveries.count ? Set(deliveries[cursor...]) : []
    }

    private func installCallback() {
        guard !callbackInstalled else { return }
        callbackInstalled = true
        bd2ml_icon_set_callback(iconCallback, nil)
    }

    private func cachedPath(_ key: String) -> String? {
        var buf = [CChar](repeating: 0, count: 1024)
        let n = buf.count
        let ok = key.withCString { bd2ml_icon_cached($0, &buf, n) }
        return ok ? String(cString: buf) : nil
    }

    private func load(_ key: String, path: String, head: Bool) -> UIImage? {
        guard let art = UIImage(contentsOfFile: path) else { return nil }
        let img = head ? Self.headImage(art) : Self.card(art)
        let px = img.size.width * img.scale
        (head ? heads : cache).setObject(img, forKey: key as NSString, cost: Int(px * px * 4))
        return img
    }

    // ---- look ----

    /// The placeholder card (same shape and size as a loaded one).
    static let placeholder: UIImage = card(nil)

    /// `art` aspect-filled (top-aligned) in a rounded square with a soft fill and a hairline edge; nil = the
    /// placeholder silhouette.
    static func card(_ art: UIImage?, side: CGFloat = cardSide) -> UIImage {
        let fmt = UIGraphicsImageRendererFormat.preferred()
        fmt.opaque = false
        let rect = CGRect(x: 0, y: 0, width: side, height: side)
        let shape = UIBezierPath(roundedRect: rect.insetBy(dx: 0.25, dy: 0.25), cornerRadius: (side * 0.2).rounded())
        return UIGraphicsImageRenderer(size: rect.size, format: fmt).image { ctx in
            ctx.cgContext.saveGState()
            shape.addClip()
            UIColor(white: 0.5, alpha: 0.16).setFill()
            UIRectFill(rect)
            if let art = art, art.size.width > 0, art.size.height > 0 {
                let s = max(side / art.size.width, side / art.size.height)
                let w = art.size.width * s, h = art.size.height * s
                art.draw(in: CGRect(x: (side - w) / 2, y: 0, width: w, height: h))
            } else if let person = UIImage(systemName: "person.fill",
                                           withConfiguration: UIImage.SymbolConfiguration(pointSize: side * 0.46, weight: .regular))?
                        .withTintColor(UIColor(white: 0.5, alpha: 0.55), renderingMode: .alwaysOriginal) {
                person.draw(at: CGPoint(x: (side - person.size.width) / 2, y: side - person.size.height * 0.9))
            }
            ctx.cgContext.restoreGState()
            UIColor(white: 0.5, alpha: 0.3).setStroke()
            shape.lineWidth = 0.5
            shape.stroke()
        }
    }

    /// The head icon `art` aspect-filled (centred) into a circle of `side`, clipped round, transparent around it.
    static func headImage(_ art: UIImage, side: CGFloat = OverlayRoundButton.side) -> UIImage {
        let fmt = UIGraphicsImageRendererFormat.preferred()
        fmt.opaque = false
        let rect = CGRect(x: 0, y: 0, width: side, height: side)
        return UIGraphicsImageRenderer(size: rect.size, format: fmt).image { _ in
            UIBezierPath(ovalIn: rect).addClip()
            guard art.size.width > 0, art.size.height > 0 else { return }
            let s = max(side / art.size.width, side / art.size.height)
            let w = art.size.width * s, h = art.size.height * s
            art.draw(in: CGRect(x: (side - w) / 2, y: (side - h) / 2, width: w, height: h))
        }
    }
}
