// CharactersViewController.swift — the Characters tab: the character database (ModStore.characters: the game's own
// data, CharacterDatabase.swift; rebuilt on `.characters`; empty until the game built it) grouped by character, with
// search (all five languages and ids), a badge on costumes that have mods (green when one is on) and the costume's
// mods in the variant chooser (TargetViewController with every target of that costume).
//
// Order: by the character's name as read in the manager's language, in Latin letters (owner, 2026-11-08: before, the
// English name in every language): English as written, Japanese in romaji (kanji by their Japanese reading), Chinese in
// pinyin, Korean in the system's Hangul romanization (Revised Romanization; an initial ㄹ is "r"). The section index on
// the right is the first letter of that (A–Z, "#" last), so it matches what the reader would look for. Headers and rows
// show the names in the manager's language. Within a character, costumes by costume id.
//
// Each row shows the costume's portrait from the game as a small card (CharIcons: the upper-body art of the inventory
// cards; memory / disk cache while the rows are built, a request to the core for the rows that are actually
// displayed; when one arrives, `.icons` re-applies the rows and only that visible cell is re-configured), else a
// placeholder card of the same shape and size.
import UIKit

final class CharactersViewController: FormViewController {
    private let store = ModStore.shared
    private var query = ""
    private var dirty = true
    private var optionsItem: UIBarButtonItem!
    private var entries: [Entry] = []

    private struct Entry {
        /// English character name: the group key (one section per character).
        let group: String
        /// The character name in the manager's language, in Latin letters (`latin`): the order and the index letter.
        let sortKey: String
        /// Header text: the character name in the manager's language.
        let header: String
        let haystack: String
        let modded: Bool
        let costume: Costume
        var row: FormRow
        /// The row shows the costume's art (not the placeholder).
        var hasArt: Bool
    }

    /// Side of the card slot.
    private static let iconSide: CGFloat = CharIcons.cardSide
    /// Position in CharIcons' deliveries (`arrived(since:)`).
    private var iconCursor = 0
    /// Costume per row id, for icon requests of the rows being displayed.
    private var costumeByRow: [String: Costume] = [:]

    private var moddedOnly: Bool {
        get { Prefs.bool(UIPrefs.charactersModdedOnly, default: false) }
        set { Prefs.set(UIPrefs.charactersModdedOnly, bool: newValue) }
    }

