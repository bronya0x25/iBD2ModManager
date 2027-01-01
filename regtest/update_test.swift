// Host-side tests of versions.json, version ordering, and GitLab to GitHub failover.
//   xcrun swiftc -parse-as-library regtest/update_test.swift ui/Sources/{ProjectSite,UpdateManifest,UpdateFeed}.swift -o update_test
import Foundation

@main
enum UpdateTest {
    static var fails = 0

    static func check(_ ok: Bool, _ what: String, line: Int = #line) {
        if ok { print("ok   \(what)") } else { fails += 1; print("FAIL update_test.swift:\(line): \(what)") }
    }

    static func v(_ s: String) -> ReleaseVersion { ReleaseVersion(s)! }

    static func parse(_ json: String) -> Result<UpdateManifest, Error> { Result { try UpdateManifest(data: Data(json.utf8)) } }

    static func updateSites(_ json: String) async throws {
        let lab = ProjectSite.gitlab, hub = ProjectSite.github
        check(lab.repositoryURL.absoluteString == "https://bronya0x25.gitlab.io/iBD2ModManager/source"
              && lab.releaseURL("0.8.0").absoluteString == "https://bronya0x25.gitlab.io/iBD2ModManager/release/v0.8.0", "GitLab Pages redirects")
        check(hub.repositoryURL.absoluteString == "https://github.com/bronya0x25/iBD2ModManager"
              && hub.releaseURL("0.8.0").absoluteString == "https://github.com/bronya0x25/iBD2ModManager/releases/tag/v0.8.0",
              "GitHub repository and release links")

        var requests: [URLRequest] = []
        func fetch(_ cache: UpdateFeed?, gitlab: Int, github: Int = 200, gitlabBody: String? = nil) async throws -> UpdateFeed {
            requests = []
            return try await UpdateFeed.fetch(cached: cache, load: { request in
                requests.append(request)
                let url = request.url!
                let status = url == lab.manifestURL ? gitlab : github
                if status == 0 { throw URLError(.timedOut) }
                let response = HTTPURLResponse(url: url, statusCode: status, httpVersion: nil, headerFields: ["ETag": url.host!])!
                let body = url == lab.manifestURL ? gitlabBody ?? json : json
                return (Data(body.utf8), response)
            }, onFallback: { _ in })
        }

        let primary = try await fetch(nil, gitlab: 200)
        check(primary.site == lab && requests.map(\.url) == [lab.manifestURL], "GitLab success skips GitHub")
        let unchanged = try await fetch(primary, gitlab: 304)
        check(unchanged.site == lab && requests.count == 1, "GitLab 304 uses its cached file")
        let mirror = try await fetch(primary, gitlab: 0)
        check(requests.map(\.url) == [lab.manifestURL, hub.manifestURL] && mirror.site == hub
              && mirror.manifest.releases.first?.version == "0.8.0", "timeout uses GitHub even when the file names GitLab")
        check(requests.map { $0.value(forHTTPHeaderField: "If-None-Match") } == [primary.etag, nil], "GitLab ETag stays on GitLab")
        let reused = try await fetch(mirror, gitlab: 503, github: 304)
        check(reused.site == hub && requests.map { $0.value(forHTTPHeaderField: "If-None-Match") } == [nil, mirror.etag],
              "retry GitLab first, then reuse GitHub's cached file on 304")
        let malformed = try await fetch(primary, gitlab: 200, gitlabBody: "<html>")
        check(malformed.site == hub, "an unreadable response also falls back")
        let restored = try await fetch(mirror, gitlab: 200)
        check(restored.site == lab && requests.count == 1, "GitLab takes over when it recovers")
        let failure = try? await fetch(mirror, gitlab: 304, github: 502)
        check(failure == nil && requests.count == 2, "unconditional 304 and a failed mirror fail the check")
    }

