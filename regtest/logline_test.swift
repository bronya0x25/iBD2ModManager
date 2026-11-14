// The Logs page's parser (ui/Sources/LogLine.swift) on the host: the three line generations, the session header of
// each, an area a newer build added, a cut first line, and the mixed fixture regtest/log3gen.txt.
//   xcrun swiftc -parse-as-library regtest/logline_test.swift ui/Sources/LogLine.swift -o logline_test
//   ./logline_test regtest/log3gen.txt
import Foundation

@main
enum LogLineTest {
    static var fails = 0

    static func check(_ ok: Bool, _ what: String, line: Int = #line) {
        if ok { print("ok   \(what)") } else { fails += 1; print("FAIL logline_test.swift:\(line): \(what)") }
    }

    static func main() {
        // ---- since API 16
        var l = LogLine("2026-11-06 10:31:21.612 W [main] load:   char061305 'Other/char061305': page 'x.png': refused")
        check(l.format == .current && l.level == .warning && l.thread == "main" && l.area == .load && l.areaName == "load",
              "API 16: level, thread, area")
        check(l.message == "char061305 'Other/char061305': page 'x.png': refused" && l.session == nil, "API 16: message")
        check(l.time == "10:31:21.612" && l.date != nil && l.isProblem, "API 16: time, date, problem")
        l = LogLine("2026-11-06 10:31:22.004 I [bg]   bake:   pass 1: nothing to do")
        check(l.format == .current && l.thread == "bg" && l.area == .bake && l.level == .info && !l.isProblem, "API 16: [bg]")
        l = LogLine("2026-11-06 10:31:45.771 E [main] import: 'Summer Pack.7z': failed")
        check(l.area == .imports && l.areaName == "import" && l.level == .error && l.message == "'Summer Pack.7z': failed", "API 16: import area")
        l = LogLine("2026-11-06 10:31:45.771 I [main] compat: keychain: 3 call(s)")
        check(l.area == .compat && l.message == "keychain: 3 call(s)", "API 16: the 7-wide area field")
        l = LogLine("2026-11-06 10:31:53.000 I [main] future: a line of an area a newer build added")
        check(l.format == .current && l.area == nil && l.areaName == "future" && l.message.hasPrefix("a line"), "API 16: unknown area keeps its name")
        l = LogLine("2026-11-06 10:31:15.480 I [main] boot:   ==== session start: iBD2ModManager 0.6.14 (api 16, build X), game 2.38.11 (238011), tz +00:00, data mode ====")
        check(l.session == "iBD2ModManager 0.6.14 (api 16, build X), game 2.38.11 (238011), tz +00:00, data mode", "API 16: session header")
        l = LogLine("2026-11-06 10:31:53.100 I [main] mods:   \u{540D}\u{524D} '\u{30D5}\u{30A9}/\u{4E2D}': in use")
        check(l.area == .mods && l.message == "\u{540D}\u{524D} '\u{30D5}\u{30A9}/\u{4E2D}': in use", "API 16: CJK message")
        l = LogLine("2026-11-06 10:31:53.100 I [main] ui:     ")
        check(l.format == .current && l.area == .ui && l.message.isEmpty, "API 16: empty message")
        for bad in ["2026-11-06 10:31:15.480 W [main] lo", "2026-11-06 10:31:15.480 X [main] load:   x",
                    "2026-11-06 10:31:15.480 W [main] Load:   x", "2026-11-06 10:31:15.480 W [mainx load:   x"] {
            check(LogLine(bad).format == .unknown && LogLine(bad).level == nil, "not a line: \(bad)")
        }

        // ---- API 13 (0.6.13)
        l = LogLine("2026-11-05 20:42:10.500 I main [ui] panel opened")
        check(l.format == .api13 && l.area == .ui && l.message == "panel opened" && l.thread == "main" && l.level == .info, "API 13: [ui] line")
        l = LogLine("2026-11-05 20:41:52.400 W bg   texture bake: pass 1 deferred")
        check(l.format == .api13 && l.area == nil && l.thread == "bg" && l.level == .warning && l.message == "texture bake: pass 1 deferred", "API 13: core line")
        l = LogLine("2026-11-05 20:41:50.120 I main ==== session start: BD2ModLoader 0.6.13 (api 13), game 2.38.11 (238011) ====")
        check(l.session == "BD2ModLoader 0.6.13 (api 13), game 2.38.11 (238011)" && l.date != nil, "API 13: session header")

        // ---- up to 0.6.12
        l = LogLine("[09:22:53] [ui] panel opened")
        check(l.format == .legacy && l.area == .ui && l.message == "panel opened" && l.level == nil && l.time == "09:22:53" && l.date == nil,
              "legacy: [ui] line")
        l = LogLine("[09:22:16] scan: 12 mod(s) registered")
        check(l.format == .legacy && l.area == nil && l.message == "scan: 12 mod(s) registered", "legacy: core line")
        l = LogLine("[09:22:14] BD2ModLoader 0.5.2 starting (pid 17074)")
        check(l.session == "BD2ModLoader 0.5.2 starting (pid 17074)", "legacy: session start")

        // ---- foreign and cut lines
        for raw in ["ge window UIWindow, 932x430)", "", "[9:22:14] x", "==== session start: x ===="] {
            let u = LogLine(raw)
            check(u.format == .unknown && u.level == nil && u.area == nil && u.session == nil && u.message == Substring(raw) && u.raw == raw,
                  "shown as it is: \"\(raw)\"")
        }

        // ---- the fixture: every line but the cut first one parses; three sessions, one per generation
        if CommandLine.arguments.count > 1, let text = try? String(contentsOfFile: CommandLine.arguments[1], encoding: .utf8) {
            let lines = text.split(separator: "\n", omittingEmptySubsequences: false).map(String.init).filter { !$0.isEmpty }
            let parsed = lines.map(LogLine.init)
            let unknown = parsed.filter { $0.format == .unknown }.count
            let sessions = parsed.compactMap { $0.session }
            check(unknown == 1 && parsed.first?.format == .unknown, "fixture: \(lines.count) lines, \(unknown) of no known format (the cut first line)")
            check(sessions.count == 3 && sessions[0].hasPrefix("BD2ModLoader 0.5.2") && sessions[1].hasPrefix("BD2ModLoader 0.6.13")
                  && sessions[2].hasPrefix("iBD2ModManager 0.6.14"), "fixture: one session per generation")
            check(Set(parsed.map { $0.format }) == [.unknown, .legacy, .api13, .current], "fixture: all three generations")
            check(parsed.filter { $0.isProblem }.count == 7, "fixture: \(parsed.filter { $0.isProblem }.count) warnings and errors")
            let areas = Set(parsed.compactMap { $0.areaName.map(String.init) })
            check(areas.isSuperset(of: ["boot", "ui", "mods", "load", "spine", "bake", "mem", "import", "chars", "scene", "compat", "future"]),
                  "fixture: areas \(areas.sorted().joined(separator: " "))")
        } else {
            check(false, "fixture: pass regtest/log3gen.txt as the first argument")
        }

        print(fails == 0 ? "logline_test: ALL OK" : "logline_test: \(fails) FAILURE(S)")
        exit(fails == 0 ? 0 : 1)
    }
}
