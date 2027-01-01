// ExtensionPages.swift — pages a build may add to the manager through an optional extension (not in this repository),
// found at runtime.
//
// The extension is an Objective-C visible class named `BD2ExtensionPages` that conforms to ExtensionPageProvider; it is
// looked up with NSClassFromString. It may supply a Game Tweaks subclass with extra sections. Its class methods:
//   pages() -> [[String: Any]]                     one dictionary per page, in display order:
//                                                    "key"          String   route name, unique
//                                                    "title"        String   row title
//                                                    "systemImage"  String   SF Symbol of the row's tile
//                                                    "value"        String   optional: the row's detail text
//                                                    "tint"         UIColor  optional: the tile colour
//                                                    "placement"    String   optional: "tab" = a tab of its own
//   make(_ key: String) -> UIViewController?        a fresh page for a key (route aliases allowed), nil when unknown
// Settings lists each page as a row in a header-less section of its own at the end of its Mod Manager group; the
// panel's route contract opens one as `settings.<key>` (PanelViewController.page). A page placed as a tab is not
// listed there: the panel gives it a tab before Settings (its title and symbol in the dock, its key the tab's route
// name, PanelViewController.buildTabs). An extension calls
// ModStore.extensionStateChanged() when a value its rows show changed (`.extensions`). Without the class there are no
// pages and nothing is shown.
import UIKit

@MainActor
@objc protocol ExtensionPageProvider {
    @objc optional static var gameTweaks: GameTweaksViewController.Type { get }
    static func pages() -> [[String: Any]]
    static func make(_ key: String) -> UIViewController?
}

@MainActor
enum ExtensionPages {
    struct Page {
        let key: String
        let title: String
        let systemImage: String
        let value: String?
        let tint: UIColor?
        /// A tab of its own instead of a row of Settings.
        let isTab: Bool
    }

    /// The provider class, when this build has one.
    private static let provider: ExtensionPageProvider.Type? = NSClassFromString("BD2ExtensionPages") as? ExtensionPageProvider.Type

    /// A build can append sections to the same Game Tweaks page.
    static var gameTweaks: GameTweaksViewController.Type { provider?.gameTweaks ?? GameTweaksViewController.self }

    /// The extension's pages (read again on every call: titles follow the language, values the state).
    static var pages: [Page] {
        guard let p = provider else { return [] }
        return p.pages().compactMap { d in
            guard let key = d["key"] as? String, !key.isEmpty, let title = d["title"] as? String else { return nil }
            return Page(key: key, title: title, systemImage: d["systemImage"] as? String ?? "square.grid.2x2",
                        value: d["value"] as? String, tint: d["tint"] as? UIColor, isTab: d["placement"] as? String == "tab")
        }
    }

    /// A new page for `key`, nil when there is no extension or it does not know the key.
    static func make(_ key: String) -> UIViewController? { provider?.make(key) }
}
