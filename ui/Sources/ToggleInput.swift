// ToggleInput.swift — the two configurable ways to open and close the manager besides the floating button
// (Settings › Overlay), and the recorder Settings uses to pick a new keyboard shortcut.
//
//   KeyShortcut     manager.db `ui.toggle_shortcut`: modifiers and one key joined by "+", e.g. "cmd+shift+m" (modifiers
//                   cmd, ctrl, alt, shift; the key a lower-cased character or one of the names space, return, tab,
//                   delete, up, down, left, right, home, end, pageup, pagedown, f1 … f12, plus); absent = ⌘⇧M. A chord
//                   needs ⌘, ⌃ or ⌥: a Shift-only one would fire while typing capitals into the game.
//   ToggleGesture   `ui.toggle_gesture` = double_tap | swipe_up | swipe_down | swipe_left | swipe_right, always with
//                   three fingers; absent = double_tap.
//
// OverlayManager registers both (a UIKeyCommand on its root view controller and on the game's, a GCKeyboard poll for when
// Unity's view swallows key commands, a recognizer on the game's window and on ours) and rebuilds them as soon as
// Settings changes one. The poll matches physical keys (US positions), the key command the typed character, as before.
import UIKit
import GameController

struct KeyShortcut: Equatable {
    /// ⌘ ⌃ ⌥ ⇧ only (caps lock and the numeric-pad flag never count).
    let modifiers: UIKeyModifierFlags
    /// A lower-cased character ("m", "5", "/") or one of the names of `specials`.
    let key: String

    static let standard = KeyShortcut(modifiers: [.command, .shift], key: "m")
    private static let modifierMask: UIKeyModifierFlags = [.command, .control, .alternate, .shift]

    init(modifiers: UIKeyModifierFlags, key: String) {
        self.modifiers = modifiers.intersection(Self.modifierMask)
        self.key = key
    }

    /// The shortcut in force (an unreadable stored value falls back to ⌘⇧M). The default is stored as an absent key.
    static var current: KeyShortcut {
        get { Prefs.string(UIPrefs.toggleShortcut).flatMap(KeyShortcut.init(stored:)) ?? standard }
        set {
            let old = current
            Prefs.set(UIPrefs.toggleShortcut, newValue == standard ? nil : newValue.stored)
            if old != newValue { Core.log(.ui, "settings: overlay shortcut \(old.stored) -> \(newValue.stored)") }
        }
    }

    /// The chord can open the manager: ⌘, ⌃ or ⌥ is part of it.
    var isUsable: Bool { !modifiers.isDisjoint(with: [.command, .control, .alternate]) }

    // ---- keys ----

    private struct Special {
        let name: String
        let symbol: String
        /// The key's USB HID usage (UIKeyboardHIDUsage / GCKeyCode); -1 = none of its own.
        let hid: Int
    }

    private static let specials: [Special] = [
        Special(name: "space", symbol: "Space", hid: 0x2C), Special(name: "return", symbol: "↩", hid: 0x28),
        Special(name: "tab", symbol: "⇥", hid: 0x2B), Special(name: "delete", symbol: "⌫", hid: 0x2A),
        Special(name: "up", symbol: "↑", hid: 0x52), Special(name: "down", symbol: "↓", hid: 0x51),
        Special(name: "left", symbol: "←", hid: 0x50), Special(name: "right", symbol: "→", hid: 0x4F),
        Special(name: "home", symbol: "↖", hid: 0x4A), Special(name: "end", symbol: "↘", hid: 0x4D),
        Special(name: "pageup", symbol: "⇞", hid: 0x4B), Special(name: "pagedown", symbol: "⇟", hid: 0x4E),
        Special(name: "plus", symbol: "+", hid: -1),
    ] + (1...12).map { Special(name: "f\($0)", symbol: "F\($0)", hid: 0x39 + $0) }

    /// HID usages of the printable keys at their US positions, for the GCKeyboard poll.
    private static let printableHID: [Character: Int] = {
        var m: [Character: Int] = [:]
        for (i, c) in "abcdefghijklmnopqrstuvwxyz".enumerated() { m[c] = 0x04 + i }
        for (i, c) in "1234567890".enumerated() { m[c] = 0x1E + i }
        for (c, v) in zip("-=[]\\;'`,./", [0x2D, 0x2E, 0x2F, 0x30, 0x31, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38]) { m[c] = v }
        return m
    }()

    private static func isKey(_ k: String) -> Bool {
        if specials.contains(where: { $0.name == k }) { return true }
        guard k.count == 1, let c = k.first else { return false }
        return !c.isWhitespace && c.unicodeScalars.allSatisfy { $0.value >= 0x21 && $0.value != 0x7F }
    }

