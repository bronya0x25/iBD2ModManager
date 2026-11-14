// LivePreviewView.swift — draws a LivePreviewSession (LivePreview.swift): the game's render texture in an MTKView
// (zero-copy: the core hands over the id<MTLTexture> Unity renders the mod's character into; one textured quad,
// aspect-fit, composited over the page's background because the texture is premultiplied over alpha 0, Unity's
// bottom-up rows turned upright), or, when that texture cannot be used (LivePreview.forceReadback, not Metal, another
// device, the shader did not build), the frames the core reads back (a CGImage as a layer's contents, ~20 a second).
// Unity's render thread writes the texture while the panel reads it: an occasional torn frame is accepted. While the
// preview is not live a placeholder says why (rendering, waiting for the game, not available without the game,
// nothing to animate, the core's English reason under the headline).
//
// PreviewTransportBar is the playback bar of both modes (play / pause, the timeline, the time, the animation menu; core
// API 19). LivePreviewConfiguration is the detail page's row content (FormRow.content: the picture 16:9 or square to
// the page's width, at most 320 pt tall, an expand button in its corner, the bar under it); LivePreviewViewController is
// the full-screen viewer over the panel (the same session at the screen's size; pinch / double-tap zoom and drag are
// rendered by the game at the texture's full resolution through bd2ml_preview_view; a close button; Esc closes; the
// bar and the zoom hint in a box at the bottom). The viewer shows only the background until the texture of its own
// size arrives, so the picture never jumps from the cell's fit to the screen's.
import UIKit
import Metal
import MetalKit

/// The quad pipeline, built from source once per Metal device.
@MainActor
final class PreviewRenderer {
    private static var byDevice: [ObjectIdentifier: PreviewRenderer] = [:]
    /// Why the Metal path cannot be used in this process (the views read pixels back instead), nil while it can.
    private(set) static var failure: String?

    let device: MTLDevice
    let queue: MTLCommandQueue
    private let library: MTLLibrary
    private var pipelines: [UInt: MTLRenderPipelineState] = [:]

    private init(device: MTLDevice, queue: MTLCommandQueue, library: MTLLibrary) {
        self.device = device
        self.queue = queue
        self.library = library
    }

    static func shared(for device: MTLDevice) -> PreviewRenderer? {
        if let r = byDevice[ObjectIdentifier(device)] { return r }
        guard failure == nil else { return nil }
        guard let q = device.makeCommandQueue() else { failure = "no command queue on \(device.name)"; return nil }
        do {
            let lib = try device.makeLibrary(source: source, options: nil)
            let r = PreviewRenderer(device: device, queue: q, library: lib)
            byDevice[ObjectIdentifier(device)] = r
            return r
        } catch {
            failure = "the preview shader did not compile: \(error.localizedDescription)"
            return nil
        }
    }

    func pipeline(_ format: MTLPixelFormat) -> MTLRenderPipelineState? {
        if let p = pipelines[format.rawValue] { return p }
        guard let v = library.makeFunction(name: "pv_vertex"), let f = library.makeFunction(name: "pv_fragment") else {
            Self.failure = "the preview shader has no entry points"
            return nil
        }
        let d = MTLRenderPipelineDescriptor()
        d.vertexFunction = v
        d.fragmentFunction = f
        d.colorAttachments[0].pixelFormat = format
        do {
            let p = try device.makeRenderPipelineState(descriptor: d)
            pipelines[format.rawValue] = p
            return p
        } catch {
            Self.failure = "the preview pipeline did not build: \(error.localizedDescription)"
            return nil
        }
    }

    /// rect = the quad in normalized device coordinates (x0, y0, x1, y1); uv = its texture coordinates (u0, v0, u1, v1)
    /// at (x0, y0) and (x1, y1). The texture is premultiplied over alpha 0: the result is opaque, `rgb + bg * (1 - a)`.
    private static let source = """
    #include <metal_stdlib>
    using namespace metal;
    struct PVOut { float4 pos [[position]]; float2 uv; };
    struct PVQuad { float4 rect; float4 uv; };
    vertex PVOut pv_vertex(uint vid [[vertex_id]], constant PVQuad &q [[buffer(0)]]) {
        bool right = (vid & 1u) != 0u, top = (vid & 2u) != 0u;
        PVOut o;
        o.pos = float4(right ? q.rect.z : q.rect.x, top ? q.rect.w : q.rect.y, 0.0, 1.0);
        o.uv = float2(right ? q.uv.z : q.uv.x, top ? q.uv.w : q.uv.y);
        return o;
    }
    fragment float4 pv_fragment(PVOut in [[stage_in]], texture2d<float> tex [[texture(0)]], constant float4 &bg [[buffer(0)]]) {
        constexpr sampler s(filter::linear, address::clamp_to_edge);
        float4 c = tex.sample(s, in.uv);
        return float4(c.rgb + bg.rgb * (1.0 - c.a), 1.0);
    }
    """
}

/// Raw memory for read-back frames (freed with the view; not actor-bound).
private final class PixelBuffer {
    private(set) var pointer: UnsafeMutableRawPointer?
    private(set) var capacity = 0
    func ensure(_ bytes: Int) {
        guard bytes > capacity else { return }
        pointer?.deallocate()
        pointer = UnsafeMutableRawPointer.allocate(byteCount: bytes, alignment: 16)
        capacity = bytes
    }
    deinit { pointer?.deallocate() }
}

/// Carries the check's buffer into Metal's completion handler (it is only read there, after the GPU finished with it).
private final class BufferBox: @unchecked Sendable {
    let buffer: MTLBuffer
    init(_ b: MTLBuffer) { buffer = b }
}

/// CADisplayLink retains its target: this one forwards to a weakly held view.
private final class DisplayLinkProxy: NSObject {
    weak var view: LivePreviewView?
    init(_ v: LivePreviewView) { view = v }
    @objc func tick(_ link: CADisplayLink) {
        MainActor.assumeIsolated {
            if let v = view { v.readbackTick() } else { link.invalidate() }
        }
    }
}

/// The same for the transport bar's playhead.
private final class BarLinkProxy: NSObject {
    weak var bar: PreviewTransportBar?
    init(_ b: PreviewTransportBar) { bar = b }
    @objc func tick(_ link: CADisplayLink) {
        MainActor.assumeIsolated {
            if let b = bar { b.playheadTick() } else { link.invalidate() }
        }
    }
}

@MainActor
final class LivePreviewView: UIView, MTKViewDelegate {
    /// Behind the character (and the letterbox): the system's grouped-fill grey, light and dark.
    static let background = UIColor.systemGray6

    let session: LivePreviewSession
    let fullScreen: Bool
    /// The cell's expand button (nil: no button, e.g. full screen).
    var onExpand: (@MainActor () -> Void)? { didSet { updateChrome() } }

    private var mtk: MTKView?
    private var renderer: PreviewRenderer?
    private var texture: MTLTexture?
    private var textureGeneration: UInt32?
    private var textureHandle: Int32 = 0
    private var readback = LivePreview.forceReadback
    private let frameLayer = CALayer()
    private var link: CADisplayLink?
    private let buffer = PixelBuffer()
    private var pixelFrame: UInt32 = 0
    /// Metal self-test: frames this view presented, checks of the texture's content (copied back with a blit).
    private var framesDrawn = 0
    private var checksDone = 0
    private var emptyChecks = 0
    private var checkHandle: Int32 = 0
    private var checkWork: DispatchWorkItem?
    /// Full screen: nothing is drawn until a texture of the size the viewer asked for arrives (or 1 s passed), so the
    /// cell-sized texture is never stretched over the screen first.
    private var sizeGateOpen: Bool
    private var sizeGateSince: CFTimeInterval?
    private let placeholder = UIStackView()
    private let spinner = UIActivityIndicatorView(style: .medium)
    private let symbol = UIImageView()
    private let message = UILabel()
    private let detail = UILabel()
    /// Try Again, under "The game could not draw this mod" (owner, 2026-11-08).
    private let retry = UIButton(type: .system)
    private let expand = UIButton(type: .system)

