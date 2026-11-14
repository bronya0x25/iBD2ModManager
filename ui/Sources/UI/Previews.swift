// Previews.swift — mod preview images: finding them (预览.png, 预览2.jpg, 预览 (1).png, preview*.jpg …), small
// thumbnails for list rows (ImageIO downsampling off the main thread, NSCache, cancellation of rows that scrolled
// away), the full-size zoomable image page (opened from a row's thumbnail or from the detail page's file list) and the
// folder file list used by the mod detail page.
import UIKit
import ImageIO

enum PreviewFinder {
    static let imageExtensions: Set<String> = ["png", "jpg", "jpeg"]

    static func isImage(_ name: String) -> Bool {
        imageExtensions.contains((name as NSString).pathExtension.lowercased())
    }

    /// Preview files of a mod folder: an image whose name starts with 预览 or "preview" (any case).
    static func isPreview(_ name: String) -> Bool {
        guard isImage(name), !name.hasPrefix(".") else { return false }
        let stem = (name as NSString).deletingPathExtension
        return stem.hasPrefix("预览") || stem.lowercased().hasPrefix("preview")
    }

    /// [any thread] Sorted naturally (预览, 预览1, 预览2 …).
    static func previews(in folder: String) -> [String] {
        guard let names = try? FileManager.default.contentsOfDirectory(atPath: folder) else { return [] }
        return names.filter(isPreview)
            .sorted { $0.localizedStandardCompare($1) == .orderedAscending }
            .map { (folder as NSString).appendingPathComponent($0) }
    }

    /// [any thread] Decodes a downsampled image (longest side <= maxPixels) without loading the full bitmap.
    static func downsample(_ path: String, maxPixels: CGFloat) -> CGImage? {
        let url = URL(fileURLWithPath: path) as CFURL
        guard let src = CGImageSourceCreateWithURL(url, [kCGImageSourceShouldCache: false] as CFDictionary) else { return nil }
        let opts: [CFString: Any] = [
            kCGImageSourceCreateThumbnailFromImageAlways: true,
            kCGImageSourceCreateThumbnailWithTransform: true,
            kCGImageSourceShouldCacheImmediately: true,
            kCGImageSourceThumbnailMaxPixelSize: max(1, Int(maxPixels)),
        ]
        return CGImageSourceCreateThumbnailAtIndex(src, 0, opts as CFDictionary)
    }

    /// [any thread] One or two portrait tiles side by side, corners and hairline border baked in.
    static func composite(_ images: [CGImage], height h: CGFloat, scale: CGFloat) -> UIImage? {
        guard !images.isEmpty else { return nil }
        let n = min(images.count, 2)
        let gap = max(2, (h / 12).rounded())
        let tileW = n == 1 ? (h * 0.84).rounded() : (h * 0.625).rounded()
        let size = CGSize(width: CGFloat(n) * tileW + CGFloat(n - 1) * gap, height: h)
        let fmt = UIGraphicsImageRendererFormat()
        fmt.scale = scale
        fmt.opaque = false
        let radius = max(4, h / 8)
        return UIGraphicsImageRenderer(size: size, format: fmt).image { ctx in
            for i in 0..<n {
                let cg = images[i]
                let rect = CGRect(x: CGFloat(i) * (tileW + gap), y: 0, width: tileW, height: h)
                let path = UIBezierPath(roundedRect: rect, cornerRadius: radius)
                ctx.cgContext.saveGState()
                path.addClip()
                UIColor.secondarySystemFill.setFill()
                path.fill()
                // aspect fill, anchored at the top (previews are mostly portrait character art)
                let iw = CGFloat(cg.width), ih = CGFloat(cg.height)
                let s = max(rect.width / iw, rect.height / ih)
                let dw = iw * s, dh = ih * s
                let draw = CGRect(x: rect.midX - dw / 2, y: rect.minY + min(0, (rect.height - dh) * 0.15), width: dw, height: dh)
                UIImage(cgImage: cg).draw(in: draw)
                ctx.cgContext.restoreGState()
                UIColor.black.withAlphaComponent(0.12).setStroke()
                let border = UIBezierPath(roundedRect: rect.insetBy(dx: 0.25, dy: 0.25), cornerRadius: radius)
                border.lineWidth = 0.5
                border.stroke()
            }
        }
    }
}