    // ---- stored form ----

    /// Parses "cmd+shift+m" (any order; command / control / opt / option accepted; "cmd++" = the plus key).
    init?(stored text: String) {
        var t = text.trimmingCharacters(in: .whitespaces).lowercased()
        if t.hasSuffix("++") { t = String(t.dropLast()) + "plus" }
        var parts = t.split(separator: "+", omittingEmptySubsequences: false).map { $0.trimmingCharacters(in: .whitespaces) }
        guard let last = parts.popLast(), Self.isKey(last) else { return nil }
        var mods: UIKeyModifierFlags = []
        for p in parts {
            switch p {
            case "cmd", "command": mods.insert(.command)
            case "ctrl", "control": mods.insert(.control)
            case "alt", "opt", "option": mods.insert(.alternate)
            case "shift": mods.insert(.shift)
            default: return nil
            }
        }
        self.init(modifiers: mods, key: last)
        guard isUsable else { return nil }
    }

    /// "cmd+shift+m": modifiers in a fixed order, then the key.
    var stored: String {
        var parts: [String] = []
        if modifiers.contains(.command) { parts.append("cmd") }
        if modifiers.contains(.control) { parts.append("ctrl") }
        if modifiers.contains(.alternate) { parts.append("alt") }
        if modifiers.contains(.shift) { parts.append("shift") }
        return (parts + [key]).joined(separator: "+")
    }

    /// "⇧⌘M": the symbols in Apple's order (⌃ ⌥ ⇧ ⌘), then the key.
    var display: String {
        var s = ""
        if modifiers.contains(.control) { s += "⌃" }
        if modifiers.contains(.alternate) { s += "⌥" }
        if modifiers.contains(.shift) { s += "⇧" }
        if modifiers.contains(.command) { s += "⌘" }
        return s + (Self.specials.first { $0.name == key }?.symbol ?? key.uppercased())
    }

    /// The UIKeyCommand input for the key.
    @MainActor var keyCommandInput: String {
        switch key {
        case "space": return " "
        case "return": return "\r"
        case "tab": return "\t"
        case "delete": return "\u{8}"
        case "up": return UIKeyCommand.inputUpArrow
        case "down": return UIKeyCommand.inputDownArrow
        case "left": return UIKeyCommand.inputLeftArrow
        case "right": return UIKeyCommand.inputRightArrow
        case "home": return UIKeyCommand.inputHome
        case "end": return UIKeyCommand.inputEnd
        case "pageup": return UIKeyCommand.inputPageUp
        case "pagedown": return UIKeyCommand.inputPageDown
        case "plus": return "+"
        default:
            if key.hasPrefix("f"), let n = Int(key.dropFirst()), (1...12).contains(n) {
                let f = [UIKeyCommand.f1, UIKeyCommand.f2, UIKeyCommand.f3, UIKeyCommand.f4, UIKeyCommand.f5, UIKeyCommand.f6,
                         UIKeyCommand.f7, UIKeyCommand.f8, UIKeyCommand.f9, UIKeyCommand.f10, UIKeyCommand.f11, UIKeyCommand.f12]
                return f[n - 1]
            }
            return key
        }
    }

    private var hidUsage: Int? {
        if let s = Self.specials.first(where: { $0.name == key }) { return s.hid >= 0 ? s.hid : nil }
        return key.first.flatMap { Self.printableHID[$0] }
    }

    // ---- live input ----

    /// The chord of a key press (ShortcutRecorder); nil for keys that cannot be one (a modifier alone, caps lock,
    /// Escape, keys without a character).
    static func from(_ k: UIKey) -> KeyShortcut? {
        let code = k.keyCode.rawValue
        if let s = specials.first(where: { $0.hid == code }) { return KeyShortcut(modifiers: k.modifierFlags, key: s.name) }
        let ch = k.charactersIgnoringModifiers.lowercased()
        if ch == "+" { return KeyShortcut(modifiers: k.modifierFlags, key: "plus") }
        guard isKey(ch) else { return nil }
        return KeyShortcut(modifiers: k.modifierFlags, key: ch)
    }

    /// The chord is held on a hardware keyboard, with exactly its modifiers (false for keys the poll cannot place).
    func isHeld(on kb: GCKeyboardInput) -> Bool {
        guard let hid = hidUsage, kb.button(forKeyCode: GCKeyCode(rawValue: hid))?.isPressed == true else { return false }
        func down(_ a: GCKeyCode, _ b: GCKeyCode) -> Bool {
            (kb.button(forKeyCode: a)?.isPressed ?? false) || (kb.button(forKeyCode: b)?.isPressed ?? false)
        }
        var held: UIKeyModifierFlags = []
        if down(.leftGUI, .rightGUI) { held.insert(.command) }
        if down(.leftControl, .rightControl) { held.insert(.control) }
        if down(.leftAlt, .rightAlt) { held.insert(.alternate) }
        if down(.leftShift, .rightShift) { held.insert(.shift) }
        return held == modifiers
    }
}

