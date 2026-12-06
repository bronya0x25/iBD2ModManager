// The Mods tab's folder outline (ui/Sources/ModTree.swift) on the host: the tree of a list of mod paths, the order of
// folders and mods, the counts, the lines an open and a closed folder give, and the filtered outline.
//   xcrun swiftc -parse-as-library regtest/modtree_test.swift ui/Sources/ModTree.swift -o modtree_test
//   ./modtree_test
import Foundation

@main
enum ModTreeTest {
    static var fails = 0

    static func check(_ ok: Bool, _ what: String, line: Int = #line) {
        if ok { print("ok   \(what)") } else { fails += 1; print("FAIL modtree_test.swift:\(line): \(what)") }
    }

    /// A mod of the test: its path below mods/ and its group ("s" standing, "c" cutscene, "o" other).
    struct M { let rel: String; let g: String }

    /// The outline as text, one line per row: "2 [+] name (count)", "2 # group count", "2 name".
    static func text(_ mods: [M], open: Set<String> = [], allOpen: Bool = false) -> [String] {
        let root = ModFolder.tree(of: mods) { $0.rel }
        return ModOutline.rows(of: root, open: open, allOpen: allOpen, groups: ["s", "c", "o"]) { $0.g }.map { row in
            switch row {
            case .folder(let f, let depth, let isOpen): return "\(depth) [\(isOpen ? "-" : "+")] \(f.name) (\(f.count))"
            case .group(let g, let count, _, let depth): return "\(depth) # \(g) \(count)"
            case .mod(let m, let depth): return "\(depth) \((m.rel as NSString).lastPathComponent)"
            }
        }
    }

    static func main() {
        let mods = [
            M(rel: "loose b", g: "c"), M(rel: "loose a", g: "s"), M(rel: "Loose C", g: "s"),
            M(rel: "Yuki/2024-12/elpis", g: "s"), M(rel: "Yuki/2024-12/loen cut", g: "c"), M(rel: "Yuki/2024-11/shop", g: "s"),
            M(rel: "Yuki/free", g: "o"), M(rel: "Pack 10/x", g: "s"), M(rel: "Pack 2/y", g: "s"), M(rel: "pack 3/z", g: "s"),
            M(rel: "A/B/C/D/E/F/G/deep", g: "s"), M(rel: "", g: "s"), M(rel: "/", g: "s"),
        ]
        let root = ModFolder.tree(of: mods) { $0.rel }
        check(root.count == 11 && root.mods.count == 3 && root.name.isEmpty && root.path.isEmpty, "the root holds 11 mods, 3 of them its own (empty paths left out)")
        check(root.folders.map(\.name) == ["A", "Pack 2", "pack 3", "Pack 10", "Yuki"], "folders in Finder's order: \(root.folders.map(\.name))")
        check(root.folder(at: "Yuki")?.count == 4 && root.folder(at: "Yuki/2024-12")?.mods.count == 2, "counts below a folder")
        check(root.folder(at: "Yuki/2024-12")?.path == "Yuki/2024-12" && root.folder(at: "Yuki/2024")?.path == nil && root.folder(at: "")?.count == 11, "a folder by its path")
        check(root.folder(at: "A/B/C/D/E/F/G")?.mods.count == 1 && root.folder(at: "A")?.count == 1, "seven folders deep")
        check(Set(root.allPaths).count == 13 && root.allPaths.contains("A/B/C/D") && !root.allPaths.contains(""), "every folder's path: \(root.allPaths.count)")
        var seen = 0; root.forEachMod { _ in seen += 1 }
        check(seen == 11, "forEachMod visits every mod once")

        // everything closed: the top folders, then the root's own mods under their group headings, by name
        check(text(mods) == ["0 [+] A (1)", "0 [+] Pack 2 (1)", "0 [+] pack 3 (1)", "0 [+] Pack 10 (1)", "0 [+] Yuki (4)",
                             "0 # s 2", "0 loose a", "0 Loose C", "0 # c 1", "0 loose b"], "closed: \(text(mods))")
        // one folder open: its folders first, then its own mods, one level in
        check(Array(text(mods, open: ["Yuki"])[4...9]) == ["0 [-] Yuki (4)", "1 [+] 2024-11 (1)", "1 [+] 2024-12 (2)", "1 # o 1", "1 free", "0 # s 2"],
              "an open folder: \(text(mods, open: ["Yuki"]))")
        let yuki = text(mods, open: ["Yuki", "Yuki/2024-12"])
        check(Array(yuki[4...11]) == ["0 [-] Yuki (4)", "1 [+] 2024-11 (1)", "1 [-] 2024-12 (2)", "2 # s 1", "2 elpis", "2 # c 1", "2 loen cut", "1 # o 1"],
              "open folders: \(yuki)")
        // an open folder inside a closed one shows nothing
        check(text(mods, open: ["Yuki/2024-12"]) == text(mods), "an open folder inside a closed one stays hidden")
        // all open (a search): every folder and every mod is a line
        let all = text(mods, allOpen: true)
        check(all.filter { $0.contains("[+]") }.isEmpty && all.filter { $0.contains("[-]") }.count == 13, "all open: 13 open folders")
        check(all.filter { !$0.contains("[") && !$0.contains("#") }.count == 11, "all open: 11 mods")
        check(all.first == "0 [-] A (1)" && all[1] == "1 [-] B (1)" && all.contains("7 deep"), "all open: depth follows the folders")

        // a filtered list gives the filtered outline: folders left empty are not there, counts are of what is left
        let cut = mods.filter { $0.g == "c" }
        check(text(cut, allOpen: true) == ["0 [-] Yuki (1)", "1 [-] 2024-12 (1)", "2 # c 1", "2 loen cut", "0 # c 1", "0 loose b"], "filtered: \(text(cut, allOpen: true))")
        check(text([]) == [], "no mods, no lines")

        // how many mods of a folder are in use: its own and those of every folder below. None without the closure.
        check(root.inUse == 0 && root.folder(at: "Yuki")?.inUse == 0, "no mod counts as in use unless the caller says so")
        let on: Set<String> = ["loose a", "Yuki/2024-12/elpis", "Yuki/2024-12/loen cut", "Yuki/free", "A/B/C/D/E/F/G/deep"]
        let used = ModFolder.tree(of: mods, inUse: { on.contains($0.rel) }) { $0.rel }
        check(used.inUse == 5 && used.count == 11, "in use in the whole tree: \(used.inUse)")
        check(used.folder(at: "Yuki")?.inUse == 3 && used.folder(at: "Yuki/2024-12")?.inUse == 2 && used.folder(at: "Yuki/2024-11")?.inUse == 0,
              "in use below a folder, and none in a folder without one")
        check(used.folder(at: "A")?.inUse == 1 && used.folder(at: "A/B/C/D/E/F/G")?.inUse == 1 && used.folder(at: "Pack 2")?.inUse == 0, "in use seven folders deep")
        let usedCut = ModFolder.tree(of: cut, inUse: { on.contains($0.rel) }) { $0.rel }
        check(usedCut.folder(at: "Yuki")?.inUse == 1 && usedCut.inUse == 1, "filtered: in use among what is left")

        // names that differ only by case keep a fixed order, whatever order the mods come in
        let twins = [M(rel: "x/Mod", g: "s"), M(rel: "x/mod", g: "s"), M(rel: "X/other", g: "s")]
        check(text(twins, allOpen: true) == text(twins.reversed(), allOpen: true), "order does not depend on the input order")

        print(fails == 0 ? "modtree_test: ALL OK" : "modtree_test: FAILED (\(fails))")
        exit(fails == 0 ? 0 : 1)
    }
}
