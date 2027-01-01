// UpdateCheck.swift — notices a newer release of iBD2ModManager and offers it (owner, 2026-11-08).
//
// The patcher site publishes versions.json (UpdateManifest.swift) at every deploy. The manager fetches it
//   * about 3 s after the overlay came up at launch,
//   * then every 12 hours while the game runs (a timer from the last attempt; when the app was suspended meanwhile it
//     fires as the app comes back),
//   * and when the app becomes active, if the last successful check is 12 hours old or more. After a failure the next
//     try waits for an activation at least an hour later (or the 12-hour timer).
// The request is a plain GET over an ephemeral URLSession: no cookies, no cache, no credentials, a fixed User-Agent
// and Accept-Language, nothing about the player or the device. If-None-Match carries the stored ETag, the timeout is
// 15 s. manager.db keeps the time of the last successful check (`ui.update_checked`), the ETag (`ui.update_etag`), the
// manifest as fetched (`ui.update_manifest`, so Settings and the sheet work offline and after a relaunch) and the
// newest version whose sheet was dismissed (`ui.update_dismissed`).
//
// "Newer" means every release above BD2UIInfo.version (numeric x.y.z), newest first. While one is known, Settings shows
// an Update Available row. The sheet (UpdateSheetController) shows once per new version and only over the open panel,
// never over the game: at once when a check finds it while the panel is open, else the next time the panel opens.
// However it goes away (Get the Update, a swipe, ×, Esc, the panel closing), the newest version it showed is recorded,
// and it shows again only for a version above that one. Pages hear of a change through ModStore (`.update`).
//
// Manual check (checkNow, the button of Settings › Version): at once, whatever the 12-hour and 1-hour waits say, with
// the stored ETag as always (a 304 is a success: the stored manifest stands). When an automatic check is in flight it
// waits for that one's answer instead of sending a second request. A tap while a manual check waits is ignored. The
// answer comes no sooner than `manualMinSpin` after the tap, so the button's spinner is seen even after a quick 304,
// and a sheet that is due shows a moment after the answer's toast instead of 0.3 s after the answer.
//
// BD2UI_PREVIEW_UPDATE=sample (tools/ui_preview.sh and tools/sim_preview.sh --update sample): a built-in manifest with
// two newer releases stands in for the fetched one. Nothing is requested and nothing is stored, and a manual check
// answers with the sample after `previewDelay`. The sheet does not show by itself while a preview host drives the
// panel through its route key (the route `settings.update` opens it).
// Log lines: `ui:     update: …`.
import UIKit

@MainActor
final class UpdateCheck {
    static let shared = UpdateCheck()

    static let manifestURL = ProjectSite.gitlab.manifestURL
    private static let launchDelay: TimeInterval = 3
    private static let interval: TimeInterval = 12 * 3600
    private static let retryAfterFailure: TimeInterval = 3600
    private static let timeout: TimeInterval = 15
    /// A larger answer is not a versions.json.
    private static let maxBytes = 2 << 20
    /// A manual check's spinner turns at least this long, then its answer comes.
    private static let manualMinSpin: TimeInterval = 0.8
    /// The preview's stand-in for a manual check's request.
    private static let previewDelay: TimeInterval = 1.5
    /// A sheet that a manual check made due shows this long after its toast.
    private static let sheetAfterToast: TimeInterval = 1.0

    private static let session: URLSession = {
        let c = URLSessionConfiguration.ephemeral
        c.httpCookieAcceptPolicy = .never
        c.httpShouldSetCookies = false
        c.httpCookieStorage = nil
        c.urlCredentialStorage = nil
        c.urlCache = nil
        c.requestCachePolicy = .reloadIgnoringLocalCacheData
        c.timeoutIntervalForRequest = timeout
        c.timeoutIntervalForResource = timeout
        return URLSession(configuration: c)
    }()

    /// The version this manager is (and its loader: they are one dylib).
    static var current: ReleaseVersion? { ReleaseVersion(BD2UIInfo.version) }

