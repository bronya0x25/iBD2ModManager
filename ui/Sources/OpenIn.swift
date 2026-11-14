// OpenIn.swift — importing a mod .zip, .7z or .rar that another app hands to the game (share sheet, "Open In…",
// AirDrop, Mail).
//
// The IPA declares the game as a handler for ZIP, 7z and RAR archives (CFBundleDocumentTypes with public.zip-archive
// and the imported types org.7-zip.7z-archive and com.rarlab.rar-archive, added by web/lib/bd2ipa.js) and keeps
// LSSupportsOpeningDocumentsInPlace, so iOS calls the app delegate's application(_:open:options:) with either the
// original file (security-scoped; another app's container, iCloud Drive, a file provider) or a copy it made in
// Documents/Inbox/. The game has no UIApplicationSceneManifest, so the app delegate (Unity's UnityAppController) is
// the entry point; a UIScene-based app would get scene(_:openURLContexts:) instead.
//
// HOW THE HOOK FINDS AND CHAINS THE ORIGINAL (OpenURLHook)
// The delegate object's real class (object_getClass, so an SDK's isa-swizzled subclass is covered as well) gets a new
// application:openURL:options: implementation, an IMP made from a block (imp_implementationWithBlock), installed with
// class_replaceMethod:
//  * the class implements the method itself (UnityAppController does): class_replaceMethod returns the previous IMP,
//    which the block calls for every URL that is not a .zip / .7z / .rar file, with the same self, _cmd and arguments
//    (Google sign-in callbacks, deep links … reach the game as before);
//  * the class only inherits it: the method is added to the class and forwards to the superclass's implementation,
//    looked up at call time;
//  * nobody implements it: the method is added (types from the UIApplicationDelegate protocol) and other URLs answer
//    NO; the delegate is assigned again so UIKit re-reads which optional delegate methods exist.
// A class whose current IMP is already ours is skipped, so the hook is installed once per class. It is tried from
// UIApplication.didFinishLaunchingNotification (posted right after the delegate's didFinishLaunching: the delegate
// exists, UIKit has not delivered a launch URL yet), the bootstrap's main-queue turn and every activation (a dylib
// loaded late, or a delegate class swapped by an SDK). An archive that launched the app is in the launch options too,
// so it is caught even if UIKit handed it to the delegate before the hook was in; the same path within 5 s counts once.
//
// FLOW (OpenInImporter; each step logged with an "open-in:" prefix, see Documents/bd2modloader.log)
// receive (main) -> stage (background: startAccessingSecurityScopedResource, NSFileCoordinator read, copy to
// tmp/bd2ml-open-in/<uuid>/<original name> so the original is released at once) -> wait until the core's ui-ready
// callback fired (cold launch through the share sheet) and the previous archive is done -> ModImporter.importArchive
// (background; next to a folder of the same name, never over it; zip, 7z or RAR by signature, finds the mod root by its .modfile,
// extracts safely, rejects non-mods, leaves out duplicates of installed mods when that option is on) ->
// ModStore.didImport (main thread = Unity main thread: rescan, each new mod becomes the variant in use for its target,
// import history) -> toast -> remove the staging folder and the Documents/Inbox copy. ModStore.importsRunning counts each archive
// from receipt to clean-up, so the automatic foreground rescan (AutoRescan.swift) never runs in between. A file opened
// in place that lies directly in mods/ is settled like the automatic unpacking would (ArchiveSweep
// .settleOpenedInPlace: deleted after a success, listed under "Unable to Load" after a failure), so the sweep that
// follows the import does not import it twice.
import Foundation
import UIKit
import ObjectiveC

// MARK: - Delegate hook

enum OpenURLHook {
    static let selector = NSSelectorFromString("application:openURL:options:")

    /// -[UIApplicationDelegate application:openURL:options:] as a C function (IMP).
    private typealias Fn = @convention(c) (AnyObject, Selector, AnyObject?, NSURL?, NSDictionary?) -> Bool
    /// The same without _cmd: the shape imp_implementationWithBlock expects.
    private typealias Block = @convention(block) (AnyObject, AnyObject?, NSURL?, NSDictionary?) -> Bool

    /// Our IMPs (one per hooked class) and what each forwards to.
    @MainActor private static var installed: [(imp: IMP, chain: OpenURLChain)] = []