    static func main() async throws {
        // ---- release numbers
        check(v("0.10.0") > v("0.9.9") && v("1.0.0") > v("0.99.99") && v("0.7.1") > v("0.7.0"), "numeric order")
        check(v("0.7.0") == v("0.7.0") && !(v("0.7.0") < v("0.7.0")), "equal")
        check(v("0.07.0") == v("0.7.0") && v("0.7.0").description == "0.7.0", "leading zeros, description")
        for bad in ["0.7", "0.7.0.1", "v0.7.0", "0.7.x", "", "0..1", "0.7.0-beta", " 0.7.0", "0.7.-1", "1.2.3456789012"] {
            check(ReleaseVersion(bad) == nil, "not a release number: '\(bad)'")
        }

        // ---- the site's shape (schema 1), with fields this build does not know
        let site = """
        {"schema":1,"page":"https://bronya0x25.gitlab.io/iBD2ModManager/","latest":"0.8.0","future":{"x":1},
         "loader":{"version":"0.8.0","tag":"v0.8.0","file":"libbd2modloader.dylib","sha256":"00"},
         "versions":[
          {"version":"0.8.0","tag":"v0.8.0","date":"2026-12-14","prerelease":false,"title":" Big one ","extra":true,
           "blocks":[{"kind":"text","text":"Intro."},{"kind":"heading","text":"What's in it"},{"kind":"item","text":"A"},
                     {"kind":"quote","text":"An unknown kind"},{"kind":"item","text":"   "},{"kind":"item"}]},
          {"version":"0.7.0","tag":"v0.7.0","date":"2026-11-08","prerelease":true,"title":"First beta","blocks":[]},
          {"version":"0.7.1","tag":"v0.7.1","prerelease":true},
          {"version":"nightly","tag":"nightly","title":"skipped"}]}
        """
        try await updateSites(site)
        switch parse(site) {
        case .success(let m):
            check(m.releases.map(\.version) == ["0.8.0", "0.7.1", "0.7.0"], "site: releases newest first, 'nightly' skipped")
            let r = m.releases[0]
            check(r.title == "Big one" && r.date == "2026-12-14" && !r.prerelease, "site: title trimmed, date, not a pre-release")
            check(r.blocks.map(\.kind) == [.text, .heading, .item, .text] && r.blocks[3].text == "An unknown kind",
                  "site: blocks, an unknown kind as a paragraph, empty ones dropped")
            check(m.releases[1].date == nil && m.releases[1].title.isEmpty && m.releases[1].blocks.isEmpty && m.releases[1].prerelease,
                  "site: an entry without date, title or blocks")
            check(m.newer(than: v("0.7.0")).map(\.version) == ["0.8.0", "0.7.1"], "newer than 0.7.0")
            check(m.newer(than: v("0.8.0")).isEmpty && m.newer(than: v("0.9.0")).isEmpty, "nothing newer than 0.8.0 or 0.9.0")
            check(m.newer(than: v("0.6.14")).count == 3, "all three newer than 0.6.14")
        case .failure(let e):
            check(false, "site: \(UpdateManifest.describe(e))")
        }

        // ---- the file the site serves today (one release, the one this test was written against)
        let today = """
        {"schema":1,"page":"https://bronya0x25.gitlab.io/iBD2ModManager/","latest":"0.7.0","loader":{"version":"0.7.0","tag":"v0.7.0","file":"libbd2modloader.dylib","sha256":"e2"},"versions":[{"version":"0.7.0","tag":"v0.7.0","date":"2026-11-08","prerelease":true,"title":"First beta: Brown Dust 2 mods on iPhone, iPad and Mac","blocks":[{"kind":"text","text":"This is the first public beta."},{"kind":"heading","text":"What's in it"},{"kind":"item","text":"English, \\ud55c\\uad6d\\uc5b4, \\u65e5\\u672c\\u8a9e."}]}]}
        """
        if case .success(let m) = parse(today) {
            check(m.releases.count == 1 && m.newer(than: v("0.7.0")).isEmpty, "today: up to date at 0.7.0")
            check(m.releases[0].blocks.last?.text == "English, 한국어, 日本語.", "today: escaped text")
        } else {
            check(false, "today: parses")
        }

        // ---- what is refused
        func refused(_ json: String, _ expect: String, _ what: String) {
            switch parse(json) {
            case .success: check(false, "\(what): refused")
            case .failure(let e):
                let d = UpdateManifest.describe(e)
                check(d.contains(expect), "\(what): \(d)")
            }
        }
        refused(#"{"schema":2,"versions":[]}"#, "schema 2, this manager reads schema 1", "another schema")
        refused(#"{"versions":[]}"#, "no schema", "no schema")
        refused(#"{"schema":1}"#, "no versions", "no versions")
        refused("<html>Not Found</html>", "not JSON", "an HTML page")
        refused(#"{"schema":1,"versions":[{"version":"0.8.0","prerelease":"yes"}]}"#, "versions[0].prerelease", "a wrong type")
        refused(#"{"schema":"1","versions":[]}"#, "schema", "schema as text")
        if case .success(let m) = parse(#"{"schema":1,"versions":[]}"#) {
            check(m.releases.isEmpty && m.newer(than: v("0.7.0")).isEmpty, "no releases: nothing newer")
        } else {
            check(false, "no releases: parses")
        }

        // ---- the preview hosts' sample
        let s = UpdateManifest.sample(above: v("0.7.0"))
        let newer = s.newer(than: v("0.7.0"))
        check(newer.map(\.version) == ["0.8.0", "0.7.1"] && newer[1].prerelease && !newer[0].prerelease,
              "sample: two newer releases, the patch one a beta")
        check(newer.allSatisfy { r in Set(r.blocks.map(\.kind)).isSuperset(of: [.item, .text]) }
              && newer[0].blocks.contains { $0.kind == .heading }, "sample: headings, items and paragraphs")
        check(!newer.flatMap { [$0.title] + $0.blocks.map(\.text) }.contains { $0.contains(";") }, "sample: no semicolons")
        check(UpdateManifest.sample(above: v("1.9.9")).newer(than: v("1.9.9")).map(\.version) == ["1.10.0", "1.9.10"],
              "sample: follows the version it is above")

        print(fails == 0 ? "update_test: ALL OK" : "update_test: \(fails) FAILURE(S)")
        exit(fails == 0 ? 0 : 1)
    }
}
