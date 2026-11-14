// UpdateManifest.swift — versions.json of the patcher site as the update check reads it (UpdateCheck.swift). Foundation
// only: regtest/update_test.swift compiles this file on the host.
//
// The site writes the file at every deploy, schema 1, its releases newest first:
//   {"schema":1,"page":"…","latest":"0.7.0","loader":{…},
//    "versions":[{"version":"0.7.0","tag":"v0.7.0","date":"2026-11-08","prerelease":true,"title":"…",
//                 "blocks":[{"kind":"text" | "heading" | "item","text":"…"}]}]}
// Only `schema` and `versions` are read. Unknown fields are ignored, an entry whose version is not a plain x.y.z is
// skipped, a block of an unknown kind is shown as a paragraph and an empty block is dropped. Another schema number is an
// error: the manager then keeps what it had.
import Foundation

/// A release number "x.y.z", compared part by part as numbers (0.10.0 is above 0.9.9).
struct ReleaseVersion: Comparable, CustomStringConvertible {
    let parts: [Int]

    init?(_ text: String) {
        let p = text.split(separator: ".", omittingEmptySubsequences: false)
        guard p.count == 3 else { return nil }
        var parts: [Int] = []
        for c in p {
            guard !c.isEmpty, c.count <= 9, c.utf8.allSatisfy({ $0 >= 0x30 && $0 <= 0x39 }), let n = Int(c) else { return nil }
            parts.append(n)
        }
        self.parts = parts
    }

    static func < (a: ReleaseVersion, b: ReleaseVersion) -> Bool { a.parts.lexicographicallyPrecedes(b.parts) }

    var description: String { parts.map(String.init).joined(separator: ".") }
}

struct UpdateManifest {
    struct Block: Equatable {
        enum Kind { case heading, item, text }
        let kind: Kind
        let text: String
    }

    struct Release {
        let version: String
        let number: ReleaseVersion
        /// "2026-11-08" as written (nil when absent).
        let date: String?
        let prerelease: Bool
        let title: String
        let blocks: [Block]
    }

    static let schema = 1

    /// Every release with a usable version, newest first.
    let releases: [Release]

    enum ParseError: Error {
        case shape(String)
        case schema(Int?)
    }

    init(data: Data) throws {
        let raw: Raw
        do {
            raw = try JSONDecoder().decode(Raw.self, from: data)
        } catch let e as DecodingError {
            throw ParseError.shape(Self.describe(e))
        }
        guard raw.schema == Self.schema else { throw ParseError.schema(raw.schema) }
        guard let versions = raw.versions else { throw ParseError.shape("no versions") }
        releases = versions.compactMap { r -> Release? in
            guard let v = r.version, let n = ReleaseVersion(v) else { return nil }
            let blocks = (r.blocks ?? []).compactMap { b -> Block? in
                let text = (b.text ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
                guard !text.isEmpty else { return nil }
                switch b.kind {
                case "heading": return Block(kind: .heading, text: text)
                case "item": return Block(kind: .item, text: text)
                default: return Block(kind: .text, text: text)
                }
            }
            return Release(version: v, number: n, date: r.date, prerelease: r.prerelease ?? false,
                           title: (r.title ?? "").trimmingCharacters(in: .whitespacesAndNewlines), blocks: blocks)
        }.sorted { $0.number > $1.number }
    }

    /// The releases above `current`, newest first.
    func newer(than current: ReleaseVersion) -> [Release] {
        releases.filter { $0.number > current }
    }

    /// A parse error in English, for the log.
    static func describe(_ error: Error) -> String {
        switch error {
        case ParseError.shape(let s): return s
        case ParseError.schema(let n): return n.map { "schema \($0), this manager reads schema \(schema)" } ?? "no schema"
        default: return "\(error)"
        }
    }

    private static func describe(_ e: DecodingError) -> String {
        func path(_ c: DecodingError.Context) -> String {
            let p = c.codingPath.map { $0.intValue.map { "[\($0)]" } ?? "." + $0.stringValue }.joined()
            return p.hasPrefix(".") ? String(p.dropFirst()) : p
        }
        switch e {
        case .dataCorrupted(let c): return c.codingPath.isEmpty ? "not JSON" : "unexpected value at \(path(c))"
        case .typeMismatch(_, let c), .valueNotFound(_, let c): return "unexpected value at \(path(c))"
        case .keyNotFound(let k, let c): return "missing \(c.codingPath.isEmpty ? k.stringValue : path(c) + "." + k.stringValue)"
        @unknown default: return "not readable"
        }
    }

    private struct Raw: Decodable {
        struct RawBlock: Decodable {
            let kind: String?
            let text: String?
        }
        struct RawRelease: Decodable {
            let version: String?
            let date: String?
            let prerelease: Bool?
            let title: String?
            let blocks: [RawBlock]?
        }
        let schema: Int?
        let versions: [RawRelease]?
    }

    // ---- the preview hosts' sample (BD2UI_PREVIEW_UPDATE=sample) ----

    /// Two releases above `current` (a minor and a patch step, the patch one a beta) and `current` itself, with
    /// headings, items and paragraphs, as versions.json would carry them.
    static func sample(above current: ReleaseVersion) -> UpdateManifest {
        let c = current.parts
        let minor = "\(c[0]).\(c[1] + 1).0", patch = "\(c[0]).\(c[1]).\(c[2] + 1)"
        let json = """
        {"schema":1,"page":"https://bronya0x25.gitlab.io/iBD2ModManager/","latest":"\(minor)","versions":[
         {"version":"\(minor)","tag":"v\(minor)","date":"2026-12-14","prerelease":false,
          "title":"Faster imports and a calmer Mods tab","blocks":[
           {"kind":"text","text":"This release makes large mod packs quicker to bring in and easier to find your way around."},
           {"kind":"heading","text":"What's new"},
           {"kind":"item","text":"Importing a pack of several hundred mods takes about half the time it did."},
           {"kind":"item","text":"The Mods tab remembers where you were when you come back to it."},
           {"kind":"item","text":"Characters show every costume in the order the game uses."},
           {"kind":"heading","text":"Fixes"},
           {"kind":"item","text":"A cutscene mod no longer shows the original art for a moment when the scene starts."},
           {"kind":"item","text":"The floating button stays where you left it after the game rotates."},
           {"kind":"text","text":"If something goes wrong, open Settings › Export Diagnostics and attach the zip to an issue."}]},
         {"version":"\(patch)","tag":"v\(patch)","date":"2026-11-22","prerelease":true,
          "title":"Beta: smoother live previews","blocks":[
           {"kind":"item","text":"The live preview starts faster and keeps its place when you switch animations."},
           {"kind":"item","text":"Memory use while previewing is lower on iPhone."},
           {"kind":"text","text":"Thanks to everyone who sent diagnostics for the first beta."}]},
         {"version":"\(current)","tag":"v\(current)","date":"2026-11-08","prerelease":true,
          "title":"The version you have","blocks":[{"kind":"text","text":"Not shown: it is not newer."}]}]}
        """
        // the sample is fixed text: it always parses
        return try! UpdateManifest(data: Data(json.utf8))
    }
}