    /// Hooks the app delegate's class if it is not hooked yet. Cheap when there is nothing to do. [main thread]
    @MainActor static func install(reason: String) {
        guard let app = OverlayManager.existingApplication, let delegate = app.delegate,
              let cls = object_getClass(delegate) else { return }
        if let current = class_getMethodImplementation(cls, selector),
           installed.contains(where: { $0.imp == current }) { return }
        let name = NSStringFromClass(cls)
        let chain = OpenURLChain(cls)
        let imp = imp_implementationWithBlock(makeBlock(chain))
        let inherited = class_getInstanceMethod(cls, selector) != nil
        chain.original = class_replaceMethod(cls, selector, imp, typeEncoding())
        installed.append((imp, chain))
        if chain.original != nil {
            Core.log(.imports, "open-in: hooked -[\(name) application:openURL:options:] (\(reason)); other URLs go to the game's implementation")
        } else if inherited {
            Core.log(.imports, "open-in: added -[\(name) application:openURL:options:] (\(reason)); other URLs go to the superclass")
        } else {
            Core.log(.imports, "open-in: added -[\(name) application:openURL:options:] (\(reason)); the delegate had none, other URLs are declined")
            app.delegate = delegate   // UIKit caches which optional delegate methods exist when the delegate is set
        }
    }

    private static func typeEncoding() -> String {
        if let p = objc_getProtocol("UIApplicationDelegate") {
            let d = protocol_getMethodDescription(p, selector, false, true)
            if let t = d.types { return String(cString: t) }
        }
        return "B@:@@@"
    }

    /// Our implementation: a .zip / .7z / .rar file goes to the importer (answered YES at once), anything else to the next
    /// IMP.
    private static func makeBlock(_ chain: OpenURLChain) -> Block {
        let sel = selector
        return { obj, app, url, options in
            if let u = url, OpenInImporter.accepts(u) {
                let key = UIApplication.OpenURLOptionsKey.openInPlace.rawValue
                let inPlace = (options?[key] as? NSNumber)?.boolValue ?? false
                OpenInImporter.deliver(u, openInPlace: inPlace, via: "openURL")
                return true
            }
            guard let next = chain.next() else { return false }
            return unsafeBitCast(next, to: Fn.self)(obj, sel, app, url, options)
        }
    }
}

/// Where one hooked class forwards everything that is not an archive. Written once at install time (main thread, before
/// the IMP can run), read by the IMP.
private final class OpenURLChain: @unchecked Sendable {
    let cls: AnyClass
    /// The implementation class_replaceMethod replaced; nil when the class had none of its own.
    var original: IMP?

    init(_ cls: AnyClass) { self.cls = cls }

    func next() -> IMP? {
        if let o = original { return o }
        guard let sup = class_getSuperclass(cls), class_getInstanceMethod(sup, OpenURLHook.selector) != nil else { return nil }
        return class_getMethodImplementation(sup, OpenURLHook.selector)
    }
}

// MARK: - Import

@MainActor
final class OpenInImporter {
    static let shared = OpenInImporter()

    private struct Item {
        let id: String          // staging folder name
        let name: String        // the file name; the mod folder is named after it
        let staged: URL         // tmp/bd2ml-open-in/<id>/<name>
        let inbox: URL?         // the system's copy in Documents/Inbox, removed afterwards
        let original: URL       // the URL that was handed over (settled afterwards when it lies directly in mods/)
    }

    private var waiting: [Item] = []
    /// Staging folders in use (receipt to clean-up).
    private var active = Set<String>()
    private var importing = false
    /// The floating button's ring: one batch from the first archive imported until the queue is empty.
    private var batch: ImportProgress?
    private var coreReady = false
    /// Recently received paths: the launch options and openURL carry the same file within one launch. A file sent
    /// again later (another try) is imported again.
    private var seen: [String: CFTimeInterval] = [:]
    private static let duplicateWindow: CFTimeInterval = 5

    private init() {}

    nonisolated static func accepts(_ url: NSURL) -> Bool {
        url.isFileURL && ModImporter.archiveExtensions.contains((url.pathExtension ?? "").lowercased())
    }

    /// From the hook (UIKit calls it on the main thread; anything else hops there).
    nonisolated static func deliver(_ url: NSURL, openInPlace: Bool, via: String) {
        if Thread.isMainThread {
            MainActor.assumeIsolated { OpenInImporter.shared.receive(url, openInPlace: openInPlace, via: via) }
        } else {
            DispatchQueue.main.async {
                MainActor.assumeIsolated { OpenInImporter.shared.receive(url, openInPlace: openInPlace, via: via) }
            }
        }
    }

    /// UIApplication.LaunchOptionsKey.url of a cold launch (Entry.swift).
    func receiveLaunchURL(_ url: NSURL) {
        guard Self.accepts(url) else { return }
        receive(url, openInPlace: false, via: "launch options")
    }