    /// The releases above this one, newest first (empty: up to date, or nothing known yet).
    private(set) var newer: [UpdateManifest.Release] = []
    var latest: UpdateManifest.Release? { newer.first }

    /// The manifest in effect: the last one fetched (from manager.db at launch), or the preview's sample.
    private var manifest: UpdateManifest?
    private let preview: Bool
    /// The preview's stand-in for `ui.update_dismissed` (nothing is stored there).
    private var previewDismissed: String?
    /// The overlay is up: the launch check is scheduled.
    private var launched = false
    /// The launch check has started: activations may check from now on.
    private var running = false
    private var inFlight = false
    private var lastFailure: Date?
    private var timer: Timer?
    /// The sheet on screen and the newest version it shows.
    private weak var sheet: UIViewController?
    private var sheetVersion: String?

    /// What a manual check found (Settings shows it as a toast).
    enum ManualResult: Sendable {
        case upToDate
        case newer(String)
        case failed
    }

    private struct Manual {
        /// Where it was asked for, for the log ("settings").
        let source: String
        let started: CFTimeInterval
        let completion: @MainActor (ManualResult) -> Void
        /// It found an automatic check in flight and waits for that one's answer.
        let joined: Bool
        /// The answer made a sheet due while the panel is open: it shows after the toast.
        var sheetAfter = false
    }

    /// The manual check waiting for its answer.
    private var manual: Manual?

    /// A manual check waits for its answer (Settings › Version shows a spinner in place of its button).
    var manualChecking: Bool { manual != nil }

    private init() {
        preview = ProcessInfo.processInfo.environment["BD2UI_PREVIEW_UPDATE"] == "sample"
        if preview {
            if let c = Self.current { apply(UpdateManifest.sample(above: c)) }
        } else if let text = Prefs.string(UIPrefs.updateManifest) {
            do {
                apply(try UpdateManifest(data: Data(text.utf8)))
            } catch {
                Core.log(.ui, "update: the stored versions.json is not readable (\(UpdateManifest.describe(error))); dropped",
                         level: .warning)
                Prefs.set(UIPrefs.updateManifest, nil)
                Prefs.set(UIPrefs.updateETag, nil)
            }
        }
    }

    private func apply(_ m: UpdateManifest) {
        manifest = m
        let list = Self.current.map { m.newer(than: $0) } ?? []
        let changed = list.map(\.version) != newer.map(\.version)
        newer = list
        if changed { ModStore.shared.updateChanged() }
    }

    // ---- entry points (OverlayManager, Entry.swift) ----

    /// The overlay has come up (once per launch): the first check follows about 3 s later.
    func overlayInstalled() {
        guard !launched else { return }
        launched = true
        if preview {
            Core.log(.ui, "update: the preview's sample versions.json stands in (BD2UI_PREVIEW_UPDATE); nothing is requested or stored; "
                     + verdict())
            return
        }
        schedule(after: Self.launchDelay, reason: "launch")
    }

    /// The app became active: checks when the last success is 12 hours old or more (and no failure in the last hour).
    func appDidBecomeActive() {
        guard running, !preview, !inFlight else { return }
        let now = Date()
        if let s = lastSuccess {
            let age = now.timeIntervalSince(s)
            if age >= 0 && age < Self.interval { return }
        }
        if let f = lastFailure, now.timeIntervalSince(f) < Self.retryAfterFailure { return }
        check(reason: "activation")
    }