enum ToggleGesture: String, CaseIterable {
    case doubleTap = "double_tap", swipeUp = "swipe_up", swipeDown = "swipe_down", swipeLeft = "swipe_left",
         swipeRight = "swipe_right"

    static let standard = ToggleGesture.doubleTap

    /// The gesture in force; the default is stored as an absent key.
    static var current: ToggleGesture {
        get { Prefs.string(UIPrefs.toggleGesture).flatMap(ToggleGesture.init(rawValue:)) ?? standard }
        set {
            let old = current
            Prefs.set(UIPrefs.toggleGesture, newValue == standard ? nil : newValue.rawValue)
            if old != newValue { Core.log(.ui, "settings: overlay gesture \(old.rawValue) -> \(newValue.rawValue) (three fingers)") }
        }
    }

    var title: String {
        switch self {
        case .doubleTap: return L.gestureDoubleTap.s
        case .swipeUp: return L.gestureSwipeUp.s
        case .swipeDown: return L.gestureSwipeDown.s
        case .swipeLeft: return L.gestureSwipeLeft.s
        case .swipeRight: return L.gestureSwipeRight.s
        }
    }

    /// The title inside a sentence ("… or a three-finger double tap"): a leading capital Latin letter is lowered (the
    /// other languages have none).
    var inSentence: String {
        let t = title
        guard let c = t.first, c.isASCII, c.isUppercase else { return t }
        return c.lowercased() + t.dropFirst()
    }

    /// A three-finger recognizer for this gesture.
    @MainActor func makeRecognizer(target: Any, action: Selector) -> UIGestureRecognizer {
        let direction: UISwipeGestureRecognizer.Direction
        switch self {
        case .doubleTap:
            let g = UITapGestureRecognizer(target: target, action: action)
            g.numberOfTouchesRequired = 3
            g.numberOfTapsRequired = 2
            return g
        case .swipeUp: direction = .up
        case .swipeDown: direction = .down
        case .swipeLeft: direction = .left
        case .swipeRight: direction = .right
        }
        let g = UISwipeGestureRecognizer(target: target, action: action)
        g.numberOfTouchesRequired = 3
        g.direction = direction
        return g
    }
}

/// The hidden first responder of Settings › Overlay › Keyboard Shortcut. While it is first responder the next key chord
/// is reported: a usable one, one without ⌘ ⌃ ⌥ (`needsModifier`, recording goes on) or Escape (`cancelled`). Modifier
/// keys alone are swallowed, so nothing reaches the game meanwhile. OverlayManager takes its own key commands away while
/// recording: a matching key command would take the press before this view sees it.
final class ShortcutRecorder: UIView {
    enum Event {
        case recorded(KeyShortcut)
        case needsModifier
        case cancelled
    }

    var onEvent: (@MainActor (Event) -> Void)?

    override var canBecomeFirstResponder: Bool { true }

    override func pressesBegan(_ presses: Set<UIPress>, with event: UIPressesEvent?) {
        let others = presses.filter { $0.key == nil }
        for p in presses {
            guard let k = p.key else { continue }
            let code = k.keyCode.rawValue
            if k.keyCode == .keyboardEscape {
                onEvent?(.cancelled)
            } else if (0xE0...0xE7).contains(code) || k.keyCode == .keyboardCapsLock {
                continue   // a modifier on its own: wait for the key
            } else if let s = KeyShortcut.from(k) {
                onEvent?(s.isUsable ? .recorded(s) : .needsModifier)
            }
        }
        if !others.isEmpty { super.pressesBegan(others, with: event) }
    }

    override func pressesEnded(_ presses: Set<UIPress>, with event: UIPressesEvent?) {
        let others = presses.filter { $0.key == nil }
        if !others.isEmpty { super.pressesEnded(others, with: event) }
    }

    override func pressesCancelled(_ presses: Set<UIPress>, with event: UIPressesEvent?) {
        let others = presses.filter { $0.key == nil }
        if !others.isEmpty { super.pressesCancelled(others, with: event) }
    }

    override func pressesChanged(_ presses: Set<UIPress>, with event: UIPressesEvent?) {
        let others = presses.filter { $0.key == nil }
        if !others.isEmpty { super.pressesChanged(others, with: event) }
    }
}
