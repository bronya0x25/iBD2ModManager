// OverlayWindow.swift — the in-game overlay.
//
// Two pieces, in two different windows on Unity's UIWindowScene:
//  * The floating toggle button (+ first-run hint) lives in a transparent FloatingButtonLayer that is added to the
//    GAME's own window, above Unity's view.
//  * The panel (blurred backdrop + UIKit content, PanelViewController) lives in our own OverlayWindow (windowLevel .alert + 1), which is
//    made key only while the panel is open; every touch on its transparent root passes through to the game.
//
// Why the button is not in our window: PlayCover's PlayTools (keymapping on, the default) swallows every mouse click
// and re-injects it as a synthetic UITouch into the *key* window, hit-tested there. While the panel is closed the key
// window is the game's, so a button in a second, non-key window never receives a click on PlayCover. Inside the game
// window the synthetic touch hit-tests to the button. On a real iPhone/iPad (plain UIKit touch routing) both layouts
// behave the same.
//
// Toggles: the floating button (draggable, position remembered in manager.db); the keyboard shortcut of Settings › Overlay
// (KeyShortcut, default ⌘⇧M: a UIKeyCommand on our root VC and on the game's root VC, plus a GCKeyboard poll because
// Unity's view may consume key commands first); the three-finger gesture of Settings › Overlay (ToggleGesture, default
// a double tap: a recognizer on the game's window and on ours). Both are rebuilt the moment Settings changes them, and
// both are taken away while Settings records a new shortcut. Esc closes. Nothing here calls into Unity or IL2CPP; all
// mod operations go through ModStore -> core C API.
//
// Bottom toast (OverlayManager.showToast; ModStore.show routes here while the panel is closed): an OverlayToastView in
// the same FloatingButtonLayer, centered above the bottom of the safe area. It lives in the game's window for the same
// reason as the button: on PlayCover only the key window gets clicks, so a toast in our non-key window could not be
// tapped away and the click would reach the game instead. The layer's hit test only answers for its subviews, so the
// toast takes touches inside its own bounds and nowhere else. Messages that arrive before the overlay is installed
// (launch summary, a cold-launch Open-in import) wait and are shown one after another once it is. A message that
// arrives while another one has been up for less than `minToastTime` waits for that long (the newest waiting one wins),
// so e.g. the share sheet's "Mod imported" is not replaced at once by the summary of the unpacking that follows it.
//
// Progress ring: while mods are imported (ModStore.importActivity: Import page, Open-in, unpacking of mods/) or else
// the core's bake pass runs (bd2ml_background, API 12), a ring along the button's border fills clockwise from the top
// (a turning arc while the size of the work is not known yet), then shows full for a moment and fades.
// FloatingButtonLayer polls every second while idle and every 0.4 s while something runs, never while the button is
// hidden or the layer is not in a window. BD2UI_PREVIEW_PROGRESS ("spin" | "0.4" | "import:0.3") fakes the work for
// tools/ui_preview.sh, whose host has no engine.
// Update badge: the same poll shows a small red badge with a down arrow on the button's top-right edge while a newer
// version waits for its update sheet (UpdateCheck.sheetDue). A tap opens the panel, which shows the sheet.
//
// User agreement (API 20): until it is accepted the core holds every mod (bd2ml_agreement_pending). When the overlay
// installs and it is pending, the floating button stays hidden, the first-run hint and the waiting toasts wait, and the
// root view controller presents the agreement (AgreementSheetController: a form sheet that cannot be swiped or tapped
// away), with our window made key as for the panel (PlayTools hands clicks to the key window only). Meanwhile every
// toggle (shortcut, gesture, bd2ui_toggle) brings the sheet back to the front and the panel cannot open. I Agree:
// bd2ml_agreement_accept, the date in `ui.agreement_at`, then the button, the hint and the toasts as after a normal
// install (a failed write keeps the sheet up with a toast in it). Decline quits the game (exit(0), after its log line).
// Later launches find it accepted and install as before.
//
// Update sheet (UpdateCheck.swift, UpdateSheetController): presented by the root view controller like the agreement,
// but only while the panel is open (presentUpdateSheet) and dismissable. While it is up the support prompt waits.
//
// Character button (API 23): while the game shows a character page, a second round button shows beside the floating
// button, in the same FloatingButtonLayer for the same reason. Its costume comes from the character data
// (ModStore.characters, looked up again when it changes). A costume the data does not have keeps the button as a
// stand-in with the id alone: the silhouette, and a tap leads to the mod target of the art on screen. The core reports
// the costume id of the page's art
// (bd2ml_char_page_costume, and bd2ml_char_page_set_callback on the main thread when it changes), registered once at
// ui-ready or at the install. The button has the floating button's size and look (OverlayRoundButton), sits on the side
// facing the middle of the screen with 8 pt between them, follows it while it is dragged and shows only while it does
// (so not while the panel is open, the agreement waits or Settings hides it). It fades in and out. It shows the
// costume's round head icon from the game (CharIcons.head), a person silhouette until the icon is on disk. A tap opens
// the panel at that costume's page on the Characters tab (showCostume), through the same gate as the toggles.
// BD2UI_PREVIEW_CHARPAGE=<costume id> stands in for the page in the preview hosts, which have no engine
// (tools/ui_preview.sh and tools/sim_preview.sh --charpage).
import UIKit
import GameController
import UniformTypeIdentifiers
import CBD2ML

/// The core's character-page callback (API 23): main thread, the costume id on the page or NULL (no character page).
private let charPageCallback: bd2ml_char_page_fn = { id, _ in
    let costume = id.map { String(cString: $0) }
    let deliver = { MainActor.assumeIsolated { OverlayManager.shared.charPageChanged(costume) } }
    if Thread.isMainThread { deliver() } else { DispatchQueue.main.async(execute: deliver) }
}

// MARK: - Window

final class OverlayWindow: UIWindow {
    /// Touches that land on the transparent root view fall through to the windows below (Unity).
    override func hitTest(_ point: CGPoint, with event: UIEvent?) -> UIView? {
        guard let hit = super.hitTest(point, with: event) else { return nil }
        if let root = rootViewController?.view, hit === root { return nil }
        return hit
    }
}

// MARK: - Manager

@MainActor
final class OverlayManager: NSObject, UIGestureRecognizerDelegate, UIDocumentPickerDelegate {
    static let shared = OverlayManager()

    private(set) var window: OverlayWindow?
    private var root: OverlayRootViewController?
    private let buttonLayer = FloatingButtonLayer()
    private(set) var isPanelVisible = false

    private var coreReady = false
    private var coreReadyAt: CFTimeInterval = 0
    private var installGeneration = 0
    private var installAttempts = 0
    private var keyboardTimer: Timer?
    private var hotkeyDown = false
    private var lastToggle: CFTimeInterval = 0
    /// The keyboard shortcut and gesture in force (Settings › Overlay; shortcutChanged / toggleGestureChanged).
    private var shortcut = KeyShortcut.current
    private var gesture = ToggleGesture.current
    /// Settings is recording a new shortcut: the key commands are away and keyboard toggles are ignored.
    private(set) var isRecordingShortcut = false
    /// Keyboard toggles are ignored until then (the chord just recorded may still be held).
    private var keyboardQuietUntil: CFTimeInterval = 0
    private weak var gameWindow: UIWindow?
    private weak var keyCommandHost: UIViewController?
    private var gameKeyCommand: UIKeyCommand?
    private static let gestureName = "bd2ml.toggle"
    private weak var previousKeyWindow: UIWindow?
    private var pickerCompletion: (([URL]) -> Void)?
    /// Toasts that arrived before the overlay existed (shown in order after install).
    private var pendingToasts: [(text: String, icon: ToastIcon?)] = []
    /// A toast waiting until the one on screen has been readable for `minToastTime`.
    private var deferredToast: (text: String, icon: ToastIcon?)?
    private var lastToastAt: CFTimeInterval = -1e9
    private let minToastTime: CFTimeInterval = 2.0
    /// The user agreement waits for an answer (see the file header): set at install, cleared once it is accepted.
    private(set) var isAgreementPending = false
    /// The agreement sheet while it is presented (its navigation controller).
    private weak var agreementSheet: UIViewController?

    /// Delay after the core's ui-ready callback (the Unity engine may not be up yet).
    private let delayAfterCoreReady: TimeInterval = 2.0
    /// With hooks installed the overlay waits until the game initialised its first Spine asset, i.e. until the engine
    /// is certainly up, but no longer than this.
    private let maxWaitForFirstSpine: TimeInterval = 20.0
    /// Fallback when the core never signals (loader disabled / hooks failed): install anyway so the user can see the
    /// log and re-enable the loader.
    private let delayWithoutCore: TimeInterval = 15.0

    // ---- bootstrap entry points (main thread) ----

    func coreDidBecomeReady() {
        guard !coreReady else { return }
        coreReady = true
        coreReadyAt = CACurrentMediaTime()
        Core.log(.ui, "overlay: core ready; installed once the game window is up and the first Spine asset loaded (at most \(Int(maxWaitForFirstSpine)) s)")
        scheduleInstall(after: delayAfterCoreReady)
        ModWatch.shared.coreDidBecomeReady()          // launch summary: the core's own first scan has run
        OpenInImporter.shared.coreDidBecomeReady()    // archives that arrived before the core was up
        CharacterSync.shared.coreDidBecomeReady()     // the Characters tab's data from the game (API 7)
        watchCharPage()                               // the character button (API 23)
    }

    func sceneDidActivate() {
        guard window == nil else {
            reattachGameHooks()   // the game may have replaced its key window / root VC
            if isAgreementPending { presentAgreement(reason: "activation", quiet: true) }
            return
        }
        scheduleInstall(after: coreReady ? delayAfterCoreReady : delayWithoutCore)
    }

    /// The UIApplication if it exists yet. The UI is bootstrapped from the dylib's initializer, before main(); a
    /// main-queue block can in principle run before UIApplicationMain created the app, and `UIApplication.shared`
    /// would trap then.
    static var existingApplication: UIApplication? {
        UIApplication.perform(NSSelectorFromString("sharedApplication"))?.takeUnretainedValue() as? UIApplication
    }