/// Thumbnails for rows. Main-thread bookkeeping; decoding runs on a small OperationQueue.
@MainActor
final class ThumbnailLoader {
    static let shared = ThumbnailLoader()

    enum Cached { case image(UIImage), none, unknown }

    private final class Waiter {
        weak var owner: AnyObject?
        let done: @MainActor (UIImage?) -> Void
        init(owner: AnyObject, done: @escaping @MainActor (UIImage?) -> Void) { self.owner = owner; self.done = done }
    }

    private let cache = NSCache<NSString, UIImage>()
    /// Keys of folders that have no preview image.
    private var empty = Set<String>()
    private var waiting: [String: [Waiter]] = [:]
    private var ops: [String: Operation] = [:]
    private let queue: OperationQueue = {
        let q = OperationQueue()
        q.name = "bd2ml.thumbnails"
        q.maxConcurrentOperationCount = 3
        q.qualityOfService = .userInitiated
        return q
    }()

    private init() {
        cache.countLimit = 800
        cache.totalCostLimit = 48 * 1024 * 1024
    }

    nonisolated static func key(_ t: ThumbSpec, scale: CGFloat) -> String {
        "\(t.folder)#\(Int(t.height))@\(Int(scale))"
    }

    func cached(_ key: String) -> Cached {
        if let i = cache.object(forKey: key as NSString) { return .image(i) }
        if empty.contains(key) { return .none }
        return .unknown
    }

    func load(_ t: ThumbSpec, scale: CGFloat, owner: AnyObject, done: @escaping @MainActor (UIImage?) -> Void) {
        let key = ThumbnailLoader.key(t, scale: scale)
        waiting[key, default: []].append(Waiter(owner: owner, done: done))
        if let op = ops[key] {
            op.queuePriority = .high   // most recently requested first
            return
        }
        let folder = t.folder, h = t.height
        let op = BlockOperation()
        op.addExecutionBlock { [weak op] in
            if op?.isCancelled ?? true { return }
            let files = PreviewFinder.previews(in: folder).prefix(2)
            var imgs: [CGImage] = []
            for f in files {
                if op?.isCancelled ?? true { return }
                if let cg = PreviewFinder.downsample(f, maxPixels: h * scale * 1.5) { imgs.append(cg) }
            }
            let img = PreviewFinder.composite(imgs, height: h, scale: scale)
            let cancelled = op?.isCancelled ?? true
            DispatchQueue.main.async {
                MainActor.assumeIsolated {
                    ThumbnailLoader.shared.finish(key: key, image: img, cancelled: cancelled)
                }
            }
        }
        op.queuePriority = .high
        // older pending requests drop in priority, so the rows on screen now load first
        for o in ops.values where !o.isExecuting { o.queuePriority = .low }
        ops[key] = op
        queue.addOperation(op)
    }

    private func finish(key: String, image: UIImage?, cancelled: Bool) {
        ops[key] = nil
        let ws = waiting.removeValue(forKey: key) ?? []
        if cancelled { return }
        if let i = image {
            cache.setObject(i, forKey: key as NSString, cost: Int(i.size.width * i.size.height * i.scale * i.scale * 4))
        } else {
            empty.insert(key)
        }
        for w in ws where w.owner != nil { w.done(image) }
    }

    /// The row went away (reused for another item): forget its callback; drop the work if nobody else waits.
    func cancel(key: String, owner: AnyObject) {
        guard var ws = waiting[key] else { return }
        ws.removeAll { $0.owner == nil || $0.owner === owner }
        if ws.isEmpty {
            waiting[key] = nil
            if let op = ops[key], !op.isExecuting {
                op.cancel()
                ops[key] = nil
            }
        } else {
            waiting[key] = ws
        }
    }

    /// After a rescan/import: folders may have gained or lost previews.
    func invalidate() {
        cache.removeAllObjects()
        empty.removeAll()
    }
}

// MARK: - Full-size image page

