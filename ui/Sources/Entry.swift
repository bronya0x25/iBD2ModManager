// Entry.swift — C entry points of the Swift UI layer (the iBD2ModManager UI module, linked into libbd2modloader.dylib).
//
// HOW THE UI STARTS
// Swift has no static constructors and may not define +load, so the UI does not start itself. The core starts it:
// its __attribute__((constructor)) calls the exported C function `bd2ui_bootstrap()` once, as early as possible
// (before the `disabled`-marker early return, so the overlay can still offer "enable loader"):
//
//     void (*boot)(void) = (void (*)(void))dlsym(RTLD_SELF, "bd2ui_bootstrap");   // or a weak extern declaration
//     if (boot) boot();
//
// bd2ui_bootstrap() is idempotent and safe on any thread and at image-initializer time: it only registers
// callbacks/observers and touches no UIKit objects. It
//   1. registers the core's ui-ready callback (bd2ml_set_ui_ready_callback); the core fires it on the main thread
//      after the Spine hooks are installed, and the overlay is then installed ~2 s later, once a usable game window
//      exists;
//   2. observes UIScene.didActivateNotification as a fallback: if the core never signals (loader disabled, hooks
//      failed), the overlay is installed 15 s after the scene became active, so the log and settings stay reachable;
//   3. if it is called late (scene already active), the same checks run on the next main-loop turn;
//   4. observes UIApplication.didFinishLaunchingNotification (posted on the main thread right after the app delegate's
//      didFinishLaunching, the earliest moment the delegate exists) to install the Open-in hook on the delegate's
//      class (OpenIn.swift) and to pick up a .zip / .7z that launched the app (launch options); the hook is also
//      tried on the bootstrap's main-queue turn and on every activation, in case the dylib was loaded late;
//   5. on every UIApplication.didBecomeActiveNotification also runs the automatic light rescan and the unpacking of
//      archives lying in mods/ (ModWatch, AutoRescan.swift; the launch one runs from the ui-ready callback), asks
//      the game whether its character data is current (CharacterSync, CharacterDatabase.swift) and lets the update
//      check look again when its last success is old (UpdateCheck.swift).
// Calling bd2ui_bootstrap() again later (e.g. from the core at ui-ready time) is harmless.
// It also notes the preview hosts' route key as it is at load time (PanelRoute.baseline), so only values written
// afterwards count as routes.
//
// Only the small toggle button window is created at install time; the UIKit panel is built lazily on first toggle.
import Foundation
import UIKit
import CBD2ML

private let uiReadyCallback: bd2ml_ui_ready_fn = {
    if Thread.isMainThread {
        MainActor.assumeIsolated { OverlayManager.shared.coreDidBecomeReady() }
    } else {
        DispatchQueue.main.async { OverlayManager.shared.coreDidBecomeReady() }
    }
}

private final class BootstrapState: @unchecked Sendable {
    var observers: [NSObjectProtocol] = []
}

private let bootstrapOnce: BootstrapState = {
    let state = BootstrapState()
    _ = PanelRoute.baseline
    bd2ml_set_ui_ready_callback(uiReadyCallback)
    let nc = NotificationCenter.default
    state.observers.append(nc.addObserver(forName: UIScene.didActivateNotification, object: nil, queue: .main) { _ in
        MainActor.assumeIsolated { OverlayManager.shared.sceneDidActivate() }
    })
    state.observers.append(nc.addObserver(forName: UIApplication.didBecomeActiveNotification, object: nil, queue: .main) { _ in
        MainActor.assumeIsolated {
            OverlayManager.shared.sceneDidActivate()
            OpenURLHook.install(reason: "did become active")
            ModWatch.shared.appDidBecomeActive()
            CharacterSync.shared.appDidBecomeActive()
            UpdateCheck.shared.appDidBecomeActive()
        }
    })
    // No queue: runs synchronously on the posting (main) thread, before UIKit hands a launch URL to the delegate.
    state.observers.append(nc.addObserver(forName: UIApplication.didFinishLaunchingNotification, object: nil, queue: nil) { note in
        let launchURL = note.userInfo?[UIApplication.LaunchOptionsKey.url].flatMap { $0 as AnyObject as? NSURL }
        onMain {
            OpenURLHook.install(reason: "did finish launching")
            if let u = launchURL { OpenInImporter.shared.receiveLaunchURL(u) }
        }
    })
    _ = BD2UIInfo.startedAt
    DispatchQueue.main.async { OverlayManager.shared.bootstrapOnMain() }
    // the overlay's preferences in force (Settings › Overlay; manager.db is readable from the core's constructor on)
    let shortcut = KeyShortcut.current
    Core.log(.ui, "bootstrap: UI \(BD2UIInfo.version); the panel opens with the floating button ("
             + (Prefs.bool(UIPrefs.hideButton, default: false) ? "hidden" : "shown") + "), the shortcut \(shortcut.stored)"
             + (shortcut.isUsable ? "" : " (not usable: needs cmd, ctrl or alt)") + " and the three-finger gesture \(ToggleGesture.current.rawValue)")
    return state
}()

/// Runs `body` now when on the main thread, else on the next main-queue turn.
private func onMain(_ body: @escaping @MainActor () -> Void) {
    if Thread.isMainThread {
        MainActor.assumeIsolated { body() }
    } else {
        DispatchQueue.main.async { MainActor.assumeIsolated { body() } }
    }
}

enum BD2UIInfo {
    static let version = "0.8.1"
    /// The project's site: the patcher page with versions.json beside it. It is the only address the manager knows.
    /// The repository and the release pages are paths on it that redirect to where the project is hosted
    /// (web/_redirects), so a build that is already installed still finds them after the hosting moved.
    static let siteURL = URL(string: "https://bronya0x25.gitlab.io/iBD2ModManager/")!
    /// The patcher page, where an update is put in (the update sheet's Get the Update, Settings › Update Available).
    static let patcherURL = siteURL
    /// The published versions with their notes, for the update check (tools/versions_json.mjs writes it).
    static let manifestURL = siteURL.appendingPathComponent("versions.json")
    /// The official repository (Settings › About › Official Repository).
    static let repositoryURL = siteURL.appendingPathComponent("source")
    /// A release's page, where a Mac (PlayCover) gets the new loader: the zip with bd2inject.py.
    static func releaseURL(_ version: String) -> URL {
        siteURL.appendingPathComponent("release").appendingPathComponent("v\(version)")
    }
    /// When the UI was bootstrapped (the core's constructor: about process start), for "… s after start" in the log.
    static let startedAt = CACurrentMediaTime()
}

/// Registers the UI with the core. Idempotent, [any thread], safe at image-initializer time.
@_cdecl("bd2ui_bootstrap")
public func bd2ui_bootstrap() {
    _ = bootstrapOnce
}

/// Shows or hides the mod manager panel (installs the overlay first if needed). [any thread]
@_cdecl("bd2ui_toggle")
public func bd2ui_toggle() {
    DispatchQueue.main.async { OverlayManager.shared.toggle() }
}