    func bootstrapOnMain() {
        startWatchdog()
        SupportPrompt.shared.start()
        guard let app = OverlayManager.existingApplication else { return }   // scene notifications will follow
        OpenURLHook.install(reason: "bootstrap")
        let active = app.connectedScenes.contains { $0.activationState == .foregroundActive }
        if active { sceneDidActivate() }
    }

    // ---- install ----

    /// Why the last attempt could not install the overlay (the log's reason).
    private var installBlocker = "no attempt yet"
    private var watchdogStarted = false
    /// Seconds after start at which a missing overlay is reported once (W): the log then says why.
    private let watchdogDelay: TimeInterval = 60

    private func startWatchdog() {
        guard !watchdogStarted else { return }
        watchdogStarted = true
        let wait = max(1, watchdogDelay - (CACurrentMediaTime() - BD2UIInfo.startedAt))
        DispatchQueue.main.asyncAfter(deadline: .now() + wait) {
            let m = OverlayManager.shared
            guard m.window == nil else { return }
            let app = OverlayManager.existingApplication
            let scenes = app?.connectedScenes.map { "\($0.activationState.logName)" }.joined(separator: ", ") ?? "no application"
            Core.log(.ui, "overlay: not installed \(Int(m.watchdogDelay)) s after start: \(m.installBlocker) (\(m.installAttempts) attempt(s); "
                     + "core ready \(m.coreReady ? "yes" : "no"); scenes: \(scenes.isEmpty ? "none" : scenes))", level: .warning)
        }
    }

    private func scheduleInstall(after delay: TimeInterval) {
        guard window == nil else { return }
        installGeneration += 1
        let gen = installGeneration
        DispatchQueue.main.asyncAfter(deadline: .now() + delay) {
            let m = OverlayManager.shared
            if gen == m.installGeneration { m.tryInstall(force: false) }
        }
    }

    private func activeScene() -> UIWindowScene? {
        guard let app = OverlayManager.existingApplication else { return nil }
        let scenes = app.connectedScenes.compactMap { $0 as? UIWindowScene }
        return scenes.first { $0.activationState == .foregroundActive } ?? scenes.first { $0.activationState == .foregroundInactive }
    }

    /// The game's key window (Unity's), never ours.
    private func findGameWindow(in scene: UIWindowScene) -> UIWindow? {
        let candidates = scene.windows.filter { !($0 is OverlayWindow) && !$0.isHidden }
        return candidates.first { $0.isKeyWindow } ?? candidates.first { $0.rootViewController != nil }
    }

    /// True while the engine is probably still starting: hooks are in but no Spine asset went through them yet.
    private func engineStillStarting() -> Bool {
        guard coreReady, CACurrentMediaTime() - coreReadyAt < maxWaitForFirstSpine else { return false }
        var s = bd2ml_status_t()
        bd2ml_get_status(&s)
        guard s.hooks_installed else { return false }
        guard let p = bd2ml_seen_assets() else { return false }
        defer { bd2ml_free(p) }
        return p.pointee == 0
    }