final class ImageViewerController: UIViewController, UIScrollViewDelegate {
    private let path: String
    private let scroll = UIScrollView()
    private let imageView = UIImageView()
    private let spinner = UIActivityIndicatorView(style: .large)
    private let info = UILabel()

    init(path: String) {
        self.path = path
        super.init(nibName: nil, bundle: nil)
        title = (path as NSString).lastPathComponent
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    /// The viewer for preview image `index` of a mod folder (clamped to the last one; the row thumbnails show the
    /// first two), or nil when the folder has none.
    static func preview(in folder: String, index: Int) -> ImageViewerController? {
        let files = PreviewFinder.previews(in: folder)
        guard !files.isEmpty else { return nil }
        return ImageViewerController(path: files[min(max(0, index), files.count - 1)])
    }

    override func viewDidLoad() {
        super.viewDidLoad()
        view.backgroundColor = .systemBackground
        scroll.delegate = self
        scroll.minimumZoomScale = 1
        scroll.maximumZoomScale = 1
        scroll.showsHorizontalScrollIndicator = true
        scroll.contentInsetAdjustmentBehavior = .never
        scroll.backgroundColor = .secondarySystemBackground
        view.addSubview(scroll)
        imageView.contentMode = .scaleToFill
        imageView.isAccessibilityElement = true
        imageView.accessibilityLabel = title
        imageView.accessibilityTraits = .image
        scroll.addSubview(imageView)
        spinner.startAnimating()
        view.addSubview(spinner)
        info.font = .preferredFont(forTextStyle: .footnote)
        info.textColor = .secondaryLabel
        info.textAlignment = .center
        view.addSubview(info)
        let dbl = UITapGestureRecognizer(target: self, action: #selector(doubleTap(_:)))
        dbl.numberOfTapsRequired = 2
        scroll.addGestureRecognizer(dbl)
        navigationItem.rightBarButtonItem = {
            let b = UIBarButtonItem(image: UIImage(systemName: "arrow.up.left.and.arrow.down.right"), style: .plain,
                                    target: self, action: #selector(fit))
            b.accessibilityLabel = L.fitToWindow.s
            return b
        }()

        let p = path
        DispatchQueue.global(qos: .userInitiated).async {
            let img = UIImage(contentsOfFile: p)
            let ready = img?.preparingForDisplay() ?? img
            let size = (try? FileManager.default.attributesOfItem(atPath: p)[.size] as? NSNumber)?.int64Value ?? 0
            DispatchQueue.main.async {
                MainActor.assumeIsolated { self.show(ready, bytes: size) }
            }
        }
    }

    private func show(_ img: UIImage?, bytes: Int64) {
        spinner.stopAnimating()
        spinner.isHidden = true
        guard let img = img else {
            info.text = L.imageUndecodable.s
            view.setNeedsLayout()
            return
        }
        imageView.image = img
        let px = CGSize(width: img.size.width * img.scale, height: img.size.height * img.scale)
        info.text = "\(Int(px.width)) × \(Int(px.height)) px · \(ByteCountFormatter.string(fromByteCount: bytes, countStyle: .file))"
        imageView.frame = CGRect(origin: .zero, size: img.size)
        scroll.contentSize = img.size
        view.setNeedsLayout()
        view.layoutIfNeeded()
        fit()
    }

    override func viewDidLayoutSubviews() {
        super.viewDidLayoutSubviews()
        let safe = view.bounds.inset(by: view.safeAreaInsets)
        let infoH: CGFloat = 28
        scroll.frame = CGRect(x: safe.minX, y: safe.minY, width: safe.width, height: safe.height - infoH)
        info.frame = CGRect(x: safe.minX, y: safe.maxY - infoH, width: safe.width, height: infoH)
        spinner.center = CGPoint(x: scroll.frame.midX, y: scroll.frame.midY)
        updateZoomLimits()
        centerImage()
    }

    private func fitScale() -> CGFloat {
        guard let img = imageView.image, img.size.width > 0, img.size.height > 0, scroll.bounds.width > 0 else { return 1 }
        return min(scroll.bounds.width / img.size.width, scroll.bounds.height / img.size.height, 1)
    }

    private func updateZoomLimits() {
        let f = fitScale()
        scroll.minimumZoomScale = f
        scroll.maximumZoomScale = max(f * 6, 2)
        if scroll.zoomScale < f { scroll.zoomScale = f }
    }

    @objc private func fit() {
        updateZoomLimits()
        scroll.setZoomScale(scroll.minimumZoomScale, animated: false)
        centerImage()
    }

    @objc private func doubleTap(_ g: UITapGestureRecognizer) {
        if scroll.zoomScale > scroll.minimumZoomScale * 1.01 {
            scroll.setZoomScale(scroll.minimumZoomScale, animated: true)
        } else {
            let target = min(scroll.maximumZoomScale, max(1, scroll.minimumZoomScale * 2.5))
            let p = g.location(in: imageView)
            let w = scroll.bounds.width / target, h = scroll.bounds.height / target
            scroll.zoom(to: CGRect(x: p.x - w / 2, y: p.y - h / 2, width: w, height: h), animated: true)
        }
    }

    private func centerImage() {
        let b = scroll.bounds.size
        let c = imageView.frame.size
        scroll.contentInset = UIEdgeInsets(top: max(0, (b.height - c.height) / 2), left: max(0, (b.width - c.width) / 2),
                                           bottom: 0, right: 0)
    }

    func viewForZooming(in scrollView: UIScrollView) -> UIView? { imageView }
    func scrollViewDidZoom(_ scrollView: UIScrollView) { centerImage() }
}

// MARK: - Files of a folder

@MainActor
enum FileRows {
    static func symbol(for name: String, isDir: Bool) -> String {
        if isDir { return "folder" }
        switch (name as NSString).pathExtension.lowercased() {
        case "png", "jpg", "jpeg": return "photo"
        case "atlas": return "square.grid.3x3"
        case "skel", "json": return "figure.stand"
        case "modfile": return "doc.badge.gearshape"
        case "txt": return "doc.text"
        default: return "doc"
        }
    }

    /// One row per entry: images open the zoomable viewer, folders open their own list.
    static func rows(folder: String, idPrefix: String, push: @escaping @MainActor (UIViewController) -> Void) -> [FormRow] {
        let fm = FileManager.default
        return ModInspector.files(in: folder).map { f in
            let full = (folder as NSString).appendingPathComponent(f.name)
            var isDir: ObjCBool = false
            fm.fileExists(atPath: full, isDirectory: &isDir)
            var r = FormRow(id: idPrefix + f.name, title: f.name, style: .value)
            r.symbol = symbol(for: f.name, isDir: isDir.boolValue)
            r.symbolColor = PreviewFinder.isPreview(f.name) ? Palette.info : .secondaryLabel
            if isDir.boolValue {
                let n = (try? fm.contentsOfDirectory(atPath: full).filter { !$0.hasPrefix(".") }.count) ?? 0
                r.value = L.itemCount.n(n)
                r.accessory = .disclosure
                r.action = { push(FileListViewController(folder: full)) }
            } else {
                r.value = ByteCountFormatter.string(fromByteCount: f.size, countStyle: .file)
                if PreviewFinder.isImage(f.name) {
                    r.accessory = .disclosure
                    r.action = { push(ImageViewerController(path: full)) }
                    r.accessibilityLabel = L.openImageAX.f(f.name, r.value ?? "")
                }
            }
            return r
        }
    }
}

final class FileListViewController: FormViewController {
    private let folder: String

    init(folder: String) {
        self.folder = folder
        super.init(style: .insetGrouped)
        title = (folder as NSString).lastPathComponent
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    override func viewDidLoad() {
        super.viewDidLoad()
        let rows = FileRows.rows(folder: folder, idPrefix: "f:") { [weak self] vc in
            self?.navigationController?.pushViewController(vc, animated: true)
        }
        setSections([FormSection(id: "files", header: L.itemCount.n(rows.count), rows: rows)])
        if rows.isEmpty { setEmptyState(EmptyState(symbol: "folder", title: L.emptyFolder.s, message: folder)) }
    }
}
