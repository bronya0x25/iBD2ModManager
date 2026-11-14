// LivePreview.swift — the live preview of a mod on its detail page, drawn by the game's own Spine runtime (core API 18,
// playback API 19, bd2ml_preview_*). The core builds the folder's objects and a hidden
// Spine component and draws the animated character into a render texture on the Unity main thread; this file owns the
// sessions (start, resize, zoom, playback, stop, state polling) and UI/LivePreviewView.swift draws their textures and
// the transport bars.
//
// A session runs while its page is the one on screen (viewDidAppear … viewDidDisappear: a swipe back that is only
// held, or scrolling the row away, keeps it running; the page going away or a page pushed over it stops it), the
// panel is open and the cell has had a size; the full-screen viewer takes the same session to the screen's size and
// back (resized at once; only a size animation is debounced). Up to LivePreview.maxRunning (5) previews run in the core
// at once (0.7.1; before, one): a further start stops the oldest, whose session then reads STOPPED and starts again when
// its page shows again. "Not ready" (the game is still starting) is retried every 2 s. Playback (the chosen animation, paused) lives in the session, so the cell and the full screen agree and a
// restart keeps it. The core caps the texture (2048 on phones). Nothing here talks to Unity directly.
import Foundation
import UIKit
import CBD2ML

/// bd2ml_preview_status_t as a Swift value.
struct PreviewStatus: Equatable {
    enum State: Int32 { case building = 1, live = 2, failed = 3, stopped = 4 }
    enum Failure: Int32 { case none = 0, noEngine = 1, notReady = 2, nothing = 4, engine = 5 }   // 3 (memory) is gone since API 21

    let state: State
    let failure: Failure
    /// FAILED: English (the core's reason: the step, the engine method and its exception).
    let reason: String
    let target: String
    /// "" = the setup pose (the skeleton has no animation).
    let animation: String
    let animations: Int
    /// 1 SkeletonGraphic, 2 SkeletonAnimation, 0 not created yet.
    let component: Int
    let width: Int
    let height: Int
    let generation: UInt32
    let metal: Bool
    /// The core's own frame census (it reads the render texture back ~1 s after LIVE, then every 5 s): how many so far,
    /// % of pixels with content and % the camera only cleared (-1 before the first).
    let census: Int
    let contentPct: Double
    let clearedPct: Double
    /// The animation's length in seconds (0: the setup pose); paused; whether pause / seek / the playhead work.
    let duration: Double
    let paused: Bool
    let timeline: Bool

    init(_ c: bd2ml_preview_status_t) {
        var s = c
        state = State(rawValue: s.state) ?? .stopped
        failure = Failure(rawValue: s.error) ?? .engine
        reason = CText.string(&s.reason)
        target = CText.string(&s.target)
        animation = CText.string(&s.animation)
        animations = Int(s.animations)
        component = Int(s.component)
        width = Int(s.width)
        height = Int(s.height)
        generation = s.generation
        metal = s.metal
        census = Int(s.census)
        contentPct = Double(s.content_pct)
        clearedPct = Double(s.cleared_pct)
        duration = Double(s.duration)
        paused = s.paused
        timeline = s.timeline
    }

    /// The coarse state a page shows (placeholder kind or the picture).
    var kind: String { state == .failed ? "failed.\(failure.rawValue)" : "\(state.rawValue)" }
}

/// One animation of the previewed skeleton.
struct PreviewAnimation: Equatable {
    let name: String
    /// Seconds.
    let duration: Double
}

/// The live previews the manager shows; ModStore tells it whether the panel is open.
@MainActor
final class LivePreview {
    static let shared = LivePreview()
    /// Previews the core runs at once (its PV_SLOTS): every target section of a costume's page shows its own. 2 for
    /// now (owner, 2026-11-08), to see how pages with more previews behave.
    static let maxRunning = 5

    /// A switch for in-game tests: true = always the ReadPixels fallback (the core reads the render texture
    /// back about 20 times a second) instead of drawing the game's Metal texture directly. No setting: change and rebuild.
    static let forceReadback = false
    /// Unity's render textures are stored bottom-up (its OpenGL-like convention on Metal), so the drawing flips them.
    /// Should the in-game picture come out upside down, this is the one constant to change.
    static let textureRowsBottomUp = true