    init() {
        super.init(style: .insetGrouped, searchPlaceholder: L.charactersSearchPlaceholder.s)
        title = L.tabCharacters.s
        animationLimit = 0
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    override func viewDidLoad() {
        super.viewDidLoad()
        optionsItem = UIBarButtonItem(title: L.options.s, image: UIImage(systemName: "line.3.horizontal.decrease.circle"), primaryAction: nil, menu: nil)
        optionsItem.accessibilityLabel = L.options.s
        navigationItem.rightBarButtonItem = optionsItem
        updateOptions()
        store.observe(self) { [weak self] c in
            guard let self = self else { return }
            if !c.intersection([.mods, .characters, .characterSync]).isEmpty {
                self.dirty = true
                if self.isOnScreen { self.reload() }
            } else if c.contains(.icons), !self.dirty {
                self.refreshIcons()
            }
        }
        reload()
    }

    override func viewWillAppear(_ animated: Bool) {
        super.viewWillAppear(animated)
        if dirty { reload() }
    }

    private func updateOptions() {
        optionsItem.image = UIImage(systemName: moddedOnly ? "line.3.horizontal.decrease.circle.fill" : "line.3.horizontal.decrease.circle")
        let only = UIAction(title: L.onlyCostumesWithMods.s, image: UIImage(systemName: "square.stack.3d.up")) { [weak self] _ in
            guard let self = self else { return }
            self.moddedOnly.toggle()
            self.updateOptions()
            self.apply()
        }
        only.state = moddedOnly ? .on : .off
        optionsItem.menu = UIMenu(title: "", children: [only])
    }

    private func reload() {
        dirty = false
        let lang = store.language
        // costume id -> (folders, any enabled), one pass over the targets
        var counts: [String: (Int, Bool)] = [:]
        for name in store.catalog.names {
            guard let c = store.costume(forTarget: name) else { continue }
            let vs = store.variants(of: name)
            let prev = counts[c.id] ?? (0, false)
            counts[c.id] = (prev.0 + vs.count, prev.1 || vs.contains { $0.enabled })
        }
        var out: [Entry] = []
        var byRow: [String: Costume] = [:]
        for c in store.characters.characters {
            var r = FormRow(id: "c:" + c.id, title: c.costumeName(lang), style: .subtitle)
            byRow[r.id] = c
            let hasArt = Self.setIcon(&r, CharIcons.shared.image(for: c))
            var parts = [c.ids.joined(separator: ", ")]
            if let g = c.grade { parts.append(String(repeating: "★", count: max(0, min(g, 5)))) }
            r.subtitle = parts.joined(separator: " · ")
            let (n, on) = counts[c.id] ?? (0, false)
            if n > 0 {
                r.accessory = .badge(L.modCount.n(n), on ? Palette.ok : .secondaryLabel, chevron: true)
            } else {
                r.accessory = .disclosure
            }
            r.accessibilityLabel = [c.characterName(lang), c.costumeName(lang), r.subtitle,
                                    n > 0 ? L.modCount.n(n) : nil, n > 0 ? (on ? L.oneIsOn.s : L.allOff.s) : nil]
                .compactMap { $0 }.joined(separator: ", ")
            r.action = { [weak self] in
                self?.navigationController?.pushViewController(TargetViewController(scope: .costume(c)), animated: true)
            }
            r.menu = {
                let names = ModStore.shared.characters.targetNames(for: c)
                return UIMenu(title: c.displayName(lang), children: names.map { t in
                    UIAction(title: L.copyName.f(t), image: UIImage(systemName: "doc.on.doc")) { _ in
                        ModStore.shared.copy(t)
                    }
                })
            }
            let hay = ([c.characterName(lang), c.costumeName(lang), c.character, c.costume] + c.ids
                       + Array(c.characterNames.values) + Array(c.costumeNames.values))
                .joined(separator: "\n").precomposedStringWithCanonicalMapping.lowercased()
            out.append(Entry(group: c.englishCharacterName, sortKey: Self.latin(c.characterName(lang), lang),
                             header: c.characterName(lang), haystack: hay, modded: n > 0, costume: c, row: r, hasArt: hasArt))
        }
        entries = out
        costumeByRow = byRow
        apply()
    }

    /// The costume's card, or the placeholder card of the same shape and size. Returns whether it is the art.
    @discardableResult
    private static func setIcon(_ r: inout FormRow, _ img: UIImage?) -> Bool {
        r.imageSide = iconSide
        r.image = img ?? CharIcons.placeholder
        r.symbol = nil
        r.imageSlot = nil
        return img != nil
    }

    override func willDisplayRow(_ id: String) {
        guard let c = costumeByRow[id], CharIcons.shared.image(for: c) == nil else { return }
        if CharIcons.shared.request(c) { refreshIcons() }
    }

    /// Portraits delivered since the rows were built (file names): the rows of those costumes get their card and
    /// apply() re-configures those visible cells in place (same row ids, so no snapshot and no full reload).
    private func refreshIcons() {
        let keys = CharIcons.shared.arrived(since: &iconCursor)
        guard !keys.isEmpty else { return }
        var changed = false
        for i in entries.indices where !entries[i].hasArt {
            guard let key = CharIcons.key(entries[i].costume), keys.contains(key),
                  let img = CharIcons.shared.image(for: entries[i].costume) else { continue }
            entries[i].hasArt = Self.setIcon(&entries[i].row, img)
            changed = true
        }
        guard changed else { return }
        if isOnScreen { apply() } else { dirty = true }
    }

    /// Index letter of a name in Latin letters (`latin`): its first letter A–Z, else "#".
    private static func initial(_ latin: String) -> String {
        guard let ch = latin.unicodeScalars.first(where: { CharacterSet.alphanumerics.contains($0) }),
              ("a"..."z").contains(Character(ch)) else { return "#" }
        return String(Character(ch)).uppercased()
    }

    private static var latinCache: [String: String] = [:]

    /// `name` (in `lang`) in Latin letters, lowercased and without diacritics. The reading comes from the system's
    /// tokenizer for that language (CFStringTokenizer's Latin transcription: romaji for Japanese, pinyin for Chinese);
    /// whatever it leaves as it was (Hangul, symbols) goes through the system's Any-Latin transform.
    private static func latin(_ name: String, _ lang: NameLanguage) -> String {
        let key = lang.rawValue + "\u{1}" + name
        if let v = latinCache[key] { return v }
        var text = name
        if lang != .en {
            let locale: String
            switch lang {
            case .kr: locale = "ko"
            case .jp: locale = "ja"
            case .cn: locale = "zh-Hans"
            case .tw: locale = "zh-Hant"
            case .en: locale = "en"
            }
            let cf = name as CFString
            let tok = CFStringTokenizerCreate(nil, cf, CFRangeMake(0, CFStringGetLength(cf)), kCFStringTokenizerUnitWord,
                                              Locale(identifier: locale) as CFLocale)
            var out = ""
            var t = CFStringTokenizerAdvanceToNextToken(tok)
            while !t.isEmpty {
                if let s = CFStringTokenizerCopyCurrentTokenAttribute(tok, kCFStringTokenizerAttributeLatinTranscription) as? String {
                    out += s
                } else {
                    let r = CFStringTokenizerGetCurrentTokenRange(tok)
                    out += (name as NSString).substring(with: NSRange(location: r.location, length: r.length))
                }
                t = CFStringTokenizerAdvanceToNextToken(tok)
            }
            if !out.isEmpty { text = out }
            text = text.applyingTransform(.toLatin, reverse: false) ?? text
            // Revised Romanization writes an initial ㄹ as "r" (the system's transform: "l")
            if lang == .kr, let first = name.unicodeScalars.first, (0xAC00...0xD7A3).contains(first.value),
               (first.value - 0xAC00) / 588 == 5, text.lowercased().hasPrefix("l") {
                text = "r" + text.dropFirst()
            }
        }
        let v = text.folding(options: [.diacriticInsensitive, .caseInsensitive], locale: Locale(identifier: "en_US_POSIX"))
        latinCache[key] = v
        return v
    }

    private func apply() {
        let q = query.trimmingCharacters(in: .whitespaces).precomposedStringWithCanonicalMapping.lowercased()
        var groups: [String: [Entry]] = [:]
        for e in entries {
            if moddedOnly && !e.modded { continue }
            if !q.isEmpty && !e.haystack.contains(q) { continue }
            groups[e.group, default: []].append(e)
        }
        // by the name in the manager's language, in Latin letters ("#" names last; the English name breaks ties)
        let keys = groups.mapValues { $0[0].sortKey }
        let names = groups.keys.sorted { a, b in
            let ka = keys[a]!, kb = keys[b]!
            let ia = CharactersViewController.initial(ka) == "#", ib = CharactersViewController.initial(kb) == "#"
            if ia != ib { return !ia }
            let o = ka.compare(kb, options: [.numeric])
            if o != .orderedSame { return o == .orderedAscending }
            return a.compare(b, options: [.caseInsensitive, .diacriticInsensitive, .numeric]) == .orderedAscending
        }
        var sections: [FormSection] = []
        var lastLetter = ""
        for n in names {
            let list = groups[n]!.sorted { $0.costume.id < $1.costume.id }
            let letter = CharactersViewController.initial(keys[n]!)
            let index = letter != lastLetter ? letter : nil
            lastLetter = letter
            sections.append(FormSection(id: "g:" + n, header: list[0].header, rows: list.map(\.row), indexTitle: index))
        }
        setSections(sections, animated: false)
        if store.characters.characters.isEmpty {
            // No game data. While a read runs, say so. Data never read at all is the first install's case: the game
            // builds it only once its long first asset download is done and it is ready to start, a read before that
            // fails (owner, 0.8.1: say that, and that mods can be added meanwhile). A failed read after data existed
            // points to the log.
            let reading = CharacterSync.shared.state == .building, neverRead = store.characters.game == nil
            if !reading && neverRead {
                setEmptyState(EmptyState(symbol: "hourglass", title: L.charDataNotLoaded.s, message: L.charDataFirstInstall.s))
            } else {
                setEmptyState(EmptyState(symbol: "person.crop.circle.badge.questionmark", title: L.noCharacterData.s,
                                         message: reading ? L.charDataBuilding.s : L.noCharacterDataMessage.s))
            }
        } else if sections.isEmpty {
            let onlyFilter = moddedOnly && q.isEmpty
            setEmptyState(EmptyState(symbol: onlyFilter ? "person.2.slash" : "magnifyingglass",
                                     title: onlyFilter ? L.noModdedCharacters.s : L.noResults.s,
                                     message: onlyFilter ? L.noModdedCharactersMessage.s : L.nothingMatches.f(query),
                                     buttonTitle: moddedOnly ? L.showAllCharacters.s : nil,
                                     action: { [weak self] in
                                         self?.moddedOnly = false
                                         self?.updateOptions()
                                         self?.apply()
                                     }))
        } else {
            setEmptyState(nil)
        }
    }

    override func searchTextChanged(_ text: String) {
        query = text
        apply()
    }
}
