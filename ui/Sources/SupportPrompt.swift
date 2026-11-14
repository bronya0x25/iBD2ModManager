// SupportPrompt.swift — the one-time "support the project" prompt (owner, 2026-11-08).
//
// Counting starts once a mod has been imported (ImportHistory has an entry: the Import page, the share sheet or the
// mods-folder sweep; the moment is kept in `ui.support_since`, so later removals do not undo it). From then on, the
// time the game spends in the foreground while at least one mod is on is added up in
// `ui.support_active_s` (manager.db, written once a minute, so it adds up across sessions; a suspended app's gap
// never counts). Past 45 minutes the prompt is due and shows once, at a calm moment: the next time the panel opens (or
// at once while it is open), or when the overlay comes up at the next launch (the title screen); never in the middle
// of play. Buy Me a Coffee opens the project's page (the same one as Settings › About › Buy Me a Coffee), No Thanks
// closes it. `ui.support_prompted` records when it was shown, whatever the answer, and it never shows again.
// manager.db lives in the app's Documents: an install over the same app keeps it, deleting the app starts over.
// Log lines: `ui:     support: …`.
import UIKit

@MainActor
final class SupportPrompt {
    static let shared = SupportPrompt()

    /// The project's Buy Me a Coffee page (also Settings › About).
    static let pageURL = URL(string: "https://buymeacoffee.com/bronya0x25")!
    /// Play time with mods before the prompt is due.
    static let dueAfter: TimeInterval = 45 * 60
    private static let tick: TimeInterval = 60

    private var timer: Timer?
    private var observers: [NSObjectProtocol] = []
    /// When the counted time was last brought up to date (nil while the app is not active).
    private var lastTick: CFTimeInterval?
    private var activeSeconds = Double(Prefs.string(UIPrefs.supportActiveSeconds) ?? "") ?? 0
    /// The prompt is on screen now.
    private var showing = false

    var prompted: Bool { Prefs.string(UIPrefs.supportPrompted) != nil }
    var isDue: Bool { !prompted && activeSeconds >= Self.dueAfter }

    /// From the bootstrap (main thread). Nothing runs once the prompt has been shown.
    func start() {
        guard timer == nil, !prompted else { return }
        let nc = NotificationCenter.default
        observers.append(nc.addObserver(forName: UIApplication.didBecomeActiveNotification, object: nil, queue: .main) { _ in
            MainActor.assumeIsolated { SupportPrompt.shared.lastTick = CACurrentMediaTime() }
        })
        observers.append(nc.addObserver(forName: UIApplication.willResignActiveNotification, object: nil, queue: .main) { _ in
            MainActor.assumeIsolated {
                SupportPrompt.shared.count()
                SupportPrompt.shared.lastTick = nil
            }
        })
        if UIApplication.shared.applicationState == .active { lastTick = CACurrentMediaTime() }
        let t = Timer(timeInterval: Self.tick, repeats: true) { _ in MainActor.assumeIsolated { SupportPrompt.shared.count() } }
        RunLoop.main.add(t, forMode: .common)
        timer = t
    }

    /// The panel has just opened.
    func panelOpened() {
        guard isDue else { return }
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.6) { MainActor.assumeIsolated { SupportPrompt.shared.show(reason: "panel opened") } }
    }

    /// The overlay has just come up (once per launch, at the title screen).
    func overlayInstalled() {
        guard isDue else { return }
        DispatchQueue.main.asyncAfter(deadline: .now() + 2) { MainActor.assumeIsolated { SupportPrompt.shared.show(reason: "launch") } }
    }

    // ---- counting ----

    private func count() {
        let now = CACurrentMediaTime()
        defer { lastTick = UIApplication.shared.applicationState == .active ? now : nil }
        guard let last = lastTick, !prompted, counting() else { return }
        let dt = min(now - last, Self.tick * 1.5)
        guard dt > 0 else { return }
        let wasDue = isDue
        activeSeconds += dt
        Prefs.set(UIPrefs.supportActiveSeconds, String(Int(activeSeconds)))
        guard !wasDue, isDue else { return }
        Core.log(.ui, "support: \(Int(Self.dueAfter / 60)) min of play with mods reached; the prompt waits for the panel or the next launch")
        if OverlayManager.shared.isPanelVisible { show(reason: "panel open") }
    }

    /// Mods are in use: one was imported at some point and one is on now.
    private func counting() -> Bool {
        if Prefs.string(UIPrefs.supportSince) == nil {
            guard !ImportHistory.shared.entries.isEmpty else { return false }
            Prefs.set(UIPrefs.supportSince, ISO8601DateFormatter().string(from: Date()))
            Core.log(.ui, "support: a mod has been imported; counting play time with mods for the one-time support prompt")
        }
        let store = ModStore.shared
        return store.mods.contains { $0.enabled }
    }

    // ---- the prompt ----

    private func show(reason: String) {
        guard isDue, !showing else { return }
        let dialog = ConfirmationController(
            title: L.supportPromptTitle.s, message: L.supportPromptMessage.s,
            choices: [Alerts.Choice(L.buyMeACoffee.s) {
                Core.log(.ui, "support: Buy Me a Coffee chosen; opening the page")
                SupportPrompt.shared.finished()
                ModStore.shared.openWebPage(SupportPrompt.pageURL)
            }],
            cancel: Alerts.Choice(L.noThanks.s, .cancel) {
                Core.log(.ui, "support: No Thanks; the prompt does not show again")
                SupportPrompt.shared.finished()
            })
        guard OverlayManager.shared.presentDialog(dialog) else { return }
        showing = true
        Prefs.set(UIPrefs.supportPrompted, ISO8601DateFormatter().string(from: Date()))
        Core.log(.ui, "support: prompt shown (\(reason)) after \(Int(activeSeconds / 60)) min of play with mods; it never shows again")
        timer?.invalidate()
        timer = nil
        observers.forEach { NotificationCenter.default.removeObserver($0) }
        observers = []
    }

    private func finished() {
        showing = false
        OverlayManager.shared.dialogFinished()
    }
}
