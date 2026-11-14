// LogLine.swift — one line of bd2modloader.log, parsed. Foundation only: regtest/logline_test.swift
// compiles this file on the host.
//
// Three generations of lines can sit in one file until it rotates:
//   since 0.6.14 (core API 16)  `2026-11-06 10:31:15.480 W [main] load:   char000101 'A/char000101': …`
//                               level at column 24, thread `[main]` / `[bg]  ` at 26–31, area field at 33–40, message 41
//   0.6.13 (API 13)             `2026-11-05 20:41:53.811 I main [ui] panel opened`   thread `main` / `bg  ` at 26–29
//   up to 0.6.12                `[20:41:53] [ui] panel opened`                     time only, no level
// The first line of a session: `… boot:   ==== session start: iBD2ModManager 0.6.14 (api 16, build …), game … ====`
// (the API 13 line has the same text after the thread; the oldest format starts a session with
// `[09:22:14] BD2ModLoader 0.5.2 starting (pid 17074)`). A line in none of these shapes (a cut first line of the tail,
// a foreign line) keeps `level` and `area` nil and is shown as it is. `raw` is the line as written (Copy Log).
import Foundation

/// Severity of a log line: the level of bd2ml_log_area / bd2ml_log_at and the letter of the line format.
enum LogLevel: Int32 {
    case info = 0, warning = 1, error = 2
}

/// The area of a line: the core's closed set (bd2_area_t), the manager writes through Core.log(area, …).
enum LogArea: String, CaseIterable {
    case boot, hook, mods, load, spine, scene, tex, bake, mem, compat, chars
    case imports = "import"
    case ui, ext
}

struct LogLine {
    enum Format { case current, api13, legacy, unknown }

    let raw: String
    let format: Format
    /// "2026-11-05 20:41:53.811"; the oldest format has the time only ("20:41:53"); nil for an unknown line.
    let timestamp: Substring?
    /// nil for the oldest format (it had no level) and an unknown line.
    let level: LogLevel?
    /// "main" | "bg"
    let thread: Substring?
    /// The area field; in the older formats only the manager's "[ui] " lines have one (.ui).
    let area: LogArea?
    /// The area's name as written (an area a newer build added keeps its name here with `area` nil).
    let areaName: Substring?
    /// The text after the area field (after the "[ui] " prefix in the older formats).
    let message: Substring
    /// The session-start line: its details ("iBD2ModManager 0.6.14 (api 21, build …), game 2.38.11 (238011), …").
    let session: Substring?

    init(_ line: String) {
        raw = line
        let u = Array(line.utf8.prefix(41))
        func digit(_ i: Int) -> Bool { i < u.count && u[i] >= 0x30 && u[i] <= 0x39 }
        func byte(_ i: Int, _ b: UInt8) -> Bool { i < u.count && u[i] == b }
        func levelAt(_ i: Int) -> LogLevel? {
            guard i < u.count else { return nil }
            switch u[i] {
            case 0x49: return .info      // I
            case 0x57: return .warning   // W
            case 0x45: return .error     // E
            default: return nil
            }
        }
        // the prefixes are ASCII, so utf8 offsets are character offsets there
        let s = line.startIndex
        func at(_ n: Int) -> String.Index { line.utf8.index(s, offsetBy: n) }
        let stamped = [0, 1, 2, 3, 5, 6, 8, 9, 11, 12, 14, 15, 17, 18, 20, 21, 22].allSatisfy(digit)
            && byte(4, 0x2D) && byte(7, 0x2D) && byte(10, 0x20) && byte(13, 0x3A) && byte(16, 0x3A) && byte(19, 0x2E)
            && byte(23, 0x20) && levelAt(24) != nil && byte(25, 0x20)

        var format = Format.unknown
        var timestamp: Substring?, level: LogLevel?, thread: Substring?, area: LogArea?, areaName: Substring?
        var message = Substring(line)
        if stamped && u.count >= 41 && byte(26, 0x5B) && byte(32, 0x20) && byte(40, 0x20)
            && (u[27...31].elementsEqual("main]".utf8) || u[27...31].elementsEqual("bg]  ".utf8)),
           let colon = u[33...39].firstIndex(of: 0x3A), colon > 33, u[(colon + 1)...40].allSatisfy({ $0 == 0x20 }),
           u[33..<colon].allSatisfy({ $0 >= 0x61 && $0 <= 0x7A }) {
            // since API 16: `… L [main] area:   message`
            format = .current
            timestamp = line[s..<at(23)]; level = levelAt(24)
            thread = line[at(27)..<at(31)].prefix { $0 != "]" }
            areaName = line[at(33)..<at(colon)]
            area = LogArea(rawValue: String(areaName!))
            message = line[at(41)...]
        } else if stamped && u.count >= 31 && byte(30, 0x20)
                    && (u[26...29].elementsEqual("main".utf8) || u[26...29].elementsEqual("bg  ".utf8)) {
            // 0.6.13 (API 13): `… L main message`
            format = .api13
            timestamp = line[s..<at(23)]; level = levelAt(24)
            thread = line[at(26)..<at(30)].prefix { $0 != " " }
            message = line[at(31)...]
        } else if byte(0, 0x5B) && [1, 2, 4, 5, 7, 8].allSatisfy(digit) && byte(3, 0x3A) && byte(6, 0x3A)
                    && byte(9, 0x5D) && byte(10, 0x20) {
            // up to 0.6.12: `[HH:MM:SS] message`
            format = .legacy
            timestamp = line[at(1)..<at(9)]
            message = line[at(11)...]
        }
        if format == .api13 || format == .legacy, message.hasPrefix("[ui] ") {
            area = .ui; areaName = "ui"
            message = message.dropFirst(5)
        }
        var session: Substring?
        let head = "==== session start: ", tail = " ===="
        if format != .unknown && message.hasPrefix(head) && message.hasSuffix(tail) && message.count >= head.count + tail.count {
            session = message.dropFirst(head.count).dropLast(tail.count)
        } else if format == .legacy && message.hasPrefix("BD2ModLoader ") && message.contains(" starting (pid ") {
            session = message
        }
        self.format = format
        self.timestamp = timestamp
        self.level = level
        self.thread = thread
        self.area = area
        self.areaName = areaName
        self.message = message
        self.session = session
    }

    /// A warning or an error (the Logs page's "Warnings & Errors" filter).
    var isProblem: Bool { level == .warning || level == .error }

    /// "20:41:53.811" of the timestamp ("20:41:53" in the oldest format).
    var time: Substring? {
        guard let t = timestamp else { return nil }
        return format == .legacy ? t : t.dropFirst(11)
    }

    /// The timestamp as a date (local time, as the core writes it); nil in the oldest format (no date).
    var date: Date? {
        guard format == .current || format == .api13, let t = timestamp else { return nil }
        return LogLine.parser.date(from: String(t))
    }

    private static let parser: DateFormatter = {
        let f = DateFormatter()
        f.locale = Locale(identifier: "en_US_POSIX")
        f.dateFormat = "yyyy-MM-dd HH:mm:ss.SSS"
        return f
    }()
}