    private(set) var panelVisible = false
    /// The previews running in the core, oldest first, with their handles: the panel's closing stops even those whose
    /// page went away without a viewDidDisappear (the session is gone then).
    private var running: [(session: Weak, handle: Int32)] = []
    private final class Weak { weak var value: LivePreviewSession?; init(_ v: LivePreviewSession) { value = v } }

    func setPanelVisible(_ on: Bool) {
        guard on != panelVisible else { return }
        panelVisible = on
        for r in running { if let s = r.session.value { s.evaluate() } else if !on { Core.previewStop(r.handle) } }
        if !on { running.removeAll() }
    }

    /// `s` starts a preview: with maxRunning running already the core stops the oldest, so its session lets go of
    /// its handle.
    fileprivate func willStart(_ s: LivePreviewSession) {
        running.removeAll { $0.session.value == nil || $0.session.value === s }
        while running.count >= Self.maxRunning {
            let oldest = running.removeFirst()
            oldest.session.value?.replaced()
        }
    }

    fileprivate func started(_ s: LivePreviewSession, handle: Int32) { running.append((Weak(s), handle)) }

    fileprivate func stopped(_ s: LivePreviewSession) { running.removeAll { $0.session.value == nil || $0.session.value === s } }
}

@MainActor
final class LivePreviewSession {
    let rel: String
    /// The mod's target name (log subject, "char000101").
    let name: String
    let target: ModTarget
    private(set) var handle: Int32 = 0
    private(set) var status: PreviewStatus?
    /// Zoom and centre of the full-screen viewer (the core renders that part); 1 and the middle elsewhere.
    private(set) var zoom: CGFloat = 1
    private(set) var center = CGPoint(x: 0.5, y: 0.5)

    /// The skeleton's animations (read once per started preview, when the core has the list).
    private(set) var animations: [PreviewAnimation] = []
    /// The page's choice: nil = the core's default animation, "" = the setup pose.
    private(set) var chosenAnimation: String?
    /// The user paused playback (a scrub pauses the core only while it lasts; this stays the user's intent).
    private(set) var paused = false
    private(set) var scrubbing = false

    private var pageVisible = false
    private var cellPixels: CGSize = .zero
    private var fullPixels: CGSize?
    /// The texture size last asked of the core (start or resize).
    private(set) var requested: CGSize = .zero
    private var listedFor: Int32 = 0
    private var poll: Timer?
    private var resizeWork: DispatchWorkItem?
    private var retryAt: Date?
    private var closed = false
    private var observers: [(owner: () -> AnyObject?, fn: @MainActor (LivePreviewSession) -> Void)] = []
    /// UI log lines written once per started preview (which drawing path the panel uses).
    var loggedPath: Int32 = 0
    /// The Metal path proved unusable for this mod's preview (its texture stayed empty while the game's own read-back
    /// showed content): the views read pixels back from then on, also after a restart of the same session.
    var metalFailed = false

    init(rel: String, name: String, target: ModTarget) {
        self.rel = rel
        self.name = name
        self.target = target
    }

    var isLive: Bool { status?.state == .live }
    var isFullScreen: Bool { fullPixels != nil }
    /// The log's subject for this mod: `<target> '<rel>'`.
    var subject: String { "\(name) '\(rel)'" }

    /// The page's texture shape: a square for a standing character or an NPC, 16:9 for scenes (cutscene, dating,
    /// special illustrations).
    var aspect: CGFloat {
        switch target.type {
        case .standing, .npc: return 1
        default: return 9.0 / 16.0
        }
    }

    // ---- observers (the views and the page; held weakly through `owner`)

    func observe(_ owner: AnyObject, _ fn: @escaping @MainActor (LivePreviewSession) -> Void) {
        observers.removeAll { $0.owner() == nil || $0.owner() === owner }
        observers.append(({ [weak owner] in owner }, fn))
    }

    func unobserve(_ owner: AnyObject) { observers.removeAll { $0.owner() == nil || $0.owner() === owner } }

    private func notify() {
        observers.removeAll { $0.owner() == nil }
        for o in observers { o.fn(self) }
    }

    // ---- inputs

    func setPageVisible(_ on: Bool) {
        pageVisible = on
        if on, status?.state == .stopped { handle = 0 }   // replaced by newer previews meanwhile: start again
        evaluate()
    }

