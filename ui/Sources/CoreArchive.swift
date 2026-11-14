// CoreArchive.swift — the Swift side of the core's archive readers: 7z (bd2ml_7z_list / bd2ml_7z_extract, core/
// sevenzip.c on the LZMA SDK) and RAR (bd2ml_rar_list / bd2ml_rar_extract, core/rar.cpp on RARLAB's UnRAR; RAR4 and
// RAR5). Both pairs share one contract and one set of error codes (BD2ML_7Z_*), are plain file operations and may run
// on any thread; the importer calls them from its background queue. Names come back '/'-separated and relative; the
// core refuses the whole archive (before writing anything) when one name is unsafe ("..", absolute, control
// characters), and verifies every checksum while extracting. Unlike the zip reader, extraction is all-or-nothing into
// one folder: the importer extracts into its hidden staging folder and moves only the mod roots into place
// (ModImporter.importCoreArchive).
// Limits differ: 7z decodes a whole solid block in memory (blocks above 512 MiB are refused), RAR streams its data but
// refuses a dictionary above 768 MiB; RAR multi-volume sets and file references are not supported. Both report a
// too-large result as BD2ML_7Z_TOO_LARGE, so the message depends on the format.
import Foundation
import CBD2ML

enum CoreArchiveFormat: String {
    case sevenZip = "7z"
    case rar = "rar"
}

struct CoreArchiveEntry {
    let path: String          // '/'-separated, relative (checked by the core)
    let size: UInt64
    let isDirectory: Bool

    var components: [String] { path.split(separator: "/").map(String.init) }
    var lastComponent: String { components.last ?? "" }
    /// Same rule as ZipEntry.isJunk: macOS resource forks and Finder metadata.
    var isJunk: Bool {
        let c = components
        return c.contains("__MACOSX") || c.last == ".DS_Store" || (c.last?.hasPrefix("._") ?? false)
    }
}

/// A failed bd2ml_7z_* / bd2ml_rar_* call: the core's code and its English diagnostic (logged; the user sees a
/// localized text).
struct CoreArchiveError: LocalizedError, LogDescribable {
    let format: CoreArchiveFormat
    let code: Int
    let detail: String
    let archive: String

    /// The 7z reader reports a corrupt compressed stream (the SDK's SZ_ERROR_DATA) as BD2ML_7Z_OPEN with "<entry>:
    /// LZMA SDK error 1"; for the user that is a damaged archive like a checksum mismatch.
    private var isDataError: Bool { code == BD2ML_7Z_OPEN && detail.contains("LZMA SDK error") }

    /// Cannot read or write, or out of memory: may succeed later (ModImporter.isTransient).
    var isTransient: Bool { (code == BD2ML_7Z_OPEN && !isDataError) || code == BD2ML_7Z_IO || code == BD2ML_7Z_MEMORY }

    var errorDescription: String? {
        if isDataError { return L.archiveDamaged.f(Self.entryName(detail)) }
        switch code {
        case BD2ML_7Z_OPEN: return L.archiveOpen.f(detail)
        case BD2ML_7Z_NOT_7Z: return format == .rar ? L.rarNotARar.s : L.sevenZipNotA7z.s
        // RAR reports encrypted file data and encrypted names alike; 7z with encrypted names (-mhe=on) cannot be told
        // apart from an unsupported method (below)
        case BD2ML_7Z_ENCRYPTED: return L.zipEncrypted.f(archive)
        case BD2ML_7Z_UNSUPPORTED: return format == .rar ? L.rarUnsupported.s : L.sevenZipUnsupported.s
        case BD2ML_7Z_TOO_LARGE: return format == .rar ? L.rarTooLarge.s : L.sevenZipTooLarge.s
        case BD2ML_7Z_UNSAFE_PATH: return L.zipUnsafePath.f(detail)
        case BD2ML_7Z_CRC: return L.archiveDamaged.f(Self.entryName(detail))
        case BD2ML_7Z_MEMORY: return L.archiveMemory.s
        default: return L.archiveIO.f(detail.isEmpty ? "error \(code)" : detail)
        }
    }

    /// The core's own English diagnostic and code (the log's text).
    var logDescription: String { "\(format.rawValue) code \(code)" + (detail.isEmpty ? "" : ": \(detail)") }