    /// The core's ui-ready callback fired: queued archives can be imported now.
    func coreDidBecomeReady() {
        guard !coreReady else { return }
        coreReady = true
        sweepStaleStaging()
        if !waiting.isEmpty { Core.log(.imports, "open-in: loader ready; importing \(waiting.count) waiting archive(s)") }
        pump()
    }

    // ---- steps ----

    private func receive(_ url: NSURL, openInPlace: Bool, via: String) {
        let u = url as URL
        let name = u.lastPathComponent.isEmpty ? "mod.\(u.pathExtension.isEmpty ? "zip" : u.pathExtension)" : u.lastPathComponent
        let key = u.standardizedFileURL.path
        let now = CACurrentMediaTime()
        seen = seen.filter { now - $0.value < Self.duplicateWindow }
        if seen[key] != nil {
            Core.log(.imports, "open-in: '\(name)' arrived again (\(via)); already handled")
            return
        }
        seen[key] = now
        let inbox = Self.inboxCopy(u)
        let id = UUID().uuidString
        active.insert(id)
        ModStore.shared.beginImport()
        let kind = inbox != nil ? "the system's copy in Documents/Inbox" : openInPlace ? "the original, opened in place" : "a file URL"
        Core.log(.imports, "open-in: '\(name)' received via \(via) (\(kind))\(coreReady ? "" : "; waits for the loader's ui-ready callback")")
        let dir = Self.stagingRoot.appendingPathComponent(id, isDirectory: true)
        DispatchQueue.global(qos: .userInitiated).async {
            let result = OpenInImporter.stage(url, name: name, into: dir)
            DispatchQueue.main.async {
                MainActor.assumeIsolated { OpenInImporter.shared.staged(result, id: id, name: name, inbox: inbox, original: u) }
            }
        }
    }

    /// Copies the file into the private staging folder while holding the security scope (and a coordinated read, which
    /// also downloads a file that is only in iCloud), then lets go of the original. [background]
    nonisolated private static func stage(_ url: NSURL, name: String, into dir: URL) -> Result<URL, Error> {
        let fm = FileManager.default
        let scoped = url.startAccessingSecurityScopedResource()
        defer { if scoped { url.stopAccessingSecurityScopedResource() } }
        do {
            try fm.createDirectory(at: dir, withIntermediateDirectories: true)
            let dest = dir.appendingPathComponent(name)
            var coordinationError: NSError?
            var copyError: Error?
            NSFileCoordinator(filePresenter: nil).coordinate(readingItemAt: url as URL, options: [.withoutChanges],
                                                             error: &coordinationError) { readable in
                do { try fm.copyItem(at: readable, to: dest) } catch { copyError = error }
            }
            if let e = coordinationError ?? copyError { throw e }
            let size = (try? fm.attributesOfItem(atPath: dest.path)[.size] as? NSNumber)?.int64Value ?? 0
            Core.log(.imports, "open-in: '\(name)' staged (\(size) bytes; security scope \(scoped ? "opened and released" : "not needed"))")
            return .success(dest)
        } catch {
            Core.log(.imports, "open-in: '\(name)': copy failed: \(Core.describe(error))", level: .error)
            return .failure(error)
        }
    }

    private func staged(_ result: Result<URL, Error>, id: String, name: String, inbox: URL?, original: URL) {
        switch result {
        case .success(let file):
            waiting.append(Item(id: id, name: name, staged: file, inbox: inbox, original: original))
            if importing { batch?.setRemaining(1 + waiting.count) }   // joins the batch already running
            pump()
        case .failure(let error):
            finish(id: id, name: name, inbox: inbox)
            Haptics.warning()
            ModStore.shared.show(L.toastImportFailedNamed.f(name, error.localizedDescription), icon: .problem)
        }
    }

    /// One archive at a time, only once the core is ready.
    private func pump() {
        guard coreReady, !importing, !waiting.isEmpty else { return }
        let item = waiting.removeFirst()
        importing = true
        let progress = batch ?? ModStore.shared.beginImportBatch(archives: 0)
        batch = progress
        progress.setRemaining(1 + waiting.count)
        Core.log(.imports, "open-in: '\(item.name)': importing")
        DispatchQueue.global(qos: .userInitiated).async {
            let report = ModImporter.importArchive(item.staged, progress: progress)
            DispatchQueue.main.async {
                MainActor.assumeIsolated { OpenInImporter.shared.imported(report, item: item) }
            }
        }
    }

    private func imported(_ report: ImportReport, item: Item) {
        let store = ModStore.shared
        batch?.archiveDone()
        // before the rescan, so "Unable to Load" already reflects it
        if item.inbox == nil { ArchiveSweep.shared.settleOpenedInPlace(item.original, report: report) }
        let outcome = report.ok ? store.didImport([report], source: .share) : ImportOutcome()
        let failed = outcome.notEnabled
        var message: String
        if report.onlyDuplicates {
            message = L.dupAllSkipped.n(report.skipped.count, ModImporter.names(report.skipped))
            Core.log(.imports, "open-in: '\(item.name)': nothing new (\(report.skipped.count) duplicate(s) of installed mods)")
        } else if report.ok {
            ThumbnailLoader.shared.invalidate()
            // mods/<folder named after the archive>[/<mod> …]
            let folder = report.rels.first.flatMap { $0.split(separator: "/").first.map(String.init) } ?? item.name
            message = (report.rels.count > 1 ? L.toastModsImported.n(report.rels.count, folder) : L.toastModImported.f(folder))
                + (failed.isEmpty ? "" : L.toastNotEnabledSuffix.n(failed.count))
            if !report.skipped.isEmpty {
                message += L.toastJoin.s + L.dupSkipped.n(report.skipped.count, ModImporter.names(report.skipped))
            }
            if let t = outcome.switchedText { message += L.toastJoin.s + t }
            Core.log(.imports, "open-in: '\(item.name)': imported into 'mods/\(folder)' (\(report.rels.count) mod(s)"
                     + (failed.isEmpty ? ")" : ", \(failed.count) could not be switched on)"), level: failed.isEmpty ? .info : .warning)
        } else {
            message = L.toastImportFailedNamed.f(item.name, report.message)
            Core.log(.imports, "open-in: '\(item.name)': not imported: \(report.logText)", level: .warning)
        }
        let clean = report.ok && failed.isEmpty
        if clean { Haptics.success() } else { Haptics.warning() }
        finish(id: item.id, name: item.name, inbox: item.inbox)
        importing = false
        store.show(message, icon: clean ? .imported : .problem)
        pump()
        if !importing, let b = batch {   // the queue is empty: the batch ends
            store.endImportBatch(b)
            batch = nil
        }
    }

    /// Removes the staging folder and the Inbox copy; the import no longer counts as running.
    private func finish(id: String, name: String, inbox: URL?) {
        let fm = FileManager.default
        try? fm.removeItem(at: Self.stagingRoot.appendingPathComponent(id, isDirectory: true))
        active.remove(id)
        var note = "open-in: '\(name)': staging copy removed"
        var level = LogLevel.info
        if let i = inbox {
            do {
                try fm.removeItem(at: i)
                note += ", Documents/Inbox/\(i.lastPathComponent) removed"
            } catch {
                note += ", Documents/Inbox/\(i.lastPathComponent) could not be removed (\(Core.describe(error)))"
                level = .warning
            }
            let dir = i.deletingLastPathComponent()
            if let rest = try? fm.contentsOfDirectory(atPath: dir.path), rest.allSatisfy({ $0 == ".DS_Store" }) {
                try? fm.removeItem(at: dir)   // an empty Inbox folder would only clutter the Files app
            }
        }
        Core.log(.imports, note, level: level)
        ModStore.shared.endImport()
    }

    // ---- places ----

    nonisolated private static var stagingRoot: URL {
        FileManager.default.temporaryDirectory.appendingPathComponent("bd2ml-open-in", isDirectory: true)
    }

    /// `url` when it is the system's copy in <Documents>/Inbox (the core's base folder is the app's Documents).
    nonisolated private static func inboxCopy(_ url: URL) -> URL? {
        var roots = [URL(fileURLWithPath: Core.baseDir, isDirectory: true)]
        if let docs = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask).first { roots.append(docs) }
        let file = url.standardizedFileURL.resolvingSymlinksInPath().path
        for r in roots {
            let inbox = r.appendingPathComponent("Inbox", isDirectory: true).standardizedFileURL.resolvingSymlinksInPath().path
            if file.hasPrefix(inbox + "/") { return url }
        }
        return nil
    }

    /// Staging folders left behind by an earlier session (killed mid-import).
    private func sweepStaleStaging() {
        let fm = FileManager.default
        guard let names = try? fm.contentsOfDirectory(atPath: Self.stagingRoot.path) else { return }
        for n in names where !active.contains(n) {
            try? fm.removeItem(at: Self.stagingRoot.appendingPathComponent(n))
        }
    }
}