    /// The cell's drawing size in pixels. A size under 16 px (a cell not laid out yet: a new cell for a reloaded row,
    /// a view entering the window) is ignored and the last one kept, so it never stops a running preview.
    func setCellPixels(_ px: CGSize) {
        guard px.width >= 16, px.height >= 16 else { return }
        let p = Self.rounded(px)
        guard p != cellPixels else { return }
        cellPixels = p
        evaluate()
    }

    /// The full-screen viewer appears: the texture goes to its size at once (the viewer shows nothing until a texture
    /// of that size arrives, so the picture never jumps from the cell's fit to the screen's).
    func enterFullScreen(pixels: CGSize) {
        fullPixels = Self.rounded(pixels)
        notify()
        evaluate(immediate: true)
    }

    func updateFullScreen(pixels: CGSize) {
        guard fullPixels != nil else { return }
        let p = Self.rounded(pixels)
        guard p != fullPixels else { return }
        fullPixels = p
        evaluate()
    }

    func exitFullScreen() {
        guard fullPixels != nil else { return }
        fullPixels = nil
        setView(zoom: 1, center: CGPoint(x: 0.5, y: 0.5))
        notify()
        evaluate(immediate: true)
    }

    /// Full screen: the part of the frame the game renders (zoom 1…8, centre in 0…1 of the fitted frame).
    func setView(zoom z: CGFloat, center c: CGPoint) {
        let zz = min(8, max(1, z))
        let lo = 0.5 / zz, hi = 1 - 0.5 / zz
        let cc = CGPoint(x: min(hi, max(lo, c.x)), y: min(hi, max(lo, c.y)))
        guard zz != zoom || cc != center else { return }
        zoom = zz
        center = cc
        if handle != 0 { Core.previewView(handle, zoom: zz, center: cc) }
    }

    // ---- playback (the core applies each on the next frame; the latest request of a kind wins)

    /// The animation playing now ("" = the setup pose), as the core reports it.
    var currentAnimation: String { chosenAnimation ?? status?.animation ?? "" }
    /// Pause, seek and the playhead work (the core resolved the timeline's methods).
    var hasTimeline: Bool { isLive && status?.timeline == true }

    /// Loop `name` from its start ("" = the setup pose); the paused state stays.
    func choose(animation name: String) {
        chosenAnimation = name
        if handle != 0 { Core.previewAnimation(handle, name: name) }
        notify()
        pollSoon()
    }

    func setPaused(_ p: Bool) {
        guard p != paused else { return }
        paused = p
        if handle != 0, !scrubbing { Core.previewPause(handle, p) }
        notify()
        pollSoon()
    }

    /// A drag of the timeline: the core pauses while it lasts (when it was playing) and plays again after.
    func beginScrub() {
        guard !scrubbing else { return }
        scrubbing = true
        if handle != 0, !paused { Core.previewPause(handle, true) }
    }

    func seek(to seconds: Double) {
        if handle != 0 { Core.previewSeek(handle, seconds: max(0, seconds)) }
    }

    func endScrub() {
        guard scrubbing else { return }
        scrubbing = false
        if handle != 0, !paused { Core.previewPause(handle, false) }
    }

    /// The playhead as of the game's last frame (nil: not live, or no timeline in this game build).
    func playhead() -> (time: Double, duration: Double)? {
        guard handle != 0, isLive, let t = Core.previewTime(handle) else { return nil }
        return (t.time, t.duration)
    }

    /// The page goes away for good (another mod, deleted, the page was popped).
    /// Try Again after the game could not draw the mod: the core's preview is stopped and started afresh.
    func retry() {
        guard !closed else { return }
        Core.log(.ui, "preview: \(subject): Try Again")
        stopCore()
        evaluate(immediate: true)
    }

    func close() {
        closed = true
        pageVisible = false
        observers.removeAll()
        stopCore()
    }

    // ---- the core

    private var pixels: CGSize { fullPixels ?? cellPixels }
    private var wantsRunning: Bool {
        !closed && pageVisible && LivePreview.shared.panelVisible && pixels.width >= 16 && pixels.height >= 16
    }

    func evaluate(immediate: Bool = false) {
        guard wantsRunning else { stopCore(); return }
        if handle == 0 { startCore(); return }
        guard requested != pixels else { return }
        if immediate { resizeNow() } else { scheduleResize() }
    }

