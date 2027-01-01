// Settings › Game Tweaks. The game reads its art and voice level at the title screen.
import UIKit
import CBD2ML

class GameTweaksViewController: FormViewController {
    private static func state() -> bd2ml_level_state_t {
        var s = bd2ml_level_state_t()
        bd2ml_level_state(&s)
        return s
    }

    class var switchesOn: Int {
        let s = state()
        return (s.saved > 0 ? 1 : 0) + (s.voice_actor_names ? 1 : 0)
    }

    required init() {
        super.init(style: .insetGrouped)
        title = L.gameTweaks.s
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    override func viewDidLoad() {
        super.viewDidLoad()
        navigationItem.largeTitleDisplayMode = .never
        ModStore.shared.observe(self) { [weak self] changes in
            guard let self, self.isOnScreen, !changes.intersection([.extensions, .mods, .status]).isEmpty else { return }
            self.reload()
        }
    }

    override func viewWillAppear(_ animated: Bool) {
        super.viewWillAppear(animated)
        reload()
    }

    func extraSections() -> [FormSection] { [] }

    private func reload() {
        let s = Self.state()
        var actors = FormRow(id: "actors", title: L.showVoiceActors.s)
        actors.symbol = "mic.fill"
        actors.tile = .systemIndigo
        actors.accessory = .toggle(s.voice_actor_names) { [weak self] on in
            self?.saved(bd2ml_voice_actor_names_set(on))
        }
        setSections([levelSection(s), FormSection(id: "actors", footer: L.voiceActorsFooter.s, rows: [actors])]
                    + extraSections() + [FormSection(id: "local", footer: L.tweaksLocalFooter.s, rows: [])])
    }

    private func levelSection(_ s: bd2ml_level_state_t) -> FormSection {
        var row = FormRow(id: "level", title: L.level.s)
        row.symbol = "eye.fill"
        row.tile = .systemIndigo
        row.enabled = s.available
        // Older builds could save the intermediate level. Keep it until the user picks a new level.
        let r18 = Int32(BD2ML_LEVEL_V3)
        row.accessory = .segmented([L.levelDefault.s, "R18"], selected: s.saved > 0 ? 1 : 0,
                                   enabled: [true, s.highest < 0 || s.highest >= r18]) { [weak self] index in
            self?.pickLevel(index == 0 ? Int32(BD2ML_LEVEL_STORE) : r18)
        }
        let footer = !s.available ? L.levelUnavailableFooter : s.pending ? L.levelPendingFooter : L.levelFooter
        var rows = [row]
        if s.available && s.pending && s.can_return {
            var back = FormRow(id: "title", title: L.returnToTitle.s, style: .button)
            back.symbol = "arrow.uturn.backward"
            back.action = { ExpressionLevel.returnToTitle() }
            rows.append(back)
        }
        return FormSection(id: "level", header: L.secLevel.s, footer: footer.s, rows: rows)
    }

    private func pickLevel(_ level: Int32) {
        guard level != Self.state().saved, saved(bd2ml_level_set(level)) else { return }
        let now = Self.state()
        if now.can_return && now.pending { ExpressionLevel.offerReturn() }
    }

    @discardableResult
    func saved(_ ok: Bool) -> Bool {
        guard ok else {
            Haptics.warning()
            refreshVisible(force: true)
            Alerts.notice(self, title: L.tweaksWriteFailedTitle.s, message: L.tweaksWriteFailedMessage.s)
            return false
        }
        Haptics.tap()
        ModStore.shared.extensionStateChanged()
        return true
    }
}

/// The return to the title screen, where a saved level of expression applies.
@MainActor
enum ExpressionLevel {
    static func offerReturn() {
        let dialog = ConfirmationController(
            title: L.returnToTitleTitle.s, message: L.returnToTitleMessage.s,
            choices: [Alerts.Choice(L.returnNow.s) {
                OverlayManager.shared.dialogFinished()
                returnToTitle()
            }],
            cancel: Alerts.Choice(L.later.s, .cancel) { OverlayManager.shared.dialogFinished() })
        _ = OverlayManager.shared.presentDialog(dialog)
    }

    static func returnToTitle() {
        guard bd2ml_return_to_title() else {
            Haptics.warning()
            ModStore.shared.extensionStateChanged()
            return
        }
        OverlayManager.shared.hide(reason: "return to the title screen (Game Tweaks)")
    }
}
