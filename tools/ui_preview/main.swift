// tools/ui_preview.sh host: a bare Mac Catalyst app with one plain window (stands in for Unity's), which dlopens the loader dylib,
// opens the mod manager panel and snapshots each tab into PNGs (no screen-recording permission needed).
// tools/sim_preview.sh builds the same file for the iOS simulator without BD2_DYLIB: the loader then comes in by the
// load command web/bd2ipa.mjs adds, as in the game, and nothing is driven (the app stays open for a person or a test).
import UIKit

let env = ProcessInfo.processInfo.environment
let dylibPath = env["BD2_DYLIB"] ?? ""
let outDir = env["BD2_SNAP_DIR"] ?? NSTemporaryDirectory()
let tabs = (env["BD2_TABS"] ?? "mods,characters,log,settings").split(separator: ",").map(String.init)

final class AppDelegate: UIResponder, UIApplicationDelegate {
    func application(_ application: UIApplication, configurationForConnecting s: UISceneSession,
                     options: UIScene.ConnectionOptions) -> UISceneConfiguration {
        let c = UISceneConfiguration(name: nil, sessionRole: s.role)
        c.delegateClass = SceneDelegate.self
        return c
    }
}

final class SceneDelegate: UIResponder, UIWindowSceneDelegate {
    var window: UIWindow?
    func scene(_ scene: UIScene, willConnectTo session: UISceneSession, options: UIScene.ConnectionOptions) {
        guard let ws = scene as? UIWindowScene else { return }
        // BD2_PREVIEW_SIZE "WxH" (ui_preview.sh --size), e.g. 430x932 for an iPhone held upright; default 1280x800
        let dims = (ProcessInfo.processInfo.environment["BD2_PREVIEW_SIZE"] ?? "").split(separator: "x").compactMap { Double($0) }
        let size = dims.count == 2 ? CGSize(width: dims[0], height: dims[1])
            : ProcessInfo.processInfo.isMacCatalystApp ? CGSize(width: 1280, height: 800) : ws.coordinateSpace.bounds.size   // simulator: the screen
        ws.sizeRestrictions?.minimumSize = size
        ws.sizeRestrictions?.maximumSize = size
        let w = UIWindow(windowScene: ws)
        let vc = UIViewController()
        vc.view.backgroundColor = UIColor(red: 0.20, green: 0.32, blue: 0.45, alpha: 1)
        let l = UILabel(); l.text = "game view stand-in"; l.textColor = .white; l.font = .systemFont(ofSize: 40, weight: .bold)
        l.sizeToFit(); l.center = CGPoint(x: size.width / 2, y: size.height / 2); vc.view.addSubview(l)
        w.rootViewController = vc
        w.makeKeyAndVisible()
        window = w
        guard !dylibPath.isEmpty else { return }   // sim_preview.sh: loaded at launch, nothing to drive
        DispatchQueue.main.asyncAfter(deadline: .now() + 1.0) { Driver.start(scene: ws) }
    }
}

enum Driver {
    static var scene: UIWindowScene!
    static func log(_ s: String) { FileHandle.standardError.write((s + "\n").data(using: .utf8)!) }

    static func start(scene s: UIWindowScene) {
        scene = s
        guard let h = dlopen(dylibPath, RTLD_NOW) else { log("dlopen failed: \(String(cString: dlerror()))"); exit(2) }
        log("dylib loaded")
        typealias Fn = @convention(c) () -> Void
        guard let toggleSym = dlsym(h, "bd2ui_toggle") else { log("no bd2ui_toggle"); exit(3) }
        let toggle = unsafeBitCast(toggleSym, to: Fn.self)
        snapshot("0-before")
        UserDefaults.standard.set(tabs.first ?? "mods", forKey: "bd2ml.ui.tab")
        toggle()
        var i = 0
        func next() {
            if i >= tabs.count { DispatchQueue.main.asyncAfter(deadline: .now() + 0.5) { toggle(); DispatchQueue.main.asyncAfter(deadline: .now() + 1) { snapshot("9-closed"); log("done"); exit(0) } }; return }
            UserDefaults.standard.set(tabs[i], forKey: "bd2ml.ui.tab")
            let name = "\(i + 1)-\(tabs[i])"
            DispatchQueue.main.asyncAfter(deadline: .now() + 2.0) { snapshot(name); i += 1; next() }
        }
        DispatchQueue.main.asyncAfter(deadline: .now() + 1.0) { next() }
    }

    static func snapshot(_ name: String) {
        let size = scene.coordinateSpace.bounds.size
        // Mac Catalyst moves a form or page sheet (the user agreement, the update sheet) into a window of its own
        // (_UIBridgedPresentationWindow: an AppKit sheet on the window), which is not one of the scene's windows. Those
        // are drawn over the scene, centred at its top as AppKit attaches a sheet; the image widens for a wider one.
        var sheets: [UIWindow] = []
        for w in scene.windows {
            var vc = w.rootViewController?.presentedViewController
            while let p = vc {
                if let pw = p.viewIfLoaded?.window, !scene.windows.contains(pw), !sheets.contains(pw) { sheets.append(pw) }
                vc = p.presentedViewController
            }
        }
        let width = max(size.width, sheets.map { $0.bounds.width }.max() ?? 0)
        let height = max(size.height, sheets.map { $0.bounds.height }.max() ?? 0)
        let dx = (width - size.width) / 2
        let r = UIGraphicsImageRenderer(size: CGSize(width: width, height: height))
        let img = r.image { ctx in
            if width > size.width || height > size.height {
                UIColor.black.setFill()
                ctx.fill(CGRect(x: 0, y: 0, width: width, height: height))
            }
            for w in scene.windows.sorted(by: { $0.windowLevel.rawValue < $1.windowLevel.rawValue }) where !w.isHidden {
                w.drawHierarchy(in: w.frame.offsetBy(dx: dx, dy: 0), afterScreenUpdates: true)
            }
            for s in sheets {
                let frame = CGRect(x: (width - s.bounds.width) / 2, y: 0, width: s.bounds.width, height: s.bounds.height)
                s.drawHierarchy(in: frame, afterScreenUpdates: true)
                UIColor.gray.withAlphaComponent(0.6).setStroke()
                UIBezierPath(rect: frame.insetBy(dx: 0.5, dy: 0.5)).stroke()
            }
        }
        let url = URL(fileURLWithPath: outDir).appendingPathComponent("\(name).png")
        try? img.pngData()?.write(to: url)
        log("snapshot \(url.path) windows=\(scene.windows.count)")
        if env["BD2_DUMP"] != nil {
            func walk(_ v: UIView, _ d: Int) {
                let n = String(describing: type(of: v))
                if n.contains("TabBar") || n.contains("Tab") && d < 40 {
                    log(String(repeating: " ", count: d) + "\(n) frame=\(v.convert(v.bounds, to: nil)) hidden=\(v.isHidden) alpha=\(v.alpha)")
                }
                for s in v.subviews { walk(s, d + 1) }
            }
            for w in scene.windows { log("window \(type(of: w)) level=\(w.windowLevel.rawValue) hidden=\(w.isHidden) trait=\(w.traitCollection.horizontalSizeClass.rawValue) idiom=\(w.traitCollection.userInterfaceIdiom.rawValue)"); walk(w, 0) }
        }
    }
}

UIApplicationMain(CommandLine.argc, CommandLine.unsafeArgv, nil, NSStringFromClass(AppDelegate.self))