    fileprivate func replaced() {
        poll?.invalidate()
        poll = nil
        handle = 0
        status = PreviewStatus.stopped
        notify()
    }

    private func startCore() {
        LivePreview.shared.willStart(self)
        resizeWork?.cancel()
        requested = pixels
        handle = Core.previewStart(rel: rel, width: Int(requested.width), height: Int(requested.height))
        LivePreview.shared.started(self, handle: handle)
        loggedPath = 0
        retryAt = nil
        animations = []
        listedFor = 0
        scrubbing = false
        if zoom != 1 || center != CGPoint(x: 0.5, y: 0.5) { Core.previewView(handle, zoom: zoom, center: center) }
        // the session's playback survives a restart (newer previews took over, the panel was closed)
        if let a = chosenAnimation { Core.previewAnimation(handle, name: a) }
        if paused { Core.previewPause(handle, true) }
        status = Core.previewStatus(handle)
        notify()
        schedulePoll(0.2)
        afterPoll()
    }

    private func stopCore() {
        resizeWork?.cancel()
        poll?.invalidate()
        poll = nil
        guard handle != 0 else { return }
        Core.previewStop(handle)
        LivePreview.shared.stopped(self)
        handle = 0
        status = nil
        notify()
    }

    /// While a size animates (rotation, a window resize) the texture follows 250 ms after the last change.
    private func scheduleResize() {
        resizeWork?.cancel()
        let w = DispatchWorkItem { [weak self] in
            MainActor.assumeIsolated { self?.resizeNow() }
        }
        resizeWork = w
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.25, execute: w)
    }

    private func resizeNow() {
        resizeWork?.cancel()
        resizeWork = nil
        guard handle != 0, wantsRunning, requested != pixels else { return }
        requested = pixels
        Core.previewResize(handle, width: Int(requested.width), height: Int(requested.height))
    }

    /// The core applies a playback request on its next frame: read the state again shortly after (the regular poll is
    /// once a second while live).
    private func pollSoon() {
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.1) { [weak self] in
            MainActor.assumeIsolated { if let s = self, s.handle != 0 { s.pollTick() } }
        }
    }

    private func schedulePoll(_ interval: TimeInterval) {
        if let p = poll, p.timeInterval == interval { return }
        poll?.invalidate()
        let t = Timer(timeInterval: interval, repeats: true) { [weak self] _ in
            MainActor.assumeIsolated { self?.pollTick() }
        }
        RunLoop.main.add(t, forMode: .common)
        poll = t
    }

    private func pollTick() {
        guard handle != 0 else { poll?.invalidate(); poll = nil; return }
        let s = Core.previewStatus(handle)
        var changed = s != status
        status = s
        if s?.state == .live, listedFor != handle {   // the list, once per started preview
            listedFor = handle
            let l = Core.previewAnimations(handle)
            if l != animations { animations = l; changed = true }
        }
        if changed { notify() }
        afterPoll()
    }

    /// Polling pace by state; "not ready" is asked again every 2 s.
    private func afterPoll() {
        switch status?.state {
        case .live: schedulePoll(1.0)
        case .building, nil: schedulePoll(0.2)
        case .failed where status?.failure == .notReady:
            if let at = retryAt {
                if Date() >= at, wantsRunning {
                    Core.previewStop(handle)
                    handle = 0
                    startCore()
                }
            } else {
                retryAt = Date().addingTimeInterval(2)
                schedulePoll(0.5)
            }
        case .failed, .stopped:
            poll?.invalidate()
            poll = nil
        }
    }

    /// The core's cap on a side of the texture (it clamps too); scaled down here keeping the aspect.
    #if targetEnvironment(macCatalyst)
    static let maxSide: CGFloat = 4096
    #else
    static let maxSide: CGFloat = 2048
    #endif

    private static func rounded(_ s: CGSize) -> CGSize {
        let m = max(s.width, s.height), k = m > maxSide ? maxSide / m : 1
        return CGSize(width: (s.width * k).rounded(), height: (s.height * k).rounded())
    }
}

extension PreviewStatus {
    /// What a session reads after another page's preview took over.
    static let stopped: PreviewStatus = {
        var c = bd2ml_preview_status_t()
        c.state = Int32(BD2ML_PREVIEW_STOPPED.rawValue)
        return PreviewStatus(c)
    }()
}