    /// "x.png: CRC mismatch (damaged archive)" / "x.png: LZMA SDK error 1" / "x.png: damaged data …" -> "x.png".
    private static func entryName(_ detail: String) -> String {
        for marker in [": CRC mismatch", ": LZMA SDK error", ": damaged data"] {
            if let r = detail.range(of: marker) { return String(detail[..<r.lowerBound]) }
        }
        return detail
    }
}

enum CoreArchive {
    /// More entries than this is not a mod pack (the zip reader has the same limit).
    static let maxEntries = 200_000

    private final class Collector {
        var entries: [CoreArchiveEntry] = []
        var overflow = false
    }

    private typealias ListFn = (UnsafePointer<CChar>?, bd2ml_7z_entry_fn?, UnsafeMutableRawPointer?,
                                UnsafeMutablePointer<CChar>?, Int) -> Int32
    private typealias ExtractFn = (UnsafePointer<CChar>?, UnsafePointer<CChar>?, UInt64, bd2ml_7z_entry_fn?,
                                   UnsafeMutableRawPointer?, UnsafeMutablePointer<CChar>?, Int) -> Int32

    private static func listFn(_ f: CoreArchiveFormat) -> ListFn {
        f == .rar ? { bd2ml_rar_list($0, $1, $2, $3, $4) } : { bd2ml_7z_list($0, $1, $2, $3, $4) }
    }

    private static func extractFn(_ f: CoreArchiveFormat) -> ExtractFn {
        f == .rar ? { bd2ml_rar_extract($0, $1, $2, $3, $4, $5, $6) } : { bd2ml_7z_extract($0, $1, $2, $3, $4, $5, $6) }
    }

    /// Every entry of the archive (reads the headers only). [any thread]
    static func list(_ url: URL, format: CoreArchiveFormat) throws -> [CoreArchiveEntry] {
        let box = Collector()
        var err = [CChar](repeating: 0, count: 512)
        let cap = err.count
        let call = listFn(format)
        let rc: Int32 = withExtendedLifetime(box) {
            let ctx = Unmanaged.passUnretained(box).toOpaque()
            return url.withUnsafeFileSystemRepresentation { path -> Int32 in
                guard let path = path else { return Int32(BD2ML_7Z_OPEN) }
                return call(path, { name, size, isDir, ctx in
                    guard let name = name, let ctx = ctx else { return }
                    let c = Unmanaged<Collector>.fromOpaque(ctx).takeUnretainedValue()
                    guard c.entries.count < CoreArchive.maxEntries else { c.overflow = true; return }
                    c.entries.append(CoreArchiveEntry(path: String(cString: name), size: size, isDirectory: isDir))
                }, ctx, &err, cap)
            }
        }
        try check(rc, err, url, format)
        if box.overflow { throw ZipError.corrupt("more than \(maxEntries) entries") }
        return box.entries
    }

    /// Extracts everything below `dir` (created if needed), refusing an unpacked total above `maxTotal`. `progress`
    /// hears of each file written (the core's per-file callback). [any thread]
    static func extract(_ url: URL, format: CoreArchiveFormat, to dir: URL, maxTotal: UInt64,
                        progress: ImportProgress? = nil) throws {
        var err = [CChar](repeating: 0, count: 512)
        let cap = err.count
        let call = extractFn(format)
        let rc: Int32 = withExtendedLifetime(progress) {
            let ctx = progress.map { Unmanaged.passUnretained($0).toOpaque() }
            let onFile: bd2ml_7z_entry_fn? = ctx == nil ? nil : { _, _, _, ctx in
                guard let ctx = ctx else { return }
                Unmanaged<ImportProgress>.fromOpaque(ctx).takeUnretainedValue().fileWritten()
            }
            return url.withUnsafeFileSystemRepresentation { path -> Int32 in
                guard let path = path else { return Int32(BD2ML_7Z_OPEN) }
                return dir.withUnsafeFileSystemRepresentation { dest -> Int32 in
                    guard let dest = dest else { return Int32(BD2ML_7Z_IO) }
                    return call(path, dest, maxTotal, onFile, ctx, &err, cap)
                }
            }
        }
        try check(rc, err, url, format)
    }

    private static func check(_ rc: Int32, _ err: [CChar], _ url: URL, _ format: CoreArchiveFormat) throws {
        guard Int(rc) != BD2ML_7Z_OK else { return }
        let detail = String(cString: err)   // the importer's failure line logs it (CoreArchiveError.logDescription)
        throw CoreArchiveError(format: format, code: Int(rc), detail: detail, archive: url.lastPathComponent)
    }
}
