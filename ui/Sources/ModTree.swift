// ModTree.swift — the mods folder as an outline, for the Mods tab's Folders view (0.9.0): the folders that hold mods,
// nested as they are on disk, and under each folder its own mods grouped (by mod type). Foundation only and generic
// over the mod value, so regtest/modtree_test.swift compiles it on the host without the UI.
//
// A mod is known by its path below mods/ (ModEntry.rel): the last component is the mod's own folder, the ones before
// it are the folders it was sorted into. Only folders with a mod somewhere below appear (a folder without one is in
// "Unable to Load", ModsFolder.swift). Building the tree from a filtered list of mods gives the filtered outline: the
// folders left empty by the filter are simply not there.
//
// Order, as Finder's list view has it: in a folder, its folders first, by name (localizedStandardCompare, so
// "Pack 2" comes before "Pack 10"), then its mods, grouped in the order the caller gives the groups and by name
// inside a group.
import Foundation

/// One folder that holds mods, directly or further down. The root stands for mods/ itself (empty name and path).
struct ModFolder<Mod> {
    /// The folder's own name.
    let name: String
    /// Its path below mods/ ("Creator/2024-12"); the key of its open state.
    let path: String
    /// The folders in it that hold mods, by name.
    private(set) var folders: [ModFolder<Mod>] = []
    /// The mods directly in it, by name.
    private(set) var mods: [Mod] = []
    /// The mods in it and in every folder below.
    private(set) var count = 0
    /// How many of those are in use (the green number beside the count).
    private(set) var inUse = 0

    /// The tree of `mods`. `rel` gives a mod's path below mods/; a mod with an empty path is left out. `inUse` says
    /// which mods the folders count as in use.
    static func tree(of mods: [Mod], inUse: (Mod) -> Bool = { _ in false }, rel: (Mod) -> String) -> ModFolder<Mod> {
        let builder = Builder(name: "", path: "")
        for m in mods {
            let parts = rel(m).split(separator: "/", omittingEmptySubsequences: true).map(String.init)
            guard let own = parts.last else { continue }
            var at = builder
            for p in parts.dropLast() { at = at.child(p) }
            at.mods.append((own, m))
        }
        return builder.folder(inUse: inUse)
    }

    /// Every mod in the folder and below, folder by folder.
    func forEachMod(_ body: (Mod) -> Void) {
        mods.forEach(body)
        for f in folders { f.forEachMod(body) }
    }

    /// The paths of the folder and of every folder below it (the root's own empty path left out).
    var allPaths: [String] {
        (path.isEmpty ? [] : [path]) + folders.flatMap { $0.allPaths }
    }

    /// The folder at `path` ("" = this one), nil when there is none.
    func folder(at path: String) -> ModFolder<Mod>? {
        if path == self.path { return self }
        for f in folders where path == f.path || path.hasPrefix(f.path + "/") { return f.folder(at: path) }
        return nil
    }

    private final class Builder {
        let name: String
        let path: String
        var children: [String: Builder] = [:]
        var mods: [(String, Mod)] = []

        init(name: String, path: String) {
            self.name = name
            self.path = path
        }

        func child(_ n: String) -> Builder {
            if let c = children[n] { return c }
            let c = Builder(name: n, path: path.isEmpty ? n : path + "/" + n)
            children[n] = c
            return c
        }

        func folder(inUse: (Mod) -> Bool) -> ModFolder<Mod> {
            var f = ModFolder<Mod>(name: name, path: path)
            f.folders = children.values.map { $0.folder(inUse: inUse) }.sorted { ModFolderOrder.before($0.name, $1.name) }
            f.mods = mods.sorted { ModFolderOrder.before($0.0, $1.0) }.map { $0.1 }
            f.count = f.mods.count + f.folders.reduce(0) { $0 + $1.count }
            f.inUse = f.mods.reduce(0) { $0 + (inUse($1) ? 1 : 0) } + f.folders.reduce(0) { $0 + $1.inUse }
            return f
        }
    }
}

enum ModFolderOrder {
    /// Names as Finder sorts them; equal by that measure (case, width), the bytes decide, so the order is stable.
    static func before(_ a: String, _ b: String) -> Bool {
        switch a.localizedStandardCompare(b) {
        case .orderedAscending: return true
        case .orderedDescending: return false
        case .orderedSame: return a < b
        }
    }
}

/// One line of the outline. `depth` 0 is what lies directly in mods/.
enum ModOutlineRow<Mod, Group> {
    /// A folder, closed or open; what it holds follows at depth + 1 while it is open.
    case folder(ModFolder<Mod>, depth: Int, open: Bool)
    /// The heading of one group of a folder's own mods (`folder`: that folder's path, "" for mods/).
    case group(Group, count: Int, folder: String, depth: Int)
    case mod(Mod, depth: Int)
}

enum ModOutline {
    /// The lines the outline shows: what lies in `root`, and below every open folder what lies in it. `open`: the
    /// paths of the open folders; `allOpen` opens every folder (a search or a filter shows what it found). A folder's
    /// own mods come after its folders, one heading per group that has any, in the order of `groups`.
    static func rows<Mod, Group: Hashable>(of root: ModFolder<Mod>, open: Set<String>, allOpen: Bool = false,
                                           groups: [Group], group: (Mod) -> Group) -> [ModOutlineRow<Mod, Group>] {
        var out: [ModOutlineRow<Mod, Group>] = []
        func add(_ f: ModFolder<Mod>, depth: Int) {
            for sub in f.folders {
                let isOpen = allOpen || open.contains(sub.path)
                out.append(.folder(sub, depth: depth, open: isOpen))
                if isOpen { add(sub, depth: depth + 1) }
            }
            guard !f.mods.isEmpty else { return }
            let by = Dictionary(grouping: f.mods, by: group)
            for g in groups {
                guard let ms = by[g], !ms.isEmpty else { continue }
                out.append(.group(g, count: ms.count, folder: f.path, depth: depth))
                for m in ms { out.append(.mod(m, depth: depth)) }
            }
        }
        add(root, depth: 0)
        return out
    }
}