    private func tryInstall(force: Bool) {
        guard window == nil else { return }
        if !force && engineStillStarting() {
            scheduleInstall(after: 1.0)
            return
        }
        installAttempts += 1
        guard let scene = activeScene(), let game = findGameWindow(in: scene),
              let gameRoot = game.rootViewController, gameRoot.isViewLoaded,
              game.bounds.width > 1, game.bounds.height > 1 else {
            installBlocker = installBlockReason()
            if installAttempts < 300 {
                scheduleInstall(after: 1.0)
            } else {
                Core.log(.ui, "overlay: not installed after \(installAttempts) attempts: \(installBlocker)", level: .error)
            }
            return
        }
        let w = OverlayWindow(windowScene: scene)
        w.windowLevel = UIWindow.Level(rawValue: UIWindow.Level.alert.rawValue + 1)
        w.backgroundColor = .clear
        let r = OverlayRootViewController()
        w.rootViewController = r
        w.isHidden = false          // visible, but NOT key: the game keeps keyboard/controller focus
        window = w
        root = r
        gameWindow = game
        let agreementPending = Core.agreementPending
        if agreementPending {
            isAgreementPending = true
            buttonLayer.setAgreementPending(true)   // before the layer joins the game window
        }
        buttonLayer.button.addTarget(self, action: #selector(buttonTapped), for: .touchUpInside)
        buttonLayer.characterButton.addTarget(self, action: #selector(characterButtonTapped), for: .touchUpInside)
        watchCharPage()   // when the core never signalled ui-ready, and for the preview's costume
        reattachGameHooks()
        startKeyboardPolling()
        installToggleGesture(on: w)
        Core.log(.ui, String(format: "overlay: installed on scene %@ (game window %@, %dx%d; %.1f s after start)",
                             scene.session.persistentIdentifier, "\(type(of: game))", Int(game.bounds.width), Int(game.bounds.height),
                             CACurrentMediaTime() - BD2UIInfo.startedAt))
        UpdateCheck.shared.overlayInstalled()   // the first check; its sheet waits for the panel (and so for the agreement)
        if agreementPending {
            // next turn: the root view has just joined the window
            DispatchQueue.main.async { MainActor.assumeIsolated { OverlayManager.shared.presentAgreement(reason: "install") } }
            return
        }
        buttonLayer.showFirstRunHintIfNeeded()
        flushPendingToasts()
        SupportPrompt.shared.overlayInstalled()
    }

    /// What keeps the overlay from installing right now, in the log's words.
    private func installBlockReason() -> String {
        guard OverlayManager.existingApplication != nil else { return "no application yet" }
        guard let scene = activeScene() else { return "no active scene" }
        guard let game = findGameWindow(in: scene) else { return "no game window (\(scene.windows.count) window(s) in the scene)" }
        guard let root = game.rootViewController else { return "the game window has no root view controller" }
        guard root.isViewLoaded else { return "the game's root view is not loaded" }
        return "the game window has zero size (\(Int(game.bounds.width))x\(Int(game.bounds.height)))"
    }

    /// Button layer, hotkey and gesture on the game's own window/root VC, so they work while our window is not key.
    private func reattachGameHooks() {
        guard let scene = window?.windowScene ?? activeScene(), let game = findGameWindow(in: scene) else { return }
        if buttonLayer.superview !== game {
            buttonLayer.removeFromSuperview()
            buttonLayer.frame = game.bounds
            buttonLayer.autoresizingMask = [.flexibleWidth, .flexibleHeight]
            game.addSubview(buttonLayer)
        } else {
            game.bringSubviewToFront(buttonLayer)
        }
        if gameWindow !== game || !(game.gestureRecognizers ?? []).contains(where: { $0.name == Self.gestureName }) {
            gameWindow = game
            installToggleGesture(on: game)
        }
        if let host = game.rootViewController, host !== keyCommandHost {
            removeGameKeyCommand()
            keyCommandHost = host
            addGameKeyCommand()
        }
    }

    /// The shortcut's key command (our root VC asks for one on every key event; the game's root VC keeps the one added).
    func makeToggleCommand(action: Selector) -> UIKeyCommand {
        let c = UIKeyCommand(input: shortcut.keyCommandInput, modifierFlags: shortcut.modifiers, action: action)
        if #available(iOS 15.0, *) { c.wantsPriorityOverSystemBehavior = true }
        return c
    }

    private func addGameKeyCommand() {
        guard !isRecordingShortcut, gameKeyCommand == nil, let host = keyCommandHost else { return }
        let c = makeToggleCommand(action: #selector(UIResponder.bd2ml_toggleOverlay(_:)))
        host.addKeyCommand(c)
        gameKeyCommand = c
    }

    private func removeGameKeyCommand() {
        if let c = gameKeyCommand { keyCommandHost?.removeKeyCommand(c) }
        gameKeyCommand = nil
    }

    /// Replaces the toggle recognizer of `w` (also one left by an older build) with the current gesture's.
    private func installToggleGesture(on w: UIWindow) {
        for g in w.gestureRecognizers ?? [] where g.name == Self.gestureName || g.name == "bd2ml.tripletap" {
            w.removeGestureRecognizer(g)
        }
        let g = gesture.makeRecognizer(target: self, action: #selector(handleToggleGesture(_:)))
        g.name = Self.gestureName
        g.cancelsTouchesInView = false
        g.delaysTouchesBegan = false
        g.delaysTouchesEnded = false
        g.delegate = self
        w.addGestureRecognizer(g)
    }

    // ---- Settings › Overlay ----

    /// The keyboard shortcut was changed: the key commands and the poll follow at once. The new chord may still be held
    /// down, so the poll waits for it to be released first.
    func shortcutChanged() {
        shortcut = KeyShortcut.current
        hotkeyDown = true
        removeGameKeyCommand()
        addGameKeyCommand()
    }

    /// The gesture was changed: the recognizers on the game's window and on ours are rebuilt.
    func toggleGestureChanged() {
        gesture = ToggleGesture.current
        if let w = window { installToggleGesture(on: w) }
        if let g = gameWindow { installToggleGesture(on: g) }
    }

    /// Settings records a new shortcut: the key commands go away meanwhile (they would take the press before the
    /// recorder sees it) and keyboard toggles are ignored; afterwards they come back, quiet for a moment.
    func setShortcutRecording(_ on: Bool) {
        guard on != isRecordingShortcut else { return }
        isRecordingShortcut = on
        if on {
            removeGameKeyCommand()
        } else {
            keyboardQuietUntil = CACurrentMediaTime() + 0.6
            hotkeyDown = true
            addGameKeyCommand()
            if isPanelVisible { root?.becomeFirstResponder() }   // the recorder held the focus; our key commands live here
        }
    }

    // ---- toggling ----

    /// All toggle sources funnel through here; a short debounce stops the key command and the keyboard poll from
    /// both firing for the same key press. Keyboard sources are ignored while a shortcut is being recorded.
    func requestToggle(source: String, keyboard: Bool = false) {
        let now = CACurrentMediaTime()
        if keyboard && (isRecordingShortcut || now < keyboardQuietUntil) { return }
        guard now - lastToggle > 0.35 else { return }
        lastToggle = now
        toggle(reason: source)
    }

    /// While the user agreement waits for an answer, every toggle brings its sheet to the front instead.
    func toggle(reason: String = "toggle") {
        if isAgreementPending {
            presentAgreement(reason: reason)
            return
        }
        if let d = dialogOverGame, d.presentingViewController != nil { return }   // answer the dialog first
        isPanelVisible ? hide(reason: reason) : show()
    }

    /// `costume`: opens at that costume's page on the Characters tab (the character button, `showCostume`).
    func show(costume: Costume? = nil) {
        if window == nil { tryInstall(force: true) }
        guard !isAgreementPending else { return }   // the install has just asked for the agreement
        guard let w = window, let r = root, !isPanelVisible else { return }
        isPanelVisible = true
        Core.log(.ui, costume.map { "panel: opened at costume \($0.id) (character button)" } ?? "panel: opened")
        if let scene = w.windowScene {
            previousKeyWindow = scene.windows.first { $0.isKeyWindow && $0 !== w }
        }
        w.makeKey()                 // text fields (search) need a key window; PlayTools routes clicks to the key window
        buttonLayer.setPanelVisible(true)
        r.presentPanel(costume: costume)
        ModStore.shared.panelDidAppear()
        UpdateCheck.shared.panelOpened()      // before the support prompt: a dialog waits while the update sheet is up
        SupportPrompt.shared.panelOpened()
    }

    func hide(reason: String = "unspecified") {
        guard let r = root, isPanelVisible else { return }
        isPanelVisible = false
        Core.log(.ui, "panel: closed (\(reason))")
        setShortcutRecording(false)
        r.view.endEditing(true)
        var top: UIViewController? = r.presentedViewController
        while let next = top?.presentedViewController { top = next }
        if let picker = top as? UIDocumentPickerViewController { picker.dismiss(animated: false) }
        pickerCompletion = nil
        r.dismissPanel()
        buttonLayer.setPanelVisible(false)
        ModStore.shared.panelDidDisappear()
        if let prev = previousKeyWindow ?? gameWindow { prev.makeKey() }   // hand keyboard focus back to the game
        previousKeyWindow = nil
    }

    // ---- bottom toast (see the file header) ----

    /// Shows `text` over the game for a few seconds (tap to dismiss). While the panel is open it goes to the panel's
    /// own toast instead; before the overlay exists it waits (at most three, oldest dropped).
    func showToast(_ text: String, icon: ToastIcon? = nil) {
        if isPanelVisible {
            ModStore.shared.showInPanel(text)
            return
        }
        if window != nil && buttonLayer.window == nil { reattachGameHooks() }
        // under the agreement sheet a toast could not be read: it waits for the answer like one before the install
        guard window != nil, buttonLayer.window != nil, !isAgreementPending else {
            if !pendingToasts.contains(where: { $0.text == text }) { pendingToasts.append((text, icon)) }
            if pendingToasts.count > 3 { pendingToasts.removeFirst() }
            return
        }
        let wait = lastToastAt + minToastTime - CACurrentMediaTime()
        if wait > 0 && buttonLayer.isShowingToast {
            let scheduled = deferredToast != nil
            deferredToast = (text, icon)
            if !scheduled {
                DispatchQueue.main.asyncAfter(deadline: .now() + wait) {
                    MainActor.assumeIsolated {
                        let m = OverlayManager.shared
                        guard let t = m.deferredToast else { return }
                        m.deferredToast = nil
                        m.showToast(t.text, icon: t.icon)
                    }
                }
            }
            return
        }
        lastToastAt = CACurrentMediaTime()
        buttonLayer.showToast(text, icon: icon)
    }

    private func flushPendingToasts() {
        let queued = pendingToasts
        pendingToasts = []
        for (i, t) in queued.enumerated() {
            let delay = 0.8 + Double(i) * (FloatingButtonLayer.toastDuration + 0.4)
            DispatchQueue.main.asyncAfter(deadline: .now() + delay) {
                MainActor.assumeIsolated { OverlayManager.shared.showToast(t.text, icon: t.icon) }
            }
        }
    }

    func setFloatingButtonHidden(_ hidden: Bool) {
        buttonLayer.updateButtonVisibility(preferenceHidden: hidden)
    }

    func resetButtonPosition() {
        buttonLayer.resetButtonPosition()
    }

    /// The language changed: the button's accessibility label follows (the panel rebuilds itself).
    func languageChanged() {
        buttonLayer.button.accessibilityLabel = L.modManager.s
    }

    @objc private func buttonTapped() {
        buttonLayer.dismissHint()
        requestToggle(source: "button")
    }

    // ---- the game's character page (see the file header) ----

    /// BD2UI_PREVIEW_CHARPAGE, read once: a costume id treated as the game's character page (nil = the core's answer).
    private static let charPagePreview: String? = {
        guard let v = ProcessInfo.processInfo.environment["BD2UI_PREVIEW_CHARPAGE"]?
            .trimmingCharacters(in: .whitespaces), !v.isEmpty else { return nil }
        return v
    }()
    /// The costume id on the game's character page (nil = no character page on screen).
    private var charPageId: String?
    private var charPageWatched = false
    /// The last id that was not in the character data (its log line is written once).
    private var charPageUnknown: String?

    /// Once, at ui-ready or at the install, whichever comes first: the core's callback (or the preview's costume), the
    /// page that may already be open, and the character data's changes.
    private func watchCharPage() {
        guard !charPageWatched else { return }
        charPageWatched = true
        ModStore.shared.observe(self) { c in
            let m = OverlayManager.shared
            if c.contains(.characters) { m.updateCharacterButton() }
            if c.contains(.icons) { m.buttonLayer.characterIconsArrived() }
        }
        if let id = Self.charPagePreview {
            Core.log(.ui, "overlay: costume \(id) stands in for the game's character page (BD2UI_PREVIEW_CHARPAGE)")
            charPageChanged(id)
            return
        }
        bd2ml_char_page_set_callback(charPageCallback, nil)
        var buf = [CChar](repeating: 0, count: 8)
        let n = buf.count
        charPageChanged(bd2ml_char_page_costume(&buf, n) ? String(cString: buf) : nil)
    }

    fileprivate func charPageChanged(_ id: String?) {
        charPageId = id
        updateCharacterButton()
    }

    /// The character button shows the page's costume. For a costume the character data does not have, a stand-in
    /// with the id alone keeps the button: it shows the silhouette and leads to the mod target of the art on screen
    /// (`PanelViewController.showCostume`). One log line per such id.
    private func updateCharacterButton() {
        var c = charPageId.flatMap { ModStore.shared.characters.character(costumeId: $0) }
        if let id = charPageId, c == nil {
            if id != charPageUnknown {
                charPageUnknown = id
                Core.log(.ui, "character button: costume \(id) on the game's character page is not in the character data (\(ModStore.shared.characters.characters.count) costumes); the button leads to its mod target char\(id)", level: .warning)
            }
            c = Costume(ids: [id], character: "char" + id, costume: id, characterNames: [:], costumeNames: [:],
                        standing: true, cutscene: false, grade: nil, element: nil, characterId: nil, icon: nil, portrait: nil)
        }
        buttonLayer.setCharacter(c)
    }

    @objc private func characterButtonTapped() {
        buttonLayer.dismissHint()
        guard let c = buttonLayer.characterButton.costume else { return }
        showCostume(c)
    }

    /// Opens the panel at costume `c`'s page on the Characters tab, through the toggles' gate (`requestToggle`,
    /// `toggle`): the same debounce, the agreement sheet instead while it waits, nothing while a dialog over the game
    /// waits.
    func showCostume(_ c: Costume) {
        let now = CACurrentMediaTime()
        guard now - lastToggle > 0.35 else { return }
        lastToggle = now
        if isAgreementPending {
            presentAgreement(reason: "character button")
            return
        }
        if let d = dialogOverGame, d.presentingViewController != nil { return }   // answer the dialog first
        show(costume: c)
    }

    @objc private func handleToggleGesture(_ g: UIGestureRecognizer) {
        if g.state == .ended { requestToggle(source: "gesture") }
    }

    nonisolated func gestureRecognizer(_ gestureRecognizer: UIGestureRecognizer,
                                       shouldRecognizeSimultaneouslyWith otherGestureRecognizer: UIGestureRecognizer) -> Bool {
        true
    }

    // ---- the shortcut via GCKeyboard (works even when Unity's view swallows key commands) ----

    private func startKeyboardPolling() {
        guard keyboardTimer == nil else { return }
        let t = Timer(timeInterval: 1.0 / 15.0, repeats: true) { _ in
            MainActor.assumeIsolated { OverlayManager.shared.pollKeyboard() }
        }
        RunLoop.main.add(t, forMode: .common)
        keyboardTimer = t
    }

    private func pollKeyboard() {
        guard let kb = GCKeyboard.coalesced?.keyboardInput else { hotkeyDown = false; return }
        let down = shortcut.isHeld(on: kb)
        if down && !hotkeyDown { requestToggle(source: "gckeyboard", keyboard: true) }
        hotkeyDown = down
    }

    // ---- one-off dialogs (the support prompt) ----

    /// A dialog shown while the panel was closed, until it is answered.
    private weak var dialogOverGame: UIViewController?

    /// Presents a one-off dialog on top of whatever the overlay shows. With the panel closed our window becomes key
    /// first, as for the agreement (PlayTools hands clicks to the key window only), and `dialogFinished` hands the focus
    /// back to the game. False when it cannot show now (no overlay yet, the agreement waits, another dialog is up).
    func presentDialog(_ vc: UIViewController) -> Bool {
        guard !isAgreementPending, let w = window, let r = root else { return false }
        var presenter: UIViewController = r
        while let p = presenter.presentedViewController, !p.isBeingDismissed { presenter = p }
        if presenter is ConfirmationController || presenter === updateSheet { return false }
        if !isPanelVisible {
            if !w.isKeyWindow {
                if previousKeyWindow == nil, let scene = w.windowScene {
                    previousKeyWindow = scene.windows.first { $0.isKeyWindow && $0 !== w }
                }
                w.makeKey()
            }
            dialogOverGame = vc
        }
        presenter.present(vc, animated: true)
        return true
    }

    /// The one-off dialog was answered: with the panel closed, the keyboard focus goes back to the game.
    func dialogFinished() {
        dialogOverGame = nil
        guard !isPanelVisible, !isAgreementPending else { return }
        if let prev = previousKeyWindow ?? gameWindow { prev.makeKey() }
        previousKeyWindow = nil
    }

    // ---- the update sheet (UpdateCheck) ----

    /// The update sheet while it is presented (its navigation controller).
    private weak var updateSheet: UIViewController?

    /// Presents the update sheet over the open panel, never over the game: our window is key while the panel is open.
    /// False when it cannot show now (the panel is closed, the agreement waits, a dialog, picker or share sheet is up);
    /// it then waits for the next opening. Closing the panel dismisses it with every other presented controller.
    func presentUpdateSheet(_ sheet: UIViewController) -> Bool {
        guard isPanelVisible, !isAgreementPending, let r = root else { return false }
        if let p = r.presentedViewController, !p.isBeingDismissed { return false }
        r.present(sheet, animated: true)
        updateSheet = sheet
        return true
    }

    // ---- user agreement (see the file header) ----

    /// Presents the agreement sheet, or brings it back to the front. Our window becomes key, as for the panel (`show`):
    /// PlayTools hands clicks to the key window only, and the shortcut's key commands live on our root view controller.
    private func presentAgreement(reason: String, quiet: Bool = false) {
        guard isAgreementPending, let w = window, let r = root else { return }
        if !w.isKeyWindow {
            if previousKeyWindow == nil, let scene = w.windowScene {
                previousKeyWindow = scene.windows.first { $0.isKeyWindow && $0 !== w }
            }
            w.makeKey()
        }
        if let s = agreementSheet, s.presentingViewController != nil, !s.isBeingDismissed {
            if !quiet { Core.log(.ui, "agreement: brought to the front (\(reason))") }
            UIAccessibility.post(notification: .screenChanged, argument: s.view)
            return
        }
        let sheet = AgreementSheetController.make(
            accept: { OverlayManager.shared.agreementAccepted() },
            decline: { OverlayManager.shared.agreementDeclined() })
        var presenter: UIViewController = r
        while let p = presenter.presentedViewController, !p.isBeingDismissed { presenter = p }
        presenter.present(sheet, animated: true)
        agreementSheet = sheet
        Core.log(.ui, "agreement: shown (\(reason)); the panel and the floating button wait for the answer")
    }

    /// I Agree: false when the core could not store it (the sheet stays up and says so).
    private func agreementAccepted() -> Bool {
        guard Core.acceptAgreement() else {
            Core.log(.ui, "agreement: could not be stored (manager.db refused the write); mods stay held, the sheet stays up",
                     level: .warning)
            return false
        }
        Agreement.recordAcceptance()
        Core.log(.ui, "agreement: accepted")
        isAgreementPending = false
        let sheet = agreementSheet
        agreementSheet = nil
        guard let s = sheet, s.presentingViewController != nil else {
            agreementFinished()
            return true
        }
        s.dismiss(animated: true) { MainActor.assumeIsolated { OverlayManager.shared.agreementFinished() } }
        return true
    }

    /// After the acceptance: what a normal install shows (button, first-run hint, the toasts that waited), and the
    /// keyboard focus back to the game.
    private func agreementFinished() {
        buttonLayer.setAgreementPending(false)
        if !isPanelVisible {   // a toggle may have opened the panel while the sheet slid away
            if let prev = previousKeyWindow ?? gameWindow { prev.makeKey() }
            previousKeyWindow = nil
        }
        buttonLayer.showFirstRunHintIfNeeded()
        flushPendingToasts()
    }

    /// Decline: the modded game does not run without the agreement. Core.log writes its
    /// line before it returns (bd2ml_log_area opens, writes and closes the file), so the game can end at once.
    private func agreementDeclined() {
        Core.log(.ui, "agreement: declined; closing the game", level: .warning)
        exit(0)
    }

    // ---- document picker (Import tab) ----

    /// `startIn`: the folder the picker shows first (nil: wherever the system last left it).
    func presentDocumentPicker(types: [UTType], asCopy: Bool, startIn: URL? = nil, completion: @escaping ([URL]) -> Void) {
        guard let r = root else { return }
        let picker = UIDocumentPickerViewController(forOpeningContentTypes: types, asCopy: asCopy)
        picker.allowsMultipleSelection = true
        if let d = startIn { picker.directoryURL = d }
        picker.delegate = self
        pickerCompletion = completion
        var presenter: UIViewController = r
        while let p = presenter.presentedViewController { presenter = p }
        presenter.present(picker, animated: true)
    }

    // ---- share sheet (Settings › Export Diagnostics) ----

    /// The system share sheet for `items`, presented like the document picker (above the panel); on iPad and the Mac a
    /// popover from `sourceRect` in `sourceView` (the panel's centre without one).
    func presentShareSheet(_ items: [Any], sourceView: UIView?, sourceRect: CGRect) {
        guard let r = root else { return }
        let sheet = UIActivityViewController(activityItems: items, applicationActivities: nil)
        if let pop = sheet.popoverPresentationController {
            if let v = sourceView {
                pop.sourceView = v
                pop.sourceRect = sourceRect
            } else {
                pop.sourceView = r.view
                pop.sourceRect = CGRect(x: r.view.bounds.midX, y: r.view.bounds.midY, width: 1, height: 1)
                pop.permittedArrowDirections = []
            }
        }
        var presenter: UIViewController = r
        while let p = presenter.presentedViewController { presenter = p }
        presenter.present(sheet, animated: true)
    }

    nonisolated func documentPicker(_ controller: UIDocumentPickerViewController, didPickDocumentsAt urls: [URL]) {
        MainActor.assumeIsolated {
            let c = pickerCompletion
            pickerCompletion = nil
            c?(urls)
        }
    }

    nonisolated func documentPickerWasCancelled(_ controller: UIDocumentPickerViewController) {
        MainActor.assumeIsolated { pickerCompletion = nil }
    }
}

extension UIResponder {
    /// Target of the shortcut's key command added to the game's root view controller. Defined on UIResponder so
    /// whichever responder is first in the chain can handle it.
    @objc func bd2ml_toggleOverlay(_ sender: Any?) {
        OverlayManager.shared.requestToggle(source: "keycommand", keyboard: true)
    }
}

// MARK: - Root view controller (panel container)

final class OverlayRootViewController: UIViewController {
    private let backdrop = UIVisualEffectView(effect: nil)
    private let dim = UIView()
    private static let backdropEffect = UIBlurEffect(style: .systemUltraThinMaterialDark)
    private let panelContainer = UIView()
    private var panel: PanelViewController?

    override func loadView() {
        let v = UIView()
        v.backgroundColor = .clear
        view = v
    }

    override func viewDidLoad() {
        super.viewDidLoad()
        dim.backgroundColor = UIColor.black.withAlphaComponent(0.25)
        dim.alpha = 0
        dim.isUserInteractionEnabled = false
        dim.autoresizingMask = [.flexibleWidth, .flexibleHeight]
        backdrop.contentView.addSubview(dim)
        backdrop.isHidden = true
        backdrop.addGestureRecognizer(UITapGestureRecognizer(target: self, action: #selector(backdropTapped(_:))))
        view.addSubview(backdrop)

        panelContainer.isHidden = true
        panelContainer.alpha = 0
        view.addSubview(panelContainer)   // the panel draws its card, the card's shadow and the dock under it itself
    }

    /// None while Settings records a shortcut: the recorder must see every press, Escape included.
    override var keyCommands: [UIKeyCommand]? {
        let m = OverlayManager.shared
        guard !m.isRecordingShortcut else { return [] }
        return [m.makeToggleCommand(action: #selector(toggleFromKey)),
                UIKeyCommand(input: UIKeyCommand.inputEscape, modifierFlags: [], action: #selector(closeFromKey))]
    }

    override var canBecomeFirstResponder: Bool { true }

    @objc private func toggleFromKey() { OverlayManager.shared.requestToggle(source: "keycommand-overlay", keyboard: true) }
    @objc private func closeFromKey() { if OverlayManager.shared.isPanelVisible { OverlayManager.shared.hide(reason: "escape") } }
    @objc private func backdropTapped(_ g: UITapGestureRecognizer) {
        let p = g.location(in: view)
        OverlayManager.shared.hide(reason: String(format: "backdrop tap at (%.0f,%.0f)", p.x, p.y))
    }

    // ---- layout ----

    override func viewDidLayoutSubviews() {
        super.viewDidLayoutSubviews()
        backdrop.frame = view.bounds
        dim.frame = backdrop.bounds
        let frame = panelFrame()
        panelContainer.frame = frame
        panel?.view.frame = panelContainer.bounds
    }

    /// The panel: centred in the safe area with 8 pt around it, at most 880 pt wide. In portrait (an iPhone held
    /// upright, a portrait iPad) it takes the whole height, so a page shows as much as it can without scrolling.
    /// Otherwise (landscape, a wide Mac window) it stops at 720 pt.
    private func panelFrame() -> CGRect {
        let area = view.bounds.inset(by: view.safeAreaInsets).insetBy(dx: 8, dy: 8)
        let w = min(area.width, 880)
        let h = area.height > area.width ? area.height : min(area.height, 720)
        return CGRect(x: area.midX - w / 2, y: area.midY - h / 2, width: w, height: h).integral
    }

    // ---- panel ----

    private func ensurePanel() -> PanelViewController {
        if let p = panel { return p }
        let p = PanelViewController()
        addChild(p)
        // Compact width: the tab bar controller then uses the classic bottom tab bar inside the panel. In regular
        // width, iPadOS 18+ (modern SDK) floats the tabs at the top and Mac Catalyst may move them into the window's
        // toolbar, which the game window does not have.
        setOverrideTraitCollection(UITraitCollection(horizontalSizeClass: .compact), forChild: p)
        panelContainer.addSubview(p.view)
        p.view.frame = panelContainer.bounds
        p.didMove(toParent: self)
        panel = p
        return p
    }

    /// `costume`: at that costume's page on the Characters tab instead of where the panel was.
    func presentPanel(costume: Costume? = nil) {
        let p = ensurePanel()
        p.panelWillAppear()
        if let c = costume { p.showCostume(c) }
        view.setNeedsLayout()
        view.layoutIfNeeded()
        backdrop.isHidden = false
        panelContainer.isHidden = false
        panelContainer.transform = CGAffineTransform(scaleX: 0.96, y: 0.96)
        UIView.animate(withDuration: 0.18, delay: 0, options: [.curveEaseOut, .allowUserInteraction]) {
            self.backdrop.effect = OverlayRootViewController.backdropEffect
            self.dim.alpha = 1
            self.panelContainer.alpha = 1
            self.panelContainer.transform = .identity
        }
        becomeFirstResponder()
    }

    func dismissPanel() {
        // Alerts (confirmations) are presented by this view controller; they must not outlive the panel.
        if let p = presentedViewController, !p.isBeingDismissed { p.dismiss(animated: false) }
        panel?.panelDidHide()
        UIView.animate(withDuration: 0.15, delay: 0, options: [.curveEaseIn]) {
            self.backdrop.effect = nil
            self.dim.alpha = 0
            self.panelContainer.alpha = 0
            self.panelContainer.transform = CGAffineTransform(scaleX: 0.97, y: 0.97)
        } completion: { _ in
            if !OverlayManager.shared.isPanelVisible {
                self.backdrop.isHidden = true
                self.panelContainer.isHidden = true
                self.panelContainer.transform = .identity
            }
        }
        resignFirstResponder()
    }
}

// MARK: - User agreement sheet

/// The first-launch agreement (see the file header): the title bar, the agreement (AgreementView, the same view as
/// Settings › About › User Agreement) and under it I Agree (filled) above Decline (plain), side by side when the height
/// is compact (a phone in landscape). No Cancel; it cannot be swiped or tapped away. A failed acceptance shows its
/// toast here, above the buttons: the overlay's bottom toast would be under the sheet.
final class AgreementSheetController: UIViewController {
    private let accept: @MainActor () -> Bool
    private let decline: @MainActor () -> Void
    private let content = AgreementView(accepted: nil)
    private let tray = UIView()
    private let buttons = UIStackView()
    private let agreeButton = FilledButton()
    private let declineButton = UIButton(type: .system)
    private let toast = ToastView()
    private var toastTimer: Timer?
    /// An answer was given: the buttons do nothing more while the sheet goes away or the game ends.
    private var answered = false

    /// The sheet as it is presented: in a navigation controller (the title bar), as a form sheet, i.e. a card on
    /// iPad and the Mac and the whole screen on a phone in landscape.
    static func make(accept: @escaping @MainActor () -> Bool, decline: @escaping @MainActor () -> Void) -> UIViewController {
        let vc = AgreementSheetController(accept: accept, decline: decline)
        let nav = UINavigationController(rootViewController: vc)
        BarStyle.apply(to: nav)
        nav.modalPresentationStyle = .formSheet
        nav.preferredContentSize = CGSize(width: 540, height: 620)
        nav.isModalInPresentation = true
        return nav
    }

    private init(accept: @escaping @MainActor () -> Bool, decline: @escaping @MainActor () -> Void) {
        self.accept = accept
        self.decline = decline
        super.init(nibName: nil, bundle: nil)
        title = L.userAgreement.s
        isModalInPresentation = true
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    override func viewDidLoad() {
        super.viewDidLoad()
        view.backgroundColor = .systemBackground
        navigationItem.largeTitleDisplayMode = .never
        content.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(content)

        tray.backgroundColor = .systemBackground
        tray.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(tray)
        let line = UIView()
        line.backgroundColor = .separator
        line.translatesAutoresizingMaskIntoConstraints = false
        tray.addSubview(line)

        agreeButton.setTitle(L.iAgree.s, for: .normal)
        agreeButton.accessibilityLabel = L.iAgree.s
        agreeButton.addTarget(self, action: #selector(agreeTapped), for: .touchUpInside)
        declineButton.setTitle(L.decline.s, for: .normal)
        declineButton.accessibilityLabel = L.decline.s
        declineButton.titleLabel?.font = .preferredFont(forTextStyle: .body)
        declineButton.titleLabel?.adjustsFontForContentSizeCategory = true
        declineButton.addTarget(self, action: #selector(declineTapped), for: .touchUpInside)
        declineButton.heightAnchor.constraint(greaterThanOrEqualToConstant: 44).isActive = true
        buttons.translatesAutoresizingMaskIntoConstraints = false
        tray.addSubview(buttons)
        arrangeButtons()

        toast.alpha = 0
        toast.isHidden = true
        view.addSubview(toast)

        let width = buttons.widthAnchor.constraint(equalToConstant: 400)
        width.priority = .defaultHigh
        NSLayoutConstraint.activate([
            content.topAnchor.constraint(equalTo: view.topAnchor),
            content.leadingAnchor.constraint(equalTo: view.leadingAnchor),
            content.trailingAnchor.constraint(equalTo: view.trailingAnchor),
            content.bottomAnchor.constraint(equalTo: tray.topAnchor),
            tray.leadingAnchor.constraint(equalTo: view.leadingAnchor),
            tray.trailingAnchor.constraint(equalTo: view.trailingAnchor),
            tray.bottomAnchor.constraint(equalTo: view.bottomAnchor),
            line.topAnchor.constraint(equalTo: tray.topAnchor),
            line.leadingAnchor.constraint(equalTo: tray.leadingAnchor),
            line.trailingAnchor.constraint(equalTo: tray.trailingAnchor),
            line.heightAnchor.constraint(equalToConstant: 1 / max(1, traitCollection.displayScale)),
            buttons.topAnchor.constraint(equalTo: tray.topAnchor, constant: 14),
            buttons.bottomAnchor.constraint(equalTo: tray.safeAreaLayoutGuide.bottomAnchor, constant: -14),
            buttons.centerXAnchor.constraint(equalTo: tray.centerXAnchor),
            buttons.leadingAnchor.constraint(greaterThanOrEqualTo: tray.safeAreaLayoutGuide.leadingAnchor, constant: 20),
            buttons.trailingAnchor.constraint(lessThanOrEqualTo: tray.safeAreaLayoutGuide.trailingAnchor, constant: -20),
            width,
        ])
    }

    /// I Agree above Decline; side by side (Decline first) when the height is compact.
    private func arrangeButtons() {
        let compact = traitCollection.verticalSizeClass == .compact
        let order: [UIView] = compact ? [declineButton, agreeButton] : [agreeButton, declineButton]
        guard buttons.arrangedSubviews != order else { return }
        buttons.arrangedSubviews.forEach { buttons.removeArrangedSubview($0); $0.removeFromSuperview() }
        order.forEach { buttons.addArrangedSubview($0) }
        buttons.axis = compact ? .horizontal : .vertical
        buttons.distribution = compact ? .fillEqually : .fill
        buttons.alignment = .fill
        buttons.spacing = compact ? 12 : 6
    }

    override func traitCollectionDidChange(_ previous: UITraitCollection?) {
        super.traitCollectionDidChange(previous)
        if previous?.verticalSizeClass != traitCollection.verticalSizeClass { arrangeButtons() }
    }

    override func viewDidLayoutSubviews() {
        super.viewDidLayoutSubviews()
        if !toast.isHidden { toast.layout(in: view.bounds, bottom: tray.frame.minY - 12) }
    }

    // ---- answers ----

    @objc private func agreeTapped() {
        guard !answered else { return }
        if accept() {
            answered = true
        } else {
            Haptics.warning()
            showToast(L.toastAgreementNotSaved.s)
        }
    }

    @objc private func declineTapped() {
        guard !answered else { return }
        answered = true
        decline()
    }

    // ---- toast ----

    private func showToast(_ text: String) {
        toast.text = text
        view.bringSubviewToFront(toast)
        toast.layout(in: view.bounds, bottom: tray.frame.minY - 12)
        if toast.isHidden {
            toast.isHidden = false
            toast.alpha = 0
            toast.transform = CGAffineTransform(translationX: 0, y: 12)
        }
        // also when a fade-out is under way (a second failed attempt)
        UIView.animate(withDuration: 0.25, delay: 0, options: [.curveEaseOut, .beginFromCurrentState]) {
            self.toast.alpha = 1
            self.toast.transform = .identity
        }
        UIAccessibility.post(notification: .announcement, argument: text)
        toastTimer?.invalidate()
        let t = Timer(timeInterval: 3.5, repeats: false) { [weak self] _ in
            MainActor.assumeIsolated { self?.hideToast() }
        }
        RunLoop.main.add(t, forMode: .common)
        toastTimer = t
    }

    private func hideToast() {
        toastTimer?.invalidate()
        toastTimer = nil
        UIView.animate(withDuration: 0.2, animations: { self.toast.alpha = 0 }) { _ in
            if self.toast.alpha == 0 { self.toast.isHidden = true }
        }
    }

    // ---- keyboard ----

    /// First responder, so the shortcut's key command (on the root view controller, up the responder chain) still
    /// reaches the overlay while the sheet is up; there is nothing to cancel, so Escape does nothing.
    override var canBecomeFirstResponder: Bool { true }

    override func viewDidAppear(_ animated: Bool) {
        super.viewDidAppear(animated)
        becomeFirstResponder()
    }
}

/// The agreement sheet's prominent button: bold white text on the tint colour in a rounded rectangle, drawn here rather
/// than with UIButton.Configuration so it looks the same in the legacy sdk-14 mode PlayCover forces (see CapsuleButton).
final class FilledButton: UIButton {
    override init(frame: CGRect) {
        super.init(frame: frame)
        titleLabel?.font = .preferredFont(forTextStyle: .headline)
        titleLabel?.adjustsFontForContentSizeCategory = true
        titleLabel?.adjustsFontSizeToFitWidth = true
        titleLabel?.minimumScaleFactor = 0.7
        setTitleColor(.white, for: .normal)
        setTitleColor(UIColor.white.withAlphaComponent(0.75), for: .highlighted)
        setTitleColor(.secondaryLabel, for: .disabled)
        layer.cornerRadius = 12
        layer.cornerCurve = .continuous
        heightAnchor.constraint(greaterThanOrEqualToConstant: 50).isActive = true
        updateBackground()
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    override var isHighlighted: Bool { didSet { updateBackground() } }
    override var isEnabled: Bool { didSet { updateBackground() } }

    override func tintColorDidChange() {
        super.tintColorDidChange()
        updateBackground()
    }

    override func traitCollectionDidChange(_ previous: UITraitCollection?) {
        super.traitCollectionDidChange(previous)
        updateBackground()
    }

    /// The tint as an active window draws it: in an inactive Mac window the accent turns a translucent white, and the
    /// white title would vanish on it.
    private func updateBackground() {
        guard isEnabled else { backgroundColor = .tertiarySystemFill; return }
        let active = UITraitCollection(traitsFrom: [traitCollection, UITraitCollection(activeAppearance: .active)])
        backgroundColor = tintColor.resolvedColor(with: active).withAlphaComponent(isHighlighted ? 0.8 : 1)
    }
}

// MARK: - Floating button layer (lives in the game's window)

/// Transparent, full-size layer added to the game window. Only the buttons and the toast are hit-testable; everything
/// else falls through to Unity's view underneath.
final class FloatingButtonLayer: UIView {
    let button = FloatingButton()
    /// Beside the button while the game shows a character page (see the file header).
    let characterButton = CharacterButton()
    /// The character button is shown or fading in.
    private var characterShown = false
    /// The character button sits left of the button (a change of side slides it over).
    private var characterOnLeft = false
    private var hint: UILabel?
    private var panelVisible = false
    /// The user agreement waits for an answer: the button stays hidden (OverlayManager.presentAgreement).
    private var agreementPending = false
    private var toast: OverlayToastView?
    private var toastTimer: Timer?
    /// Seconds a bottom toast stays up.
    static let toastDuration: TimeInterval = 3.0
    /// Polls the core's background work for the button's progress ring (see the file header).
    private var activityTimer: Timer?
    private var activityInterval: TimeInterval = 0
    /// BD2UI_PREVIEW_PROGRESS, read once: fixed work shown instead of the real one (nil = poll ModStore and the core).
    private let preview = FloatingButtonLayer.previewFromEnvironment()

    private static var preferenceHidden: Bool { Prefs.bool(UIPrefs.hideButton, default: false) }

    init() {
        super.init(frame: .zero)
        backgroundColor = .clear
        isOpaque = false
        button.onDragEnded = { [weak self] in self?.saveButtonPosition() }
        button.onDragMoved = { [weak self] in self?.placeCharacterButton() }
        characterButton.isHidden = true
        characterButton.alpha = 0
        characterButton.isUserInteractionEnabled = false
        addSubview(characterButton)   // under the button, which may pass over it while dragged
        addSubview(button)
        updateButtonVisibility(preferenceHidden: FloatingButtonLayer.preferenceHidden)
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    deinit {
        activityTimer?.invalidate()
    }

    override func hitTest(_ point: CGPoint, with event: UIEvent?) -> UIView? {
        guard let hit = super.hitTest(point, with: event), hit !== self else { return nil }
        return hit
    }

    override func didMoveToWindow() {
        super.didMoveToWindow()
        updateActivityPolling()
    }

    override func layoutSubviews() {
        super.layoutSubviews()
        if !button.isDragging { placeButton() }
        placeCharacterButton()
        if let h = hint { positionHint(h) }
        if let t = toast { positionToast(t) }
    }

    func setPanelVisible(_ visible: Bool) {
        panelVisible = visible
        updateButtonVisibility(preferenceHidden: FloatingButtonLayer.preferenceHidden)
        if visible {
            dismissHint()
            dismissToast(animated: false)   // the panel shows its own toast
        }
    }

    func updateButtonVisibility(preferenceHidden: Bool) {
        button.isHidden = preferenceHidden || panelVisible || agreementPending
        updateActivityPolling()
        updateCharacterButton()
    }

    func setAgreementPending(_ pending: Bool) {
        agreementPending = pending
        if pending {
            dismissHint()
            dismissToast(animated: false)
        }
        updateButtonVisibility(preferenceHidden: FloatingButtonLayer.preferenceHidden)
    }

    // ---- character button (see the file header) ----

    /// The costume of the game's character page when it is in the character data (nil = none).
    func setCharacter(_ c: Costume?) {
        characterButton.setCostume(c)
        updateCharacterButton()
    }

    /// Icons arrived from the game (`.icons`): the character button's head icon may be among them.
    func characterIconsArrived() {
        characterButton.iconsArrived()
    }

    /// Shows the character button while there is a costume and the button is visible, else hides it. Both ways it
    /// fades and scales in 0.2 s.
    private func updateCharacterButton() {
        let b = characterButton
        let on = b.costume != nil && !button.isHidden
        if on { b.requestHead() }
        guard on != characterShown else { return }
        characterShown = on
        b.isUserInteractionEnabled = on
        if on {
            placeCharacterButton()
            if b.isHidden {
                b.isHidden = false
                b.alpha = 0
                b.transform = CGAffineTransform(scaleX: 0.6, y: 0.6)
            }
        }
        UIView.animate(withDuration: 0.2, delay: 0, options: [.curveEaseOut, .beginFromCurrentState, .allowUserInteraction],
                       animations: {
            b.alpha = on ? OverlayRoundButton.restAlpha : 0
            b.transform = on ? .identity : CGAffineTransform(scaleX: 0.6, y: 0.6)
        }, completion: { _ in
            guard !self.characterShown else { return }
            b.isHidden = true
            b.transform = .identity
        })
    }

    /// Beside the button on the side facing the middle of the screen (left of it in the right half), 8 pt apart, at
    /// the same height, never outside the safe area. Follows the button while it is dragged, sliding over when it
    /// crosses the middle.
    private func placeCharacterButton() {
        let side = OverlayRoundButton.side, gap: CGFloat = 8
        let m = button.center
        let left = m.x > bounds.midX
        let area = bounds.inset(by: safeAreaInsets)
        var c = CGPoint(x: m.x + (left ? -1 : 1) * (side + gap), y: m.y)
        c.x = max(area.minX + side / 2, min(c.x, area.maxX - side / 2))
        c.y = max(area.minY + side / 2, min(c.y, area.maxY - side / 2))
        characterButton.bounds = CGRect(x: 0, y: 0, width: side, height: side)
        let slide = left != characterOnLeft && characterShown && button.isDragging
        characterOnLeft = left
        if slide {
            UIView.animate(withDuration: 0.15, delay: 0, options: [.curveEaseOut, .beginFromCurrentState]) {
                self.characterButton.center = c
            }
        } else {
            characterButton.center = c
        }
    }

    // ---- progress ring (the core's background work) ----

    /// Polls while the button can be seen; otherwise stops and clears the ring, so it starts afresh (one poll at
    /// once) when the button shows again.
    private func updateActivityPolling() {
        guard window != nil, !button.isHidden else {
            activityTimer?.invalidate()
            activityTimer = nil
            activityInterval = 0
            button.resetActivity()
            return
        }
        if activityTimer == nil { pollActivity() }
    }

    /// An import batch while one runs (Import page, Open-in, unpacking of mods/), else the core's bake pass, which
    /// usually follows an import: the ring carries on from one to the other.
    private func pollActivity() {
        let importing = preview.map { $0.importing } ?? ModStore.shared.importActivity
        let activity: FloatingButton.Activity
        if let i = importing {
            activity = i.fraction.map { .progress($0) } ?? .indeterminate
        } else {
            let bake = preview.map { $0.bake } ?? Core.background()
            if !bake.running {
                activity = .idle
            } else if let f = bake.fraction {
                activity = .progress(f)
            } else {
                activity = .indeterminate
            }
        }
        button.setActivity(activity)
        button.setUpdateBadge(UpdateCheck.shared.sheetDue)   // a tap opens the panel, which then shows the sheet
        guard preview == nil else { return }   // a fixed preview state: nothing to poll
        let interval: TimeInterval = activity == .idle ? 1.0 : 0.4
        guard activityTimer == nil || interval != activityInterval else { return }
        activityTimer?.invalidate()
        let t = Timer(timeInterval: interval, repeats: true) { [weak self] _ in
            MainActor.assumeIsolated { self?.pollActivity() }
        }
        t.tolerance = interval / 10
        RunLoop.main.add(t, forMode: .common)
        activityTimer = t
        activityInterval = interval
    }

    private struct Preview {
        var importing: ImportActivity?
        var bake = BackgroundWork()
    }

    /// "spin" = a bake pass still listing its items, "0.4" = a bake pass that far along, "import:0.3" = an import of
    /// one archive with 30% of its files written (both 0...1).
    private static func previewFromEnvironment() -> Preview? {
        guard let v = ProcessInfo.processInfo.environment["BD2UI_PREVIEW_PROGRESS"]?
            .trimmingCharacters(in: .whitespaces), !v.isEmpty else { return nil }
        if v == "spin" { return Preview(bake: BackgroundWork(running: true, done: 0, total: 0)) }
        let isImport = v.hasPrefix("import:")
        guard let f = Double(isImport ? String(v.dropFirst("import:".count)) : v) else { return nil }
        let done = Int((min(max(f, 0), 1) * 1000).rounded())
        if isImport {
            return Preview(importing: ImportActivity(archivesDone: 0, archivesTotal: 1, fileDone: done, fileTotal: 1000))
        }
        return Preview(bake: BackgroundWork(running: true, done: done, total: 1000))
    }

    // ---- position ----

    private var buttonArea: CGRect {
        bounds.inset(by: safeAreaInsets).insetBy(dx: 8, dy: 8)
    }

    private func placeButton() {
        let size = button.bounds.size == .zero ? CGSize(width: FloatingButton.side, height: FloatingButton.side) : button.bounds.size
        button.bounds = CGRect(origin: .zero, size: size)
        let area = buttonArea
        // stored as fractions of the usable area so the button survives window resizes / rotation
        let fx = min(max(Prefs.double(UIPrefs.buttonX) ?? 0.0, 0), 1)
        let fy = min(max(Prefs.double(UIPrefs.buttonY) ?? 0.82, 0), 1)
        let x = area.minX + size.width / 2 + CGFloat(fx) * max(0, area.width - size.width)
        let y = area.minY + size.height / 2 + CGFloat(fy) * max(0, area.height - size.height)
        button.center = CGPoint(x: x, y: y)
    }

    private func saveButtonPosition() {
        let area = buttonArea
        let size = button.bounds.size
        var c = button.center
        c.x = min(max(c.x, area.minX + size.width / 2), area.maxX - size.width / 2)
        c.y = min(max(c.y, area.minY + size.height / 2), area.maxY - size.height / 2)
        // snap to the nearer vertical edge, like assistive-touch style buttons
        c.x = (c.x - area.minX < area.maxX - c.x) ? area.minX + size.width / 2 : area.maxX - size.width / 2
        UIView.animate(withDuration: 0.2) {
            self.button.center = c
            self.placeCharacterButton()
        }
        let fx = area.width > size.width ? Double((c.x - area.minX - size.width / 2) / (area.width - size.width)) : 0
        let fy = area.height > size.height ? Double((c.y - area.minY - size.height / 2) / (area.height - size.height)) : 0
        Prefs.set(UIPrefs.buttonX, double: fx)
        Prefs.set(UIPrefs.buttonY, double: fy)
    }

    func resetButtonPosition() {
        Prefs.set(UIPrefs.buttonX, double: nil)
        Prefs.set(UIPrefs.buttonY, double: nil)
        UIView.animate(withDuration: 0.2) {
            self.placeButton()
            self.placeCharacterButton()
        }
    }

    // ---- bottom toast ----

    var isShowingToast: Bool { toast != nil }

    /// Shows (or replaces the text of) the bottom toast and restarts its timer.
    func showToast(_ text: String, icon: ToastIcon?) {
        let t: OverlayToastView
        let appearing = toast == nil
        if let current = toast {
            t = current
        } else {
            t = OverlayToastView()
            t.onDismiss = { [weak self] in self?.dismissToast(animated: true) }
            addSubview(t)
            toast = t
        }
        t.configure(text: text, icon: icon)
        bringSubviewToFront(t)
        positionToast(t)
        if appearing {
            t.alpha = 0
            t.transform = CGAffineTransform(translationX: 0, y: 10)
            UIView.animate(withDuration: 0.3, delay: 0, usingSpringWithDamping: 0.85, initialSpringVelocity: 0,
                           options: [.allowUserInteraction]) {
                t.alpha = 1
                t.transform = .identity
            }
        }
        UIAccessibility.post(notification: .announcement, argument: text)
        toastTimer?.invalidate()
        let timer = Timer(timeInterval: FloatingButtonLayer.toastDuration, repeats: false) { [weak self] _ in
            MainActor.assumeIsolated { self?.dismissToast(animated: true) }
        }
        RunLoop.main.add(timer, forMode: .common)
        toastTimer = timer
    }

    func dismissToast(animated: Bool) {
        toastTimer?.invalidate()
        toastTimer = nil
        guard let t = toast else { return }
        toast = nil
        guard animated else {
            t.removeFromSuperview()
            return
        }
        t.isUserInteractionEnabled = false
        UIView.animate(withDuration: 0.2, animations: {
            t.alpha = 0
            t.transform = CGAffineTransform(translationX: 0, y: 8)
        }) { _ in t.removeFromSuperview() }
    }

    /// Centered in the safe area, just above its bottom: on an iPhone the home-indicator inset already keeps it off
    /// the edge (and the left/right insets clear the camera housing in landscape); elsewhere it keeps 20 pt.
    private func positionToast(_ t: OverlayToastView) {
        let insets = safeAreaInsets
        let area = bounds.inset(by: insets)
        let size = t.fittingSize(maxWidth: max(120, min(area.width - 32, 480)))
        let gap: CGFloat = insets.bottom > 0 ? 8 : 20
        let origin = CGPoint(x: (area.midX - size.width / 2).rounded(), y: (area.maxY - gap - size.height).rounded())
        t.bounds = CGRect(origin: .zero, size: size)
        t.center = CGPoint(x: origin.x + size.width / 2, y: origin.y + size.height / 2)
    }

    // ---- first-run hint ----

    func showFirstRunHintIfNeeded() {
        guard !Prefs.bool(UIPrefs.hintShown, default: false), !button.isHidden else { return }
        Prefs.set(UIPrefs.hintShown, bool: true)
        let l = PaddedLabel()
        l.text = ModStore.isMac ? L.firstRunHintMac.f(KeyShortcut.current.display) : L.firstRunHintTouch.f(ToggleGesture.current.inSentence)
        l.font = .systemFont(ofSize: 13, weight: .semibold)
        l.textColor = .white
        l.backgroundColor = UIColor.black.withAlphaComponent(0.75)
        l.layer.cornerRadius = 10
        l.layer.masksToBounds = true
        l.isUserInteractionEnabled = false
        addSubview(l)
        hint = l
        positionHint(l)
        DispatchQueue.main.asyncAfter(deadline: .now() + 6) { [weak self, weak l] in
            UIView.animate(withDuration: 0.3, animations: { l?.alpha = 0 }) { _ in
                l?.removeFromSuperview()
                if self?.hint === l { self?.hint = nil }
            }
        }
    }

    func dismissHint() {
        hint?.removeFromSuperview()
        hint = nil
    }

    private func positionHint(_ l: UILabel) {
        l.sizeToFit()
        let area = buttonArea
        var x = button.frame.maxX + 8
        if x + l.bounds.width > area.maxX { x = button.frame.minX - 8 - l.bounds.width }
        l.frame.origin = CGPoint(x: max(area.minX, x), y: button.center.y - l.bounds.height / 2)
    }
}

final class PaddedLabel: UILabel {
    private let insets = UIEdgeInsets(top: 6, left: 10, bottom: 6, right: 10)
    override func drawText(in rect: CGRect) { super.drawText(in: rect.inset(by: insets)) }
    override var intrinsicContentSize: CGSize {
        let s = super.intrinsicContentSize
        return CGSize(width: s.width + insets.left + insets.right, height: s.height + insets.top + insets.bottom)
    }
    override func sizeThatFits(_ size: CGSize) -> CGSize {
        let s = super.sizeThatFits(size)
        return CGSize(width: s.width + insets.left + insets.right, height: s.height + insets.top + insets.bottom)
    }
}

// MARK: - Round buttons over the game

/// What the floating button and the character button share, so they read as a pair: a dark blurred circle with a faint
/// white border and a soft shadow, at 0.7 alpha at rest and 1 while pressed. Content added to the blur's contentView is
/// clipped round and lies under the border.
class OverlayRoundButton: UIControl {
    nonisolated static let side: CGFloat = 46
    /// Alpha at rest (1 while highlighted or dragged).
    nonisolated static let restAlpha: CGFloat = 0.7
    let blur = UIVisualEffectView(effect: UIBlurEffect(style: .systemThinMaterialDark))

    init() {
        let side = OverlayRoundButton.side
        super.init(frame: CGRect(x: 0, y: 0, width: side, height: side))
        layer.cornerRadius = side / 2
        layer.shadowColor = UIColor.black.cgColor
        layer.shadowOpacity = 0.35
        layer.shadowRadius = 6
        layer.shadowOffset = CGSize(width: 0, height: 2)
        // the circle as the shadow's path: a turning progress ring does not make Core Animation re-trace it per frame
        layer.shadowPath = UIBezierPath(ovalIn: bounds).cgPath
        blur.frame = bounds
        blur.layer.cornerRadius = side / 2
        blur.layer.masksToBounds = true
        blur.isUserInteractionEnabled = false
        blur.layer.borderWidth = 1
        blur.layer.borderColor = UIColor.white.withAlphaComponent(0.25).cgColor
        addSubview(blur)
        alpha = OverlayRoundButton.restAlpha
        if #available(iOS 13.4, *) {
            addInteraction(UIPointerInteraction(delegate: nil))
        }
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    override var isHighlighted: Bool {
        didSet {
            UIView.animate(withDuration: 0.12) { self.alpha = self.isHighlighted ? 1.0 : OverlayRoundButton.restAlpha }
        }
    }
}

// MARK: - Floating button

final class FloatingButton: OverlayRoundButton {
    var onDragEnded: (() -> Void)?
    /// Every move while dragged (the character button follows).
    var onDragMoved: (() -> Void)?
    private(set) var isDragging = false
    private let icon = UIImageView()
    private var dragStart = CGPoint.zero
    private var centerStart = CGPoint.zero

    /// What the progress ring shows: nothing, a turning arc (a pass still listing its items) or the fraction done.
    enum Activity: Equatable {
        case idle
        case indeterminate
        case progress(Double)
    }

    /// Along the border, above the blur and the icon; a sublayer, so it takes the button's alpha (0.7 at rest, 1 while
    /// highlighted or dragged) and never changes its hit area.
    private let ring = CAShapeLayer()
    /// A pass is being shown (false while idle and during the finish: full ring, then fade).
    private var ringRunning = false
    /// Bumped on every change, so a fade scheduled by an earlier finish does nothing.
    private var ringGeneration = 0
    private static let ringWidth: CGFloat = 2.5
    /// Length of the indeterminate arc (fraction of the circle).
    private static let spinArc: CGFloat = 0.28
    /// Shortest arc while running, so a pass at 0% still shows where it starts.
    private static let minimumArc: CGFloat = 0.03

    override init() {
        super.init()
        let cfg = UIImage.SymbolConfiguration(pointSize: 19, weight: .semibold)
        let names = ["puzzlepiece.extension.fill", "puzzlepiece.fill", "square.stack.3d.up.fill", "gearshape.fill"]
        icon.image = names.lazy.compactMap { UIImage(systemName: $0, withConfiguration: cfg) }.first
        icon.tintColor = .white
        icon.contentMode = .center
        icon.frame = bounds
        icon.isUserInteractionEnabled = false
        addSubview(icon)
        ring.fillColor = nil
        ring.strokeColor = UIColor.white.withAlphaComponent(0.95).cgColor
        ring.lineWidth = FloatingButton.ringWidth
        ring.lineCap = .round
        ring.strokeStart = 0
        ring.strokeEnd = 0
        ring.opacity = 0
        ring.contentsScale = UIScreen.main.scale
        layer.addSublayer(ring)
        layoutRing()
        accessibilityLabel = L.modManager.s
        isAccessibilityElement = true
        accessibilityTraits = .button
        addGestureRecognizer(UIPanGestureRecognizer(target: self, action: #selector(pan(_:))))
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    override func layoutSubviews() {
        super.layoutSubviews()
        layoutRing()
    }

    override func didMoveToWindow() {
        super.didMoveToWindow()
        if let w = window { ring.contentsScale = w.screen.scale }
    }

    /// VoiceOver double-tap (iOS) and the macOS accessibility "press" action (Catalyst) reach a plain UIControl here,
    /// not as touches; forward them to the tap action like UIButton does.
    override func accessibilityActivate() -> Bool {
        sendActions(for: .touchUpInside)
        return true
    }

    @objc private func pan(_ g: UIPanGestureRecognizer) {
        guard let sv = superview else { return }
        switch g.state {
        case .began:
            isDragging = true
            centerStart = center
            dragStart = g.location(in: sv)
            alpha = 1
        case .changed:
            let p = g.location(in: sv)
            center = CGPoint(x: centerStart.x + p.x - dragStart.x, y: centerStart.y + p.y - dragStart.y)
            onDragMoved?()
        default:
            isDragging = false
            alpha = OverlayRoundButton.restAlpha
            onDragEnded?()
        }
    }

    // ---- update badge ----

    /// A newer version waits for its update sheet (UpdateCheck.sheetDue, checked with every activity poll): a small red
    /// badge with a down arrow on the button's top-right edge. A tap opens the panel as always, and the panel shows the
    /// sheet. Dismissing the sheet clears the badge.
    private static let badgeSide: CGFloat = 18
    private var badgeShown = false
    private lazy var badge: UIView = {
        let side = FloatingButton.badgeSide
        let v = UIView(frame: CGRect(x: 0, y: 0, width: side, height: side))
        v.backgroundColor = .systemRed
        v.layer.cornerRadius = side / 2
        v.layer.borderWidth = 1.5
        v.layer.borderColor = UIColor.white.cgColor
        v.isUserInteractionEnabled = false
        let arrow = UIImageView(image: UIImage(systemName: "arrow.down",
                                               withConfiguration: UIImage.SymbolConfiguration(pointSize: 9, weight: .heavy)))
        arrow.tintColor = .white
        arrow.contentMode = .center
        arrow.frame = v.bounds
        v.addSubview(arrow)
        // on the circle at 45°, above the ring
        let r = FloatingButton.side / 2, d = r * CGFloat(0.5).squareRoot()
        v.center = CGPoint(x: r + d, y: r - d)
        v.alpha = 0
        v.transform = CGAffineTransform(scaleX: 0.5, y: 0.5)
        v.isHidden = true
        addSubview(v)
        return v
    }()

    func setUpdateBadge(_ on: Bool) {
        guard on != badgeShown else { return }
        badgeShown = on
        let b = badge
        b.isHidden = false
        UIView.animate(withDuration: 0.2, animations: {
            b.alpha = on ? 1 : 0
            b.transform = on ? .identity : CGAffineTransform(scaleX: 0.5, y: 0.5)
        }, completion: { _ in if !self.badgeShown { b.isHidden = true } })
    }

    // ---- progress ring ----

    /// The ring's frame and path: a circle from 12 o'clock clockwise, inset so the stroke covers the 1 pt border. The
    /// shadow has the circle as its path (OverlayRoundButton), so the turning arc does not make Core Animation
    /// re-trace it per frame.
    private func layoutRing() {
        guard ring.frame != bounds else { return }
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        ring.frame = bounds
        let radius = min(bounds.width, bounds.height) / 2 - FloatingButton.ringWidth / 2
        ring.path = UIBezierPath(arcCenter: CGPoint(x: bounds.midX, y: bounds.midY), radius: radius,
                                 startAngle: -.pi / 2, endAngle: 1.5 * .pi, clockwise: true).cgPath
        CATransaction.commit()
    }

    /// Called on every poll; only changes are animated.
    func setActivity(_ activity: Activity) {
        switch activity {
        case .idle:
            guard ringRunning else { return }
            ringRunning = false
            finishRing()
        case .indeterminate:
            beginRing()
            setRingStrokeEnd(FloatingButton.spinArc)
            if UIAccessibility.isReduceMotionEnabled { stopSpin() } else { startSpin() }
        case .progress(let f):
            beginRing()
            stopSpin()
            setRingStrokeEnd(min(1, max(FloatingButton.minimumArc, CGFloat(f))))
        }
    }

    /// Clears the ring at once (the button is being hidden).
    func resetActivity() {
        ringRunning = false
        ringGeneration += 1
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        ring.removeAllAnimations()
        ring.opacity = 0
        ring.strokeEnd = 0
        CATransaction.commit()
    }

    private func beginRing() {
        ringRunning = true
        ringGeneration += 1   // cancels the fade of a finish still pending
        setRingOpacity(1, duration: 0.2)
    }

    /// The pass ended: fill the ring, keep it full for a moment, then fade it out.
    private func finishRing() {
        ringGeneration += 1
        let generation = ringGeneration
        stopSpin()
        setRingStrokeEnd(1, duration: 0.25)
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.25 + 0.6) { [weak self] in
            MainActor.assumeIsolated {
                guard let self = self, self.ringGeneration == generation else { return }
                CATransaction.begin()
                CATransaction.setCompletionBlock { [weak self] in
                    guard let self = self, self.ringGeneration == generation else { return }
                    CATransaction.begin()
                    CATransaction.setDisableActions(true)
                    self.ring.strokeEnd = 0
                    CATransaction.commit()
                }
                self.setRingOpacity(0, duration: 0.35)
                CATransaction.commit()
            }
        }
    }

    /// Moves strokeEnd from wherever it is on screen (an earlier animation may still run) to `value`.
    private func setRingStrokeEnd(_ value: CGFloat, duration: CFTimeInterval = 0.3) {
        guard abs(ring.strokeEnd - value) > 0.0005 else { return }
        let from = ring.presentation()?.strokeEnd ?? ring.strokeEnd
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        ring.strokeEnd = value
        CATransaction.commit()
        let a = CABasicAnimation(keyPath: "strokeEnd")
        a.fromValue = from
        a.toValue = value
        a.duration = duration
        a.timingFunction = CAMediaTimingFunction(name: .easeOut)
        ring.add(a, forKey: "strokeEnd")
    }

    private func setRingOpacity(_ value: Float, duration: CFTimeInterval) {
        guard ring.opacity != value else { return }
        let from = ring.presentation()?.opacity ?? ring.opacity
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        ring.opacity = value
        CATransaction.commit()
        let a = CABasicAnimation(keyPath: "opacity")
        a.fromValue = from
        a.toValue = value
        a.duration = duration
        a.timingFunction = CAMediaTimingFunction(name: value > 0 ? .easeOut : .easeIn)
        ring.add(a, forKey: "opacity")
    }

    private func startSpin() {
        guard ring.animation(forKey: "spin") == nil else { return }
        let a = CABasicAnimation(keyPath: "transform.rotation.z")
        a.fromValue = 0
        a.toValue = 2 * Double.pi
        a.duration = 1.2
        a.repeatCount = .infinity
        a.isRemovedOnCompletion = false   // keeps turning after the app was in the background
        ring.add(a, forKey: "spin")
    }

    private func stopSpin() {
        ring.removeAnimation(forKey: "spin")
    }
}

// MARK: - Character button

/// Beside the floating button while the game shows a character page (see the file header). It shows the costume's head
/// icon from the game (CharIcons.head), or a person silhouette until the icon is on disk and when the game has none. It
/// does not drag: FloatingButtonLayer places it beside the floating button.
final class CharacterButton: OverlayRoundButton {
    /// The costume shown (nil while no character page is on screen).
    private(set) var costume: Costume?
    private let face = UIImageView()
    /// The head icon is shown (false: the silhouette).
    private var showsHead = false
    /// Position in CharIcons' deliveries (`arrived(since:)`).
    private var iconCursor = 0
    /// The floating button's symbol size and weight, so the two read as a pair.
    private static let silhouette = UIImage(systemName: "person.fill",
                                            withConfiguration: UIImage.SymbolConfiguration(pointSize: 19,
                                                                                           weight: .semibold))

    override init() {
        super.init()
        face.frame = blur.bounds
        face.autoresizingMask = [.flexibleWidth, .flexibleHeight]
        face.tintColor = .white
        face.isUserInteractionEnabled = false
        blur.contentView.addSubview(face)
        showSilhouette()
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    /// Another costume (or none): its head icon when it is at hand, else the silhouette.
    func setCostume(_ c: Costume?) {
        guard c?.id != costume?.id else { return }
        costume = c
        if let img = c.flatMap({ CharIcons.shared.head(for: $0) }) {
            showHead(img, animated: false)
        } else {
            showSilhouette()
        }
    }

    /// The button is about to show: ask the game for the head icon unless it is shown.
    func requestHead() {
        guard !showsHead, let c = costume, CharIcons.shared.requestHead(c),
              let img = CharIcons.shared.head(for: c) else { return }
        showHead(img, animated: false)
    }

    /// Icons arrived from the game: the head icon, if it is among them, replaces the silhouette.
    func iconsArrived() {
        let keys = CharIcons.shared.arrived(since: &iconCursor)
        guard !showsHead, let c = costume, let key = c.icon, keys.contains(key),
              let img = CharIcons.shared.head(for: c) else { return }
        showHead(img, animated: true)
    }

    private func showSilhouette() {
        showsHead = false
        face.contentMode = .center
        face.image = Self.silhouette
    }

    private func showHead(_ img: UIImage, animated: Bool) {
        showsHead = true
        let swap = {
            self.face.contentMode = .scaleAspectFill
            self.face.image = img
        }
        if animated {
            UIView.transition(with: face, duration: 0.2, options: .transitionCrossDissolve, animations: swap)
        } else {
            swap()
        }
    }
}

private extension UIScene.ActivationState {
    /// The state as the log writes it (the overlay watchdog line).
    var logName: String {
        switch self {
        case .foregroundActive: return "active"
        case .foregroundInactive: return "inactive"
        case .background: return "background"
        case .unattached: return "unattached"
        @unknown default: return "state \(rawValue)"
        }
    }
}