    init(session: LivePreviewSession, fullScreen: Bool) {
        self.session = session
        self.fullScreen = fullScreen
        sizeGateOpen = !fullScreen
        super.init(frame: .zero)
        backgroundColor = Self.background
        clipsToBounds = true
        frameLayer.contentsGravity = .resizeAspect
        frameLayer.isHidden = true
        layer.addSublayer(frameLayer)

        symbol.tintColor = .secondaryLabel
        symbol.contentMode = .scaleAspectFit
        symbol.preferredSymbolConfiguration = UIImage.SymbolConfiguration(textStyle: .title2)
        message.font = .preferredFont(forTextStyle: .subheadline)
        message.adjustsFontForContentSizeCategory = true
        message.textColor = .secondaryLabel
        message.textAlignment = .center
        message.numberOfLines = 0
        detail.font = .preferredFont(forTextStyle: .caption2)
        detail.adjustsFontForContentSizeCategory = true
        detail.textColor = .tertiaryLabel
        detail.textAlignment = .center
        detail.numberOfLines = 4
        var rc = UIButton.Configuration.tinted()
        rc.title = L.tryAgain.s
        rc.image = UIImage(systemName: "arrow.clockwise")
        rc.imagePadding = 6
        rc.cornerStyle = .capsule
        rc.buttonSize = .small
        retry.configuration = rc
        retry.isHidden = true
        retry.addTarget(self, action: #selector(retryTapped), for: .touchUpInside)
        placeholder.axis = .vertical
        placeholder.alignment = .center
        placeholder.spacing = 6
        for v in [spinner, symbol, message, detail, retry] as [UIView] { placeholder.addArrangedSubview(v) }
        placeholder.setCustomSpacing(12, after: detail)
        placeholder.setCustomSpacing(12, after: message)
        placeholder.translatesAutoresizingMaskIntoConstraints = false
        addSubview(placeholder)

        var cfg = UIButton.Configuration.filled()
        cfg.image = UIImage(systemName: "arrow.up.left.and.arrow.down.right",
                            withConfiguration: UIImage.SymbolConfiguration(pointSize: 13, weight: .semibold))
        cfg.cornerStyle = .capsule
        cfg.baseBackgroundColor = UIColor.black.withAlphaComponent(0.42)
        cfg.baseForegroundColor = .white
        cfg.contentInsets = NSDirectionalEdgeInsets(top: 8, leading: 8, bottom: 8, trailing: 8)
        expand.configuration = cfg
        expand.accessibilityLabel = L.fullScreen.s
        expand.addTarget(self, action: #selector(expandTapped), for: .touchUpInside)
        expand.translatesAutoresizingMaskIntoConstraints = false
        addSubview(expand)

        NSLayoutConstraint.activate([
            placeholder.centerXAnchor.constraint(equalTo: centerXAnchor),
            placeholder.centerYAnchor.constraint(equalTo: centerYAnchor),
            placeholder.leadingAnchor.constraint(greaterThanOrEqualTo: leadingAnchor, constant: 20),
            placeholder.trailingAnchor.constraint(lessThanOrEqualTo: trailingAnchor, constant: -20),
            placeholder.topAnchor.constraint(greaterThanOrEqualTo: topAnchor, constant: 12),
            placeholder.bottomAnchor.constraint(lessThanOrEqualTo: bottomAnchor, constant: -12),
            expand.topAnchor.constraint(equalTo: topAnchor, constant: 10),
            expand.trailingAnchor.constraint(equalTo: trailingAnchor, constant: -10),
        ])
        session.observe(self) { [weak self] _ in self?.sessionChanged() }
        sessionChanged()
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    // ---- layout and visibility

    override func layoutSubviews() {
        super.layoutSubviews()
        mtk?.frame = bounds
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        frameLayer.frame = bounds
        CATransaction.commit()
        reportCellSize()
    }

    override func didMoveToWindow() {
        super.didMoveToWindow()
        updatePaused()
        reportCellSize()
    }

    /// The cell's size goes to the session only once it is laid out (a new cell enters the window with zero bounds;
    /// reporting that would stop the preview and start it again a moment later).
    private func reportCellSize() {
        guard !fullScreen, window != nil, bounds.width >= 16, bounds.height >= 16 else { return }
        session.setCellPixels(Self.pixels(bounds.size, of: self))
    }

    /// Full screen: true once the texture has the size the viewer asked for (or the wait is over).
    private func sizeGate(width: Int, height: Int) -> Bool {
        if sizeGateOpen { return true }
        let r = session.requested
        if width == Int(r.width), height == Int(r.height) { sizeGateOpen = true; return true }
        let now = CACurrentMediaTime()
        if let t = sizeGateSince { if now - t > 1.0 { sizeGateOpen = true; return true } } else { sizeGateSince = now }
        return false
    }

    override func traitCollectionDidChange(_ previous: UITraitCollection?) {
        super.traitCollectionDidChange(previous)
        if previous?.userInterfaceStyle != traitCollection.userInterfaceStyle, let m = mtk { m.clearColor = clearColor(srgb: Self.isSRGB(m.colorPixelFormat)) }
    }

    /// Points to texture pixels: the screen's scale.
    static func pixels(_ size: CGSize, of view: UIView) -> CGSize {
        let scale = view.window?.screen.scale ?? max(1, view.traitCollection.displayScale)
        return CGSize(width: size.width * scale, height: size.height * scale)
    }

    /// The cell stops drawing while the full-screen viewer shows the same texture, and whenever it is off screen.
    private func updatePaused() {
        let paused = window == nil || !session.isLive || (!fullScreen && session.isFullScreen)
        mtk?.isPaused = paused
        link?.isPaused = paused
    }

    // ---- state

    private func sessionChanged() {
        let st = session.status
        if st?.state == .live, session.handle != 0 {
            if session.metalFailed, !readback { startReadback("its texture stayed empty while the game's read-back showed content") }
            if !readback, st?.metal == true { startMetal() } else { startReadback(st?.metal == false ? "the render texture is not a Metal texture" : nil) }
        } else {
            stopDrawing()
        }
        updatePlaceholder(st)
        updateChrome()
        updatePaused()
    }

    private func updatePlaceholder(_ st: PreviewStatus?) {
        var text: String? = L.previewRendering.s, sym: String?, why: String?, busy = true, canRetry = false
        switch st?.state {
        case .live: text = nil; busy = false
        case .failed:
            busy = false
            switch st?.failure {
            case .notReady: text = L.previewWaiting.s; busy = true
            case .noEngine: text = L.previewNoEngine.s; sym = "gamecontroller"
            case .nothing: text = L.previewNothing.s; sym = "photo"; why = st?.reason
            default: text = L.previewFailed.s; sym = "exclamationmark.triangle"; why = st?.reason; canRetry = true
            }
        default: break   // building, stopped (starting again), not started yet
        }
        retry.isHidden = !canRetry
        detail.numberOfLines = canRetry ? 2 : 4   // the button needs the room in a 16:9 row
        placeholder.isHidden = text == nil
        message.text = text
        symbol.image = sym.flatMap { UIImage(systemName: $0) }
        symbol.isHidden = sym == nil
        detail.text = why
        detail.isHidden = (why ?? "").isEmpty
        if busy, text != nil { spinner.isHidden = false; spinner.startAnimating() } else { spinner.stopAnimating(); spinner.isHidden = true }
        isAccessibilityElement = fullScreen
        accessibilityLabel = text.map { L.livePreview.s + ", " + $0 } ?? L.livePreview.s + ", " + animationText(st)
    }

    /// "Animation: idle" / "Setup pose (no animation)".
    func animationText(_ st: PreviewStatus?) -> String {
        guard let a = st?.animation else { return "" }
        return a.isEmpty ? L.previewSetupPose.s : L.previewAnimation.f(a)
    }

    private func updateChrome() {
        expand.isHidden = onExpand == nil || !session.isLive
    }

    @objc private func expandTapped() { onExpand?() }
    @objc private func retryTapped() { session.retry() }

    private func stopDrawing() {
        checkWork?.cancel()
        checkWork = nil
        mtk?.isPaused = true
        mtk?.removeFromSuperview()
        mtk = nil
        texture = nil
        textureGeneration = nil
        link?.invalidate()
        link = nil
        frameLayer.contents = nil
        frameLayer.isHidden = true
    }

    private func logOnce(_ message: String, level: LogLevel = .info) {
        guard session.loggedPath != session.handle else { return }
        session.loggedPath = session.handle
        Core.log(.ui, "\(session.subject): preview: \(message)", level: level)
    }

    // ---- the Metal path

    private func startMetal() {
        guard mtk == nil || textureHandle != session.handle else { return }
        guard let t = Core.previewTexture(session.handle) else { return }   // between two textures: the next status change
        guard let tex = wrap(t.pointer) else { startReadback("the native texture is not an MTLTexture"); return }
        guard let r = PreviewRenderer.shared(for: tex.device), r.pipeline(Self.viewFormat(tex.pixelFormat)) != nil else {
            startReadback(PreviewRenderer.failure ?? "the preview shader did not build")
            return
        }
        renderer = r
        let v = mtk ?? MTKView(frame: bounds, device: tex.device)
        if v.device !== tex.device { v.device = tex.device }
        v.delegate = self
        v.colorPixelFormat = Self.viewFormat(tex.pixelFormat)
        v.clearColor = clearColor(srgb: Self.isSRGB(v.colorPixelFormat))
        v.framebufferOnly = true
        v.enableSetNeedsDisplay = false
        v.preferredFramesPerSecond = 60
        v.isOpaque = true
        v.isUserInteractionEnabled = false
        v.isAccessibilityElement = false
        if v.superview == nil { insertSubview(v, at: 0) }
        v.frame = bounds
        mtk = v
        texture = tex
        textureGeneration = t.generation
        textureHandle = session.handle
        logOnce("drawing the game's Metal texture \(tex.width)x\(tex.height) (\(Self.formatName(tex.pixelFormat))) in the panel")
        if checkHandle != session.handle {   // a new preview: its own checks
            checkHandle = session.handle
            checksDone = 0
            emptyChecks = 0
            framesDrawn = 0
            scheduleMetalCheck(after: 1.5)
        }
    }

    // ---- Metal self-test: is there anything in the texture we draw? (copied into a buffer with a blit on our queue)

    private func scheduleMetalCheck(after delay: TimeInterval) {
        checkWork?.cancel()
        let w = DispatchWorkItem { [weak self] in MainActor.assumeIsolated { self?.runMetalCheck() } }
        checkWork = w
        DispatchQueue.main.asyncAfter(deadline: .now() + delay, execute: w)
    }

    private func runMetalCheck() {
        guard !readback, let tex = texture, let r = renderer, session.handle == checkHandle, session.isLive else { return }
        if mtk?.isPaused != false { scheduleMetalCheck(after: 1.0); return }   // not on screen: check when it draws again
        let formats: [MTLPixelFormat] = [.bgra8Unorm, .bgra8Unorm_srgb, .rgba8Unorm, .rgba8Unorm_srgb]
        guard formats.contains(tex.pixelFormat), !tex.isFramebufferOnly else {
            Core.log(.ui, "\(session.subject): preview: Metal texture check skipped (\(Self.formatName(tex.pixelFormat))\(tex.isFramebufferOnly ? ", framebuffer-only" : ""))")
            return
        }
        let w = tex.width, h = tex.height, bpr = w * 4, bytes = bpr * h
        guard w > 0, h > 0, let buf = r.device.makeBuffer(length: bytes, options: .storageModeShared),
              let cb = r.queue.makeCommandBuffer(), let blit = cb.makeBlitCommandEncoder() else {
            Core.log(.ui, "\(session.subject): preview: Metal texture check: no buffer or command buffer for \(w)x\(h)", level: .warning)
            return
        }
        blit.copy(from: tex, sourceSlice: 0, sourceLevel: 0, sourceOrigin: MTLOrigin(x: 0, y: 0, z: 0),
                  sourceSize: MTLSize(width: w, height: h, depth: 1), to: buf, destinationOffset: 0,
                  destinationBytesPerRow: bpr, destinationBytesPerImage: bytes)
        blit.endEncoding()
        let handle = session.handle, format = Self.formatName(tex.pixelFormat), box = BufferBox(buf)
        cb.addCompletedHandler { [weak self] done in
            var content = 0, cleared = 0, counted = 0
            if done.status == .completed {
                // the core's control quad strip (viewport x 0.05..0.25, y 0.1..0.9, during its draw checks) is left out
                let sx0 = Int(0.05 * Double(w)), sx1 = Int(0.25 * Double(w)), sy0 = Int(0.10 * Double(h)), sy1 = Int(0.90 * Double(h))
                let p = box.buffer.contents().assumingMemoryBound(to: UInt8.self)
                for y in 0..<h {
                    let strip = y >= sy0 && y <= sy1
                    for x in 0..<w where !(strip && x >= sx0 && x <= sx1) {
                        let a = p[(y * w + x) * 4 + 3]
                        counted += 1
                        if a >= 2 { content += 1 } else if a == 1 { cleared += 1 }
                    }
                }
            }
            let err = done.error.map { "\($0.localizedDescription)" }
            DispatchQueue.main.async {
                MainActor.assumeIsolated {
                    self?.metalChecked(handle: handle, content: content, cleared: cleared, total: max(1, counted), size: "\(w)x\(h)", format: format, error: err)
                }
            }
        }
        cb.commit()
    }

    /// One check's result: logged; content -> done; empty twice while the game's own read-back has content -> the
    /// read-back path (the Metal texture is not the one Unity renders into, or cannot be read from here).
    private func metalChecked(handle: Int32, content: Int, cleared: Int, total: Int, size: String, format: String, error: String?) {
        guard handle == session.handle, handle == checkHandle, !readback else { return }
        checksDone += 1
        let pct = total > 0 ? 100 * Double(content) / Double(total) : 0
        let cpct = total > 0 ? 100 * Double(cleared) / Double(total) : 0
        let st = session.status
        let game = (st?.census ?? 0) > 0 ? String(format: "%.1f%% (census %d, %.1f%% cleared)", st!.contentPct, st!.census, st!.clearedPct) : "no census yet"
        let gameHasContent = (st?.census ?? 0) > 0 && (st?.contentPct ?? 0) > 0
        let line = String(format: "preview: Metal texture check %d: %.1f%% non-transparent, %.1f%% cleared (%@, %@), %d frame(s) drawn; the game's own read-back: %@",
                          checksDone, pct, cpct, size, format, framesDrawn, game) + (error.map { "; blit error: \($0)" } ?? "")
        Core.log(.ui, "\(session.subject): \(line)", level: content == 0 && gameHasContent ? .warning : .info)
        if content > 0 { return }
        emptyChecks += 1
        if emptyChecks >= 2, gameHasContent {
            session.metalFailed = true
            Core.log(.ui, "\(session.subject): preview: the Metal texture stays empty while the game's read-back shows \(String(format: "%.1f", st!.contentPct))%: switching to read-back frames", level: .warning)
            startReadback("its texture stayed empty while the game's read-back showed content")
            return
        }
        if checksDone < 4 { scheduleMetalCheck(after: checksDone == 1 ? 2.0 : 3.0) }
    }

    private func wrap(_ p: UnsafeMutableRawPointer) -> MTLTexture? {
        Unmanaged<AnyObject>.fromOpaque(p).takeUnretainedValue() as? MTLTexture   // retained from here on
    }

    func mtkView(_ view: MTKView, drawableSizeWillChange size: CGSize) {}

    /// MTKView's display link, on the main thread.
    func draw(in view: MTKView) {
        guard let r = renderer, session.handle != 0 else { return }
        // a new texture after a resize or when the engine made it again: wrap the new pointer (the old one stays
        // retained until here, so a texture Unity released is never touched)
        if let t = Core.previewTexture(session.handle) {
            if t.generation != textureGeneration || textureHandle != session.handle {
                guard let tex = wrap(t.pointer), tex.device === r.device else { startReadback("the new native texture is not usable"); return }
                texture = tex
                textureGeneration = t.generation
                textureHandle = session.handle
                let f = Self.viewFormat(tex.pixelFormat)
                if view.colorPixelFormat != f { view.colorPixelFormat = f; view.clearColor = clearColor(srgb: Self.isSRGB(f)) }
            }
        } else {
            texture = nil
        }
        guard let rpd = view.currentRenderPassDescriptor, let drawable = view.currentDrawable,
              let cb = r.queue.makeCommandBuffer(), let enc = cb.makeRenderCommandEncoder(descriptor: rpd) else { return }
        if let tex = texture, sizeGate(width: tex.width, height: tex.height), let ps = r.pipeline(view.colorPixelFormat),
           view.drawableSize.width > 0, view.drawableSize.height > 0 {
            let dw = view.drawableSize.width, dh = view.drawableSize.height
            let s = min(dw / CGFloat(tex.width), dh / CGFloat(tex.height))
            let w = Float(CGFloat(tex.width) * s / dw), h = Float(CGFloat(tex.height) * s / dh)
            let v0: Float = LivePreview.textureRowsBottomUp ? 0 : 1
            var quad = [SIMD4<Float>(-w, -h, w, h), SIMD4<Float>(0, v0, 1, 1 - v0)]
            var bg = background(srgb: Self.isSRGB(view.colorPixelFormat))
            enc.setRenderPipelineState(ps)
            enc.setVertexBytes(&quad, length: MemoryLayout<SIMD4<Float>>.stride * 2, index: 0)
            enc.setFragmentBytes(&bg, length: MemoryLayout<SIMD4<Float>>.stride, index: 0)
            enc.setFragmentTexture(tex, index: 0)
            enc.drawPrimitives(type: .triangleStrip, vertexStart: 0, vertexCount: 4)
            framesDrawn += 1
        }
        enc.endEncoding()
        cb.present(drawable)
        cb.commit()
    }

    private static func isSRGB(_ f: MTLPixelFormat) -> Bool {
        f == .bgra8Unorm_srgb || f == .rgba8Unorm_srgb || f == .bgra10_xr_srgb || f == .bgr10_xr_srgb
    }
    /// The drawable keeps the texture's encoding, so the bytes come out as Unity wrote them.
    private static func viewFormat(_ f: MTLPixelFormat) -> MTLPixelFormat { isSRGB(f) ? .bgra8Unorm_srgb : .bgra8Unorm }
    private static func formatName(_ f: MTLPixelFormat) -> String {
        switch f {
        case .bgra8Unorm: return "BGRA8Unorm"
        case .bgra8Unorm_srgb: return "BGRA8Unorm_sRGB"
        case .rgba8Unorm: return "RGBA8Unorm"
        case .rgba8Unorm_srgb: return "RGBA8Unorm_sRGB"
        default: return "pixel format \(f.rawValue)"
        }
    }

    /// The background in the drawable's space (linear for an sRGB drawable).
    private func background(srgb: Bool) -> SIMD4<Float> {
        var r: CGFloat = 0, g: CGFloat = 0, b: CGFloat = 0, a: CGFloat = 0
        Self.background.resolvedColor(with: traitCollection).getRed(&r, green: &g, blue: &b, alpha: &a)
        func lin(_ c: CGFloat) -> Float {
            let v = Float(min(1, max(0, c)))
            return srgb ? (v <= 0.04045 ? v / 12.92 : powf((v + 0.055) / 1.055, 2.4)) : v
        }
        return SIMD4<Float>(lin(r), lin(g), lin(b), 1)
    }

    private func clearColor(srgb: Bool) -> MTLClearColor {
        let c = background(srgb: srgb)
        return MTLClearColor(red: Double(c.x), green: Double(c.y), blue: Double(c.z), alpha: 1)
    }

    // ---- the read-back path

    private func startReadback(_ why: String?) {
        checkWork?.cancel()
        checkWork = nil
        if mtk != nil { mtk?.removeFromSuperview(); mtk = nil; texture = nil }
        if !readback {
            readback = true
            logOnce("the Metal texture is not usable (\(why ?? "unknown")); showing frames read back by the game instead", level: .warning)
        } else if LivePreview.forceReadback {
            logOnce("showing frames read back by the game (LivePreview.forceReadback)")
        }
        frameLayer.isHidden = false
        guard link == nil else { return }
        let l = CADisplayLink(target: DisplayLinkProxy(self), selector: #selector(DisplayLinkProxy.tick(_:)))
        l.preferredFramesPerSecond = 20
        l.add(to: .main, forMode: .common)
        link = l
        updatePaused()
    }

    fileprivate func readbackTick() {
        guard session.handle != 0 else { return }
        var w = 0, h = 0
        var rc = Core.previewPixels(session.handle, into: buffer.pointer, capacity: buffer.capacity, frame: &pixelFrame, width: &w, height: &h)
        if rc == -2, w > 0, h > 0 {
            buffer.ensure(w * h * 4)
            rc = Core.previewPixels(session.handle, into: buffer.pointer, capacity: buffer.capacity, frame: &pixelFrame, width: &w, height: &h)
        }
        guard rc == 1, let p = buffer.pointer, w > 0, h > 0, sizeGate(width: w, height: h),
              let provider = CGDataProvider(data: Data(bytes: p, count: w * h * 4) as CFData),
              let space = CGColorSpace(name: CGColorSpace.sRGB),
              let img = CGImage(width: w, height: h, bitsPerComponent: 8, bitsPerPixel: 32, bytesPerRow: w * 4, space: space,
                                bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.premultipliedLast.rawValue),
                                provider: provider, decode: nil, shouldInterpolate: true, intent: .defaultIntent) else { return }
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        frameLayer.contents = img
        CATransaction.commit()
    }
}

// MARK: - Transport bar

/// Play / pause, the timeline (a slider following the game's playhead), the time and the animation menu of a session.
/// Drawn under the picture in the cell and in the full-screen viewer's bottom box; both read and set the session's
/// playback, so they agree. While live it follows the playhead with a display link of its own (one mutex read a frame);
/// a drag pauses the game while it lasts (when it was playing) and seeks on every move. The setup pose, and a game build
/// without the timeline's methods, show only the menu.
@MainActor
final class PreviewTransportBar: UIView, UIGestureRecognizerDelegate {
    static let height: CGFloat = 44

    let session: LivePreviewSession
    private let fullScreen: Bool
    private let play = UIButton(type: .system)
    private let slider = UISlider()
    private let spacer = UIView()
    private let time = UILabel()
    private let menuButton = UIButton(type: .system)
    private var link: CADisplayLink?
    private var dragging = false
    /// After a drag or a menu choice the game reports the new playhead a frame later: until then (or 0.3 s) the slider
    /// keeps the value it was given instead of jumping back.
    private var settle: (value: Double, until: CFTimeInterval)?
    private var shown: (time: Double, duration: Double) = (-1, -1)
    private var menuKey = ""

    init(session: LivePreviewSession, fullScreen: Bool) {
        self.session = session
        self.fullScreen = fullScreen
        super.init(frame: .zero)

        let symbolSize: CGFloat = fullScreen ? 17 : 15
        var pc = UIButton.Configuration.plain()
        pc.contentInsets = NSDirectionalEdgeInsets(top: 8, leading: 6, bottom: 8, trailing: 6)
        pc.preferredSymbolConfigurationForImage = UIImage.SymbolConfiguration(pointSize: symbolSize, weight: .semibold)
        play.configuration = pc
        play.addTarget(self, action: #selector(playTapped), for: .touchUpInside)
        play.setContentHuggingPriority(.required, for: .horizontal)
        play.setContentCompressionResistancePriority(.required, for: .horizontal)

        slider.minimumValue = 0
        slider.maximumValue = 1
        slider.isContinuous = true
        slider.accessibilityLabel = L.previewTimeline.s
        slider.addTarget(self, action: #selector(dragBegan), for: .touchDown)
        slider.addTarget(self, action: #selector(valueChanged), for: .valueChanged)
        slider.addTarget(self, action: #selector(dragEnded), for: [.touchUpInside, .touchUpOutside, .touchCancel])
        slider.setContentHuggingPriority(.defaultLow, for: .horizontal)
        slider.setContentCompressionResistancePriority(.defaultLow, for: .horizontal)

        spacer.setContentHuggingPriority(.defaultLow - 1, for: .horizontal)
        spacer.isHidden = true

        let base = UIFont.preferredFont(forTextStyle: fullScreen ? .footnote : .caption1)
        time.font = UIFont.monospacedDigitSystemFont(ofSize: base.pointSize, weight: .regular)
        time.adjustsFontForContentSizeCategory = false
        time.textColor = .secondaryLabel
        time.isAccessibilityElement = false   // the slider's value says it
        time.setContentHuggingPriority(.required, for: .horizontal)
        time.setContentCompressionResistancePriority(.required, for: .horizontal)

        var mc = UIButton.Configuration.plain()
        mc.image = UIImage(systemName: "chevron.up.chevron.down")
        mc.preferredSymbolConfigurationForImage = UIImage.SymbolConfiguration(pointSize: 10, weight: .semibold)
        mc.imagePlacement = .trailing
        mc.imagePadding = 4
        mc.titleLineBreakMode = .byTruncatingTail
        mc.contentInsets = NSDirectionalEdgeInsets(top: 6, leading: 6, bottom: 6, trailing: 2)
        let tf = UIFont.preferredFont(forTextStyle: fullScreen ? .subheadline : .footnote)
        mc.titleTextAttributesTransformer = UIConfigurationTextAttributesTransformer { a in
            var b = a
            b.font = tf
            return b
        }
        menuButton.configuration = mc
        menuButton.showsMenuAsPrimaryAction = true
        menuButton.accessibilityLabel = L.previewAnimationMenu.s
        menuButton.setContentHuggingPriority(.required, for: .horizontal)
        menuButton.setContentCompressionResistancePriority(.defaultHigh - 10, for: .horizontal)   // truncates first

        let row = UIStackView(arrangedSubviews: [play, slider, spacer, time, menuButton])
        row.axis = .horizontal
        row.alignment = .center
        row.spacing = fullScreen ? 10 : 6
        row.translatesAutoresizingMaskIntoConstraints = false
        addSubview(row)
        NSLayoutConstraint.activate([
            row.topAnchor.constraint(equalTo: topAnchor),
            row.bottomAnchor.constraint(equalTo: bottomAnchor),
            row.leadingAnchor.constraint(equalTo: leadingAnchor),
            row.trailingAnchor.constraint(equalTo: trailingAnchor),
            heightAnchor.constraint(equalToConstant: Self.height),
            menuButton.widthAnchor.constraint(lessThanOrEqualTo: widthAnchor, multiplier: fullScreen ? 0.38 : 0.42),
        ])
        // the timeline keeps a usable width while there is room; on a narrow screen the menu's title truncates first
        let minSlider = slider.widthAnchor.constraint(greaterThanOrEqualToConstant: fullScreen ? 140 : 60)
        minSlider.priority = .defaultHigh
        minSlider.isActive = true

        // a tap between the controls is the bar's own: it never reaches the row (whose tap opens the full screen)
        let swallow = UITapGestureRecognizer(target: nil, action: nil)
        swallow.delegate = self
        addGestureRecognizer(swallow)

        session.observe(self) { [weak self] _ in self?.update() }
        update()
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    func gestureRecognizer(_ g: UIGestureRecognizer, shouldReceive touch: UITouch) -> Bool {
        var v = touch.view
        while let x = v, x !== self { if x is UIControl { return false }; v = x.superview }
        return true
    }

    // the bar's touches end here: the cell under it is neither highlighted nor selected
    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent?) {}
    override func touchesMoved(_ touches: Set<UITouch>, with event: UIEvent?) {}
    override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent?) {}
    override func touchesCancelled(_ touches: Set<UITouch>, with event: UIEvent?) {}

    override func didMoveToWindow() {
        super.didMoveToWindow()
        if window == nil { cancelDrag() }
        updateLink()
    }

    /// A drag that never got its end (the bar left the window, the timeline went away): the game plays again.
    private func cancelDrag() {
        guard dragging else { return }
        dragging = false
        session.endScrub()
    }

    /// The controls VoiceOver reaches after the row itself (FormKit adds them to the cell's elements).
    var accessibilityControls: [Any] { [play, slider, menuButton] }

    // ---- state

    private var live: Bool { session.isLive }
    private var timelineShown: Bool { live && session.hasTimeline && !session.currentAnimation.isEmpty }

    private func update() {
        let tl = timelineShown
        if !tl { cancelDrag() }
        play.isHidden = live && !tl
        slider.isHidden = live && !tl
        time.isHidden = live && !tl
        spacer.isHidden = !(live && !tl)
        play.isEnabled = tl
        slider.isEnabled = tl
        let paused = session.paused
        play.configuration?.image = UIImage(systemName: paused || !tl ? "play.fill" : "pause.fill")
        play.accessibilityLabel = paused || !tl ? L.previewPlay.s : L.previewPause.s
        if !tl { shown = (-1, -1); slider.value = 0; setTime(0, duration()) }
        updateMenu()
        updateLink()
        if tl { playheadTick() }
    }

    /// The current animation's length: the game's figure when it has one, else the list's.
    private func duration() -> Double {
        if let d = session.status?.duration, d > 0, session.status?.animation == session.currentAnimation { return d }
        return session.animations.first { $0.name == session.currentAnimation }?.duration ?? 0
    }

    private func updateMenu() {
        let list = session.animations, cur = session.currentAnimation
        let title = !live ? L.previewAnimationMenu.s : cur.isEmpty ? L.previewSetupPoseItem.s : cur
        let key = "\(live)|\(cur)|" + list.map { $0.name }.joined(separator: "\u{1}")
        menuButton.configuration?.title = title
        menuButton.accessibilityValue = live ? title : nil
        menuButton.isEnabled = live && !list.isEmpty
        guard key != menuKey else { return }
        menuKey = key
        guard live else { menuButton.menu = nil; return }
        if list.isEmpty {
            menuButton.menu = UIMenu(children: [UIAction(title: L.previewSetupPoseItem.s, state: .on) { _ in }])
            return
        }
        let items: [UIMenuElement] = list.map { a in
            UIAction(title: a.name + "  (" + L.previewSeconds.f(Self.seconds(a.duration)) + ")", state: a.name == cur ? .on : .off) { [weak self] _ in
                self?.chose(a.name)
            }
        }
        let pose = UIAction(title: L.previewSetupPoseItem.s, state: cur.isEmpty ? .on : .off) { [weak self] _ in self?.chose("") }
        menuButton.menu = UIMenu(children: items + [UIMenu(options: .displayInline, children: [pose])])
    }

    private func chose(_ name: String) {
        settle = (0, CACurrentMediaTime() + 0.3)
        slider.value = 0
        session.choose(animation: name)
    }

    // ---- the playhead (display link while live, on screen and not hidden by the full screen)

    private func updateLink() {
        let run = window != nil && timelineShown && !(session.isFullScreen && !fullScreen)
        if run, link == nil {
            let l = CADisplayLink(target: BarLinkProxy(self), selector: #selector(BarLinkProxy.tick(_:)))
            l.preferredFramesPerSecond = 30
            l.add(to: .main, forMode: .common)
            link = l
        } else if !run, let l = link {
            l.invalidate()
            link = nil
        }
    }

    fileprivate func playheadTick() {
        guard !dragging, let p = session.playhead() else { return }
        var t = p.time
        let d = p.duration > 0 ? p.duration : duration()
        if let s = settle {
            if abs(t - s.value) < 0.12 || CACurrentMediaTime() > s.until { settle = nil } else { t = s.value }
        }
        guard abs(t - shown.time) >= 0.005 || d != shown.duration else { return }
        shown = (t, d)
        slider.maximumValue = Float(max(d, 0.001))
        slider.value = Float(min(t, d))
        setTime(t, d)
    }

    private func setTime(_ t: Double, _ d: Double) {
        time.text = Self.clock(t) + " / " + Self.clock(d)
        slider.accessibilityValue = L.previewTimeValue.f(L.previewSeconds.f(Self.seconds(t)), L.previewSeconds.f(Self.seconds(d)))
    }

    /// "0:01.2"
    static func clock(_ s: Double) -> String {
        let v = max(0, s.isFinite ? s : 0)
        let m = Int(v / 60)
        return String(format: "%d:%04.1f", m, v - Double(m) * 60)
    }

    /// "1.2"
    static func seconds(_ s: Double) -> String { String(format: "%.1f", max(0, s.isFinite ? s : 0)) }

    // ---- input

    @objc private func playTapped() { session.setPaused(!session.paused) }

    @objc private func dragBegan() {
        dragging = true
        session.beginScrub()
    }

    @objc private func valueChanged() {
        let v = Double(slider.value)
        session.seek(to: v)
        setTime(v, Double(slider.maximumValue))
        if !dragging { settle = (v, CACurrentMediaTime() + 0.3) }   // VoiceOver's increment / decrement
    }

    @objc private func dragEnded() {
        let v = Double(slider.value)
        session.seek(to: v)
        settle = (v, CACurrentMediaTime() + 0.3)
        dragging = false
        session.endScrub()
    }
}

// MARK: - The detail page's row

/// A preview row's picture and transport bar for one session, made once and kept by the page's LivePreviewSlot while
/// the session lives (0.7.1): a row scrolled away and back, or a cell reused, shows the running preview at once instead
/// of a new view that waits for its first texture (and reports whatever size the reused cell had meanwhile).
@MainActor
final class LivePreviewCellViews {
    let session: LivePreviewSession
    private(set) lazy var preview = LivePreviewView(session: session, fullScreen: false)
    private(set) lazy var bar = PreviewTransportBar(session: session, fullScreen: false)
    init(_ session: LivePreviewSession) { self.session = session }
}

/// FormRow.content of a preview row: the session's picture, 16:9 or square to the row's width, at most 320 pt, and
/// the transport bar under it.
struct LivePreviewConfiguration: UIContentConfiguration {
    let views: LivePreviewCellViews
    let onExpand: @MainActor () -> Void
    var session: LivePreviewSession { views.session }

    func makeContentView() -> UIView & UIContentView { LivePreviewContentView(self) }
    func updated(for state: UIConfigurationState) -> LivePreviewConfiguration { self }
}

/// Re-configuring the row (its action or accessibility text changed) keeps this view and its preview: the same session
/// only updates the expand action, so a running preview never restarts because its row was refreshed. A reused cell
/// takes the session's own views (LivePreviewCellViews) and asks the table for the height of the new shape.
final class LivePreviewContentView: UIView, UIContentView, FormContentAccessibility {
    static let maxHeight: CGFloat = 320
    private var current: LivePreviewConfiguration
    private var preview: LivePreviewView { current.views.preview }
    private var bar: PreviewTransportBar { current.views.bar }
    /// The views the constraints below were made for.
    private weak var installedFor: LivePreviewCellViews?
    private var installed: [NSLayoutConstraint] = []

    var configuration: UIContentConfiguration {
        get { current }
        set {
            guard let c = newValue as? LivePreviewConfiguration else { return }
            current = c
            install()   // the same views: only the expand action, unless another cell took them meanwhile
        }
    }

    /// The row's size from its width alone: the picture's shape (at most maxHeight) and the bar under it. It holds
    /// whether or not this view has the session's views right now. During a batch update the table can still measure
    /// an old cell whose views the new cell of the same session has taken, and an empty content view would report an
    /// unbounded height, which UIKit rejects with an exception (0.8.1: switching a target's only mod off and on again).
    override func systemLayoutSizeFitting(_ target: CGSize, withHorizontalFittingPriority h: UILayoutPriority,
                                          verticalFittingPriority v: UILayoutPriority) -> CGSize {
        fittingSize(width: target.width)
    }

    override func systemLayoutSizeFitting(_ target: CGSize) -> CGSize { fittingSize(width: target.width) }

    private func fittingSize(width w: CGFloat) -> CGSize {
        let width = w.isFinite && w > 0 && w < 10_000 ? w : bounds.width
        let picture = min(width * current.session.aspect, Self.maxHeight)
        return CGSize(width: width, height: (picture + PreviewTransportBar.height).rounded(.up))
    }

    @available(iOS 16.0, *)
    func supports(_ configuration: UIContentConfiguration) -> Bool { configuration is LivePreviewConfiguration }

    init(_ c: LivePreviewConfiguration) {
        current = c
        super.init(frame: .zero)
        install()
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    /// The bar's controls follow the row's own element (the row reads the picture and opens the full screen).
    var formAccessibilityElements: [Any] { bar.accessibilityControls }

    private func install() {
        if installedFor !== current.views || preview.superview !== self || bar.superview !== self {
            let reshaped = installedFor != nil && installedFor !== current.views
            if let old = installedFor, old !== current.views {   // a reused cell: the other session's views go back to it
                if old.preview.superview === self { old.preview.removeFromSuperview() }
                if old.bar.superview === self { old.bar.removeFromSuperview() }
            }
            NSLayoutConstraint.deactivate(installed)
            installedFor = current.views
            preview.removeFromSuperview()   // from another cell that showed this session (the old row's)
            bar.removeFromSuperview()
            preview.accessibilityElementsHidden = true   // the cell's row element reads it (FormRow.accessibilityLabel)
            for v in [preview, bar] as [UIView] { v.translatesAutoresizingMaskIntoConstraints = false; addSubview(v) }
            let aspect = preview.heightAnchor.constraint(equalTo: preview.widthAnchor, multiplier: current.session.aspect)
            aspect.priority = .defaultHigh
            installed = [
                preview.topAnchor.constraint(equalTo: topAnchor),
                preview.leadingAnchor.constraint(equalTo: leadingAnchor),
                preview.trailingAnchor.constraint(equalTo: trailingAnchor),
                preview.heightAnchor.constraint(lessThanOrEqualToConstant: Self.maxHeight),
                aspect,
                bar.topAnchor.constraint(equalTo: preview.bottomAnchor),
                bar.leadingAnchor.constraint(equalTo: leadingAnchor, constant: 8),
                bar.trailingAnchor.constraint(equalTo: trailingAnchor, constant: -10),
                bar.bottomAnchor.constraint(equalTo: bottomAnchor),
            ]
            NSLayoutConstraint.activate(installed)
            if reshaped { invalidateIntrinsicContentSize(); setNeedsLayout() }   // the table measures the new shape
        }
        preview.onExpand = current.onExpand
    }
}

// MARK: - Full screen

/// The live preview over the whole panel (and its backdrop): the texture at the screen's size, zoom rendered by the game.
final class LivePreviewViewController: UIViewController, UIGestureRecognizerDelegate {
    private let session: LivePreviewSession
    private let heading: String
    private var preview: LivePreviewView!
    private let closeButton = UIButton(type: .system)
    private let titleLabel = UILabel()
    private var bar: PreviewTransportBar!
    private let hint = UILabel()
    private let captionBox = UIVisualEffectView(effect: UIBlurEffect(style: .systemThinMaterial))
    private var gestureStart: (zoom: CGFloat, center: CGPoint, point: CGPoint)?

    init(session: LivePreviewSession, title: String) {
        self.session = session
        heading = title
        super.init(nibName: nil, bundle: nil)
        modalPresentationStyle = .overFullScreen
        modalTransitionStyle = .crossDissolve
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    override func viewDidLoad() {
        super.viewDidLoad()
        view.backgroundColor = LivePreviewView.background
        preview = LivePreviewView(session: session, fullScreen: true)
        preview.accessibilityHint = L.previewZoomHint.s
        preview.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(preview)

        var cfg = UIButton.Configuration.filled()
        cfg.image = UIImage(systemName: "xmark", withConfiguration: UIImage.SymbolConfiguration(pointSize: 14, weight: .semibold))
        cfg.cornerStyle = .capsule
        cfg.baseBackgroundColor = UIColor.black.withAlphaComponent(0.42)
        cfg.baseForegroundColor = .white
        cfg.contentInsets = NSDirectionalEdgeInsets(top: 10, leading: 10, bottom: 10, trailing: 10)
        closeButton.configuration = cfg
        closeButton.accessibilityLabel = L.close.s
        closeButton.addTarget(self, action: #selector(closeTapped), for: .touchUpInside)
        closeButton.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(closeButton)

        titleLabel.text = heading
        titleLabel.font = .preferredFont(forTextStyle: .headline)
        titleLabel.adjustsFontForContentSizeCategory = true
        titleLabel.textColor = .label
        titleLabel.textAlignment = .center
        titleLabel.lineBreakMode = .byTruncatingMiddle
        titleLabel.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(titleLabel)

        bar = PreviewTransportBar(session: session, fullScreen: true)
        hint.text = L.previewZoomHint.s
        hint.font = .preferredFont(forTextStyle: .caption2)
        hint.adjustsFontForContentSizeCategory = true
        hint.textColor = .secondaryLabel
        hint.textAlignment = .center
        hint.numberOfLines = 0
        hint.isAccessibilityElement = false   // the picture's hint says it
        let texts = UIStackView(arrangedSubviews: [bar, hint])
        texts.axis = .vertical
        texts.spacing = 0
        texts.translatesAutoresizingMaskIntoConstraints = false
        captionBox.layer.cornerRadius = 12
        captionBox.layer.cornerCurve = .continuous
        captionBox.clipsToBounds = true
        captionBox.translatesAutoresizingMaskIntoConstraints = false
        captionBox.isAccessibilityElement = false
        captionBox.contentView.addSubview(texts)
        view.addSubview(captionBox)

        let g = view.safeAreaLayoutGuide
        NSLayoutConstraint.activate([
            preview.topAnchor.constraint(equalTo: view.topAnchor),
            preview.bottomAnchor.constraint(equalTo: view.bottomAnchor),
            preview.leadingAnchor.constraint(equalTo: view.leadingAnchor),
            preview.trailingAnchor.constraint(equalTo: view.trailingAnchor),
            closeButton.topAnchor.constraint(equalTo: g.topAnchor, constant: 12),
            closeButton.leadingAnchor.constraint(equalTo: g.leadingAnchor, constant: 12),
            titleLabel.centerYAnchor.constraint(equalTo: closeButton.centerYAnchor),
            titleLabel.centerXAnchor.constraint(equalTo: g.centerXAnchor),
            titleLabel.leadingAnchor.constraint(greaterThanOrEqualTo: closeButton.trailingAnchor, constant: 12),
            titleLabel.trailingAnchor.constraint(lessThanOrEqualTo: g.trailingAnchor, constant: -56),
            captionBox.centerXAnchor.constraint(equalTo: g.centerXAnchor),
            captionBox.bottomAnchor.constraint(equalTo: g.bottomAnchor, constant: -14),
            captionBox.widthAnchor.constraint(lessThanOrEqualTo: g.widthAnchor, constant: -32),
            texts.topAnchor.constraint(equalTo: captionBox.contentView.topAnchor, constant: 2),
            texts.bottomAnchor.constraint(equalTo: captionBox.contentView.bottomAnchor, constant: -8),
            texts.leadingAnchor.constraint(equalTo: captionBox.contentView.leadingAnchor, constant: 8),
            texts.trailingAnchor.constraint(equalTo: captionBox.contentView.trailingAnchor, constant: -14),
        ])
        let wide = bar.widthAnchor.constraint(equalToConstant: 560)   // as wide as fits, up to 560 pt
        wide.priority = .defaultHigh
        wide.isActive = true

        let pinch = UIPinchGestureRecognizer(target: self, action: #selector(pinched(_:)))
        let pan = UIPanGestureRecognizer(target: self, action: #selector(panned(_:)))
        pan.maximumNumberOfTouches = 1
        let double = UITapGestureRecognizer(target: self, action: #selector(doubleTapped(_:)))
        double.numberOfTapsRequired = 2
        for r in [pinch, pan, double] as [UIGestureRecognizer] { r.delegate = self; preview.addGestureRecognizer(r) }
        session.observe(self) { [weak self] _ in self?.updateCaption() }
        updateCaption()
    }

    override func viewWillAppear(_ animated: Bool) {
        super.viewWillAppear(animated)
        // the viewer covers its presenter's window: that size, also when this view is not laid out yet
        let host = view.window ?? presentingViewController?.view.window
        let size = host.map { $0.bounds.size } ?? view.bounds.size
        let scale = host?.screen.scale ?? max(1, traitCollection.displayScale)
        session.enterFullScreen(pixels: CGSize(width: size.width * scale, height: size.height * scale))
    }

    override func viewDidLayoutSubviews() {
        super.viewDidLayoutSubviews()
        session.updateFullScreen(pixels: LivePreviewView.pixels(view.bounds.size, of: view))
    }

    override func viewWillDisappear(_ animated: Bool) {
        super.viewWillDisappear(animated)
        session.exitFullScreen()
    }

    private func updateCaption() {
        captionBox.isHidden = !session.isLive
    }

    @objc private func closeTapped() { dismiss(animated: true) }

    // ---- zoom: the game renders the part of the fitted frame around `center` (0…1, top-left origin) at `zoom`

    /// A point of the preview in the texture's normalized coordinates (the texture is drawn aspect-fit).
    private func normalized(_ p: CGPoint) -> CGPoint {
        let b = preview.bounds
        var w = b.width, h = b.height
        if let st = session.status, st.width > 0, st.height > 0 {
            let s = min(b.width / CGFloat(st.width), b.height / CGFloat(st.height))
            w = CGFloat(st.width) * s
            h = CGFloat(st.height) * s
        }
        guard w > 0, h > 0 else { return CGPoint(x: 0.5, y: 0.5) }
        return CGPoint(x: (p.x - (b.width - w) / 2) / w, y: (p.y - (b.height - h) / 2) / h)
    }

    /// The frame point under view point `t` stays under `t` when the zoom goes from `z0` to `z`.
    private static func center(keeping t: CGPoint, from c0: CGPoint, zoom z0: CGFloat, to z: CGFloat, at t1: CGPoint) -> CGPoint {
        let q = CGPoint(x: c0.x + (t.x - 0.5) / z0, y: c0.y + (t.y - 0.5) / z0)
        return CGPoint(x: q.x - (t1.x - 0.5) / z, y: q.y - (t1.y - 0.5) / z)
    }

    @objc private func pinched(_ g: UIPinchGestureRecognizer) {
        let t = normalized(g.location(in: preview))
        switch g.state {
        case .began: gestureStart = (session.zoom, session.center, t)
        case .changed:
            guard let s = gestureStart else { return }
            let z = min(8, max(1, s.zoom * g.scale))
            session.setView(zoom: z, center: Self.center(keeping: s.point, from: s.center, zoom: s.zoom, to: z, at: t))
        default: gestureStart = nil
        }
    }

    @objc private func panned(_ g: UIPanGestureRecognizer) {
        switch g.state {
        case .began: gestureStart = (session.zoom, session.center, .zero)
        case .changed:
            guard let s = gestureStart, s.zoom > 1 else { return }
            let d = g.translation(in: preview), a = normalized(.zero), b = normalized(CGPoint(x: 1, y: 1))
            let dx = d.x * (b.x - a.x), dy = d.y * (b.y - a.y)
            session.setView(zoom: s.zoom, center: CGPoint(x: s.center.x - dx / s.zoom, y: s.center.y - dy / s.zoom))
        default: gestureStart = nil
        }
    }

    @objc private func doubleTapped(_ g: UITapGestureRecognizer) {
        if session.zoom > 1.01 {
            session.setView(zoom: 1, center: CGPoint(x: 0.5, y: 0.5))
        } else {
            let t = normalized(g.location(in: preview))
            let z: CGFloat = 2.5
            session.setView(zoom: z, center: CGPoint(x: session.center.x + (t.x - 0.5), y: session.center.y + (t.y - 0.5)))
        }
    }

    func gestureRecognizer(_ g: UIGestureRecognizer, shouldRecognizeSimultaneouslyWith other: UIGestureRecognizer) -> Bool {
        g is UIPinchGestureRecognizer || other is UIPinchGestureRecognizer
    }

    // ---- keyboard / accessibility

    override var canBecomeFirstResponder: Bool { true }

    override func viewDidAppear(_ animated: Bool) {
        super.viewDidAppear(animated)
        becomeFirstResponder()
        UIAccessibility.post(notification: .screenChanged, argument: closeButton)
    }

    override var keyCommands: [UIKeyCommand]? {
        [UIKeyCommand(input: UIKeyCommand.inputEscape, modifierFlags: [], action: #selector(closeTapped))]
    }

    override func accessibilityPerformEscape() -> Bool {
        dismiss(animated: true)
        return true
    }
}

// MARK: - A page's preview slot

/// A page's live preview (the mod page, the version chooser): the session of the mod it shows (Spine mods only; made
/// again when that mod changes: a rename, another version chosen), the row that draws it, full screen on a tap, and the
/// page's visibility. `changed` runs when the row's action or accessibility text would change (the coarse state, the
/// animation): the page rebuilds its rows. The row's content stays (its signature is the session alone), so a rebuild
/// never restarts the preview.
@MainActor
final class LivePreviewSlot {
    private(set) var session: LivePreviewSession?
    /// The row's views for `session` (made once per session; see LivePreviewCellViews).
    private var views: LivePreviewCellViews?
    /// What the row's action and accessibility text were built from.
    private var kind = ""
    private var pageVisible = false
    private weak var page: UIViewController?
    private let changed: @MainActor () -> Void

    init(page: UIViewController, changed: @escaping @MainActor () -> Void) {
        self.page = page
        self.changed = changed
    }

    /// viewDidAppear (true) … viewDidDisappear (false): a swipe back that is only held keeps the preview running.
    func setPageVisible(_ on: Bool) {
        pageVisible = on
        session?.setPageVisible(on)
    }

    /// The preview row of `m` (`title` names it in full screen); nil, and the session closed, for a mod without
    /// Spine files or none.
    func row(for m: ModEntry?, id: String = "preview", title: String) -> FormRow? {
        guard let p = session(for: m) else { return nil }
        kind = Self.kind(p)
        var r = FormRow(id: id, title: L.livePreview.s)
        if views?.session !== p { views = LivePreviewCellViews(p) }
        r.content = LivePreviewConfiguration(views: views!) { [weak self] in self?.openFullScreen(title: title) }
        r.contentSignature = ObjectIdentifier(p).hashValue   // the view observes the session itself
        if p.isLive {
            r.action = { [weak self] in self?.openFullScreen(title: title) }
            let a = p.currentAnimation
            r.accessibilityLabel = L.livePreview.s + ", " + (a.isEmpty ? L.previewSetupPose.s : L.previewAnimation.f(a))
            r.accessibilityValue = L.fullScreen.s
        } else {
            r.accessibilityLabel = L.livePreview.s
        }
        return r
    }

    func close() {
        session?.close()
        session = nil
        views = nil
    }

    private func session(for m: ModEntry?) -> LivePreviewSession? {
        guard let m = m, m.spine else {
            close()
            return nil
        }
        if let p = session, p.rel == m.rel { return p }
        session?.close()
        let p = LivePreviewSession(rel: m.rel, name: m.name, target: m.target)
        p.observe(self) { [weak self] s in
            guard let self = self, Self.kind(s) != self.kind else { return }
            self.changed()
        }
        session = p
        p.setPageVisible(pageVisible)
        return p
    }

    private static func kind(_ s: LivePreviewSession) -> String {
        (s.status?.kind ?? "") + "|" + (s.isLive ? s.currentAnimation : "")
    }

    private func openFullScreen(title: String) {
        guard let p = session, p.isLive, let page = page, page.presentedViewController == nil else { return }
        let vc = LivePreviewViewController(session: p, title: title)
        var presenter: UIViewController = page.view.window?.rootViewController ?? page
        while let next = presenter.presentedViewController, !next.isBeingDismissed { presenter = next }
        presenter.present(vc, animated: true)
    }
}