    /// The panel has just opened: the sheet shows if a new version waits for it.
    func panelOpened() {
        guard sheetDue else { return }
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.5) {
            MainActor.assumeIsolated { UpdateCheck.shared.showSheet(reason: "panel opened") }
        }
    }

    /// Checks now (Settings › Version's button): no 12-hour or 1-hour wait, the ETag as always. When an automatic check
    /// is in flight its answer serves. `completion` gets the answer no sooner than `manualMinSpin` after the call.
    /// False (and no completion) while a manual check already waits for its answer.
    @discardableResult
    func checkNow(from source: String, completion: @escaping @MainActor (ManualResult) -> Void) -> Bool {
        guard manual == nil else { return false }
        manual = Manual(source: source, started: CACurrentMediaTime(), completion: completion, joined: inFlight && !preview)
        ModStore.shared.updateChanged()   // the button turns into a spinner
        if preview {
            DispatchQueue.main.asyncAfter(deadline: .now() + Self.previewDelay) {
                MainActor.assumeIsolated { UpdateCheck.shared.previewAnswered() }
            }
        } else if !inFlight {
            check(reason: "manual from \(source)")
        }
        return true
    }

    /// Where the update comes from, in the browser: Settings › Update Available and the sheet's Get the Update.
    /// iPhone / iPad: the patcher page (patch the IPA again). Mac: the new release's page (the zip with bd2inject.py).
    func openPatcherPage(from source: String) {
        let known = latest.map { "\($0.version) available" } ?? "no update known"
        if ModStore.isMac, let v = latest?.version {
            Core.log(.ui, "\(source): opening the release page of \(v)")
            ModStore.shared.openWebPage(ProjectSite.gitlab.releaseURL(v))
        } else {
            Core.log(.ui, "\(source): opening the patcher page (\(known))")
            ModStore.shared.openWebPage(ProjectSite.gitlab.patcherURL)
        }
    }

    // ---- the check ----

    private var lastSuccess: Date? {
        Prefs.string(UIPrefs.updateChecked).flatMap { ISO8601DateFormatter().date(from: $0) }
    }

    private func schedule(after delay: TimeInterval, reason: String) {
        timer?.invalidate()
        let t = Timer(timeInterval: delay, repeats: false) { _ in
            MainActor.assumeIsolated { UpdateCheck.shared.check(reason: reason) }
        }
        t.tolerance = min(60, delay / 10)
        RunLoop.main.add(t, forMode: .common)
        timer = t
    }

    private func check(reason: String) {
        guard !preview, !inFlight else { return }
        running = true
        inFlight = true
        timer?.invalidate()
        timer = nil
        var req = URLRequest(url: Self.manifestURL, cachePolicy: .reloadIgnoringLocalCacheData, timeoutInterval: Self.timeout)
        req.httpMethod = "GET"
        req.httpShouldHandleCookies = false
        req.setValue("iBD2ModManager", forHTTPHeaderField: "User-Agent")
        req.setValue("en", forHTTPHeaderField: "Accept-Language")
        req.setValue("application/json", forHTTPHeaderField: "Accept")
        // only with a manifest to fall back on: a 304 says "the one you have"
        let etag = manifest == nil ? nil : Prefs.string(UIPrefs.updateETag)
        if let e = etag { req.setValue(e, forHTTPHeaderField: "If-None-Match") }
        let started = CACurrentMediaTime()
        Self.session.dataTask(with: req) { data, response, error in
            let http = response as? HTTPURLResponse
            let answer = Answer(status: http?.statusCode ?? 0, etag: http?.value(forHTTPHeaderField: "ETag"), data: data,
                                error: error.map(UpdateCheck.describe), conditional: etag != nil,
                                ms: Int((CACurrentMediaTime() - started) * 1000))
            DispatchQueue.main.async {
                MainActor.assumeIsolated { UpdateCheck.shared.finished(reason: reason, answer) }
            }
        }.resume()
    }

    private struct Answer: Sendable {
        let status: Int
        let etag: String?
        let data: Data?
        let error: String?
        let conditional: Bool
        let ms: Int
    }

    private func finished(reason: String, _ a: Answer) {
        inFlight = false
        schedule(after: Self.interval, reason: "12 h timer")
        // a manual check that came while this one was in flight waited for it: "launch + manual from settings"
        let joined = manual.flatMap { $0.joined ? " + manual from \($0.source)" : nil } ?? ""
        let what = "\(reason)\(joined), \(a.ms) ms"
        if let e = a.error { return failed(what, e) }
        switch a.status {
        case 304 where a.conditional:
            succeeded(what, "versions.json not modified since the last check")
        case 200:
            guard let d = a.data, !d.isEmpty else { return failed(what, "HTTP 200 with an empty body") }
            guard d.count <= Self.maxBytes else { return failed(what, "HTTP 200 with \(d.count / 1024) KiB, too large for versions.json") }
            let m: UpdateManifest
            do {
                m = try UpdateManifest(data: d)
            } catch {
                return failed(what, "versions.json not readable (\(UpdateManifest.describe(error)))")
            }
            guard let text = String(data: d, encoding: .utf8) else { return failed(what, "versions.json is not UTF-8") }
            Prefs.set(UIPrefs.updateManifest, text)
            Prefs.set(UIPrefs.updateETag, a.etag)
            apply(m)
            succeeded(what, "versions.json \(max(1, (d.count + 1023) / 1024)) KiB, \(m.releases.count) release(s)"
                      + (a.etag == nil ? ", no ETag" : ""))
        default:
            failed(what, "HTTP \(a.status)")
        }
    }

    private func succeeded(_ what: String, _ detail: String) {
        lastFailure = nil
        Prefs.set(UIPrefs.updateChecked, ISO8601DateFormatter().string(from: Date()))
        Core.log(.ui, "update: checked (\(what)): \(verdict()) (\(detail))" + sheetOutcome())
        answerManual(ok: true)
    }

    private func failed(_ what: String, _ why: String) {
        lastFailure = Date()
        Core.log(.ui, "update: check (\(what)) failed: \(why); the next try comes at an activation an hour from now or later"
                 + (manifest == nil ? "" : ", meanwhile the stored versions.json stands (\(verdict()))"), level: .warning)
        answerManual(ok: false)
    }

    /// The preview's manual check: the sample stands, nothing was requested.
    private func previewAnswered() {
        guard let m = manual else { return }
        let ms = Int((CACurrentMediaTime() - m.started) * 1000)
        Core.log(.ui, "update: checked (manual from \(m.source), \(ms) ms): \(verdict()) (the preview's sample versions.json, "
                 + "nothing requested)" + sheetOutcome())
        answerManual(ok: true)
    }

    /// The sheet's part of a successful check's log line. A version whose sheet is due shows it over the open panel:
    /// 0.3 s after an automatic check, after the toast when a manual check waits for this answer.
    private func sheetOutcome() -> String {
        guard let l = latest else { return "" }
        if sheet?.presentingViewController != nil { return "; the sheet is open" }
        if !sheetDue { return "; its sheet was dismissed for \(dismissed ?? l.version)" }
        guard OverlayManager.shared.isPanelVisible && !PanelRoute.isDriving else { return "; the sheet waits for the panel" }
        if manual != nil {
            manual?.sheetAfter = true
            return "; the sheet shows after the toast"
        }
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.3) {
            MainActor.assumeIsolated { UpdateCheck.shared.showSheet(reason: "check while the panel is open") }
        }
        return "; the sheet shows now"
    }

    /// Hands the waiting manual check its answer once its spinner has turned `manualMinSpin`.
    private func answerManual(ok: Bool) {
        guard let m = manual else { return }
        let result: ManualResult = ok ? latest.map { ManualResult.newer($0.version) } ?? .upToDate : .failed
        let wait = max(0, Self.manualMinSpin - (CACurrentMediaTime() - m.started))
        DispatchQueue.main.asyncAfter(deadline: .now() + wait) {
            MainActor.assumeIsolated { UpdateCheck.shared.deliverManual(result) }
        }
    }

    private func deliverManual(_ result: ManualResult) {
        guard let m = manual else { return }
        manual = nil
        ModStore.shared.updateChanged()   // the spinner turns back into the button
        m.completion(result)
        guard m.sheetAfter else { return }
        DispatchQueue.main.asyncAfter(deadline: .now() + Self.sheetAfterToast) {
            MainActor.assumeIsolated { UpdateCheck.shared.showSheet(reason: "manual check while the panel is open") }
        }
    }

    /// "up to date at 0.7.0" / "0.8.1 available, 2 newer than 0.7.0: 0.8.1, 0.8.0 beta".
    private func verdict() -> String {
        guard let l = latest else { return "up to date at \(BD2UIInfo.version)" }
        let list = newer.prefix(10).map { $0.version + ($0.prerelease ? " beta" : "") }.joined(separator: ", ")
        return "\(l.version) available, \(newer.count) newer than \(BD2UIInfo.version): \(list)"
            + (newer.count > 10 ? " (+\(newer.count - 10))" : "")
    }

    /// An error of the request in English, for the log.
    nonisolated static func describe(_ error: Error) -> String {
        let ns = error as NSError
        guard ns.domain == NSURLErrorDomain else { return Core.describe(error) }
        let text: String
        switch ns.code {
        case NSURLErrorTimedOut: text = "timed out"
        case NSURLErrorNotConnectedToInternet: text = "offline"
        case NSURLErrorDataNotAllowed: text = "no data connection allowed"
        case NSURLErrorInternationalRoamingOff: text = "roaming is off"
        case NSURLErrorCannotFindHost, NSURLErrorDNSLookupFailed: text = "host not found"
        case NSURLErrorCannotConnectToHost: text = "could not connect"
        case NSURLErrorNetworkConnectionLost: text = "the connection was lost"
        case NSURLErrorSecureConnectionFailed, NSURLErrorServerCertificateUntrusted, NSURLErrorServerCertificateHasBadDate,
             NSURLErrorServerCertificateHasUnknownRoot, NSURLErrorServerCertificateNotYetValid:
            text = "the secure connection failed"
        case NSURLErrorCancelled: text = "cancelled"
        default: text = "network error"
        }
        return "\(text) (\(ns.domain) \(ns.code))"
    }

    // ---- the sheet ----

    /// The newest version whose sheet was dismissed.
    private var dismissed: String? { preview ? previewDismissed : Prefs.string(UIPrefs.updateDismissed) }

    /// A newer version is known and its sheet has not been dismissed.
    var sheetDue: Bool {
        guard let l = latest else { return false }
        guard let d = dismissed.flatMap(ReleaseVersion.init) else { return true }
        return l.number > d
    }

    /// Presents the sheet over the open panel when a new version waits for it (`force`: the preview route, whatever
    /// was dismissed). It waits for the next opening when it cannot show now.
    func showSheet(reason: String, force: Bool = false) {
        guard sheet?.presentingViewController == nil, let l = latest else { return }
        guard force || (sheetDue && !PanelRoute.isDriving) else { return }
        let vc = UpdateSheetController.make(
            current: BD2UIInfo.version, releases: newer,
            get: { UpdateCheck.shared.openPatcherPage(from: "update") },
            finished: { UpdateCheck.shared.sheetFinished($0) })
        guard OverlayManager.shared.presentUpdateSheet(vc) else { return }
        sheet = vc
        sheetVersion = l.version
        Core.log(.ui, "update: sheet shown (\(reason)): \(BD2UIInfo.version) -> \(l.version), notes of \(newer.count) version(s)")
    }

    /// The preview route moved on: the sheet goes (and counts as dismissed, as when the panel closes under it).
    func dismissSheet() {
        guard let s = sheet, s.presentingViewController != nil, !s.isBeingDismissed else { return }
        UpdateSheetController.root(of: s)?.close("preview route")
    }

    private func sheetFinished(_ how: String) {
        guard let v = sheetVersion else { return }
        sheetVersion = nil
        sheet = nil
        if preview { previewDismissed = v } else { Prefs.set(UIPrefs.updateDismissed, v) }
        Core.log(.ui, "update: sheet dismissed (\(how)); it shows again only for a version above \(v)")
    }
}
