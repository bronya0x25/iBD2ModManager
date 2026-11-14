// ZipReader.swift — minimal read-only ZIP extractor (stored + deflate, ZIP64 sizes/offsets, UTF-8 / Info-ZIP unicode
// names). Foundation has no public unzip API on iOS or Mac Catalyst and Process is unavailable there, so mods are
// extracted in-house: the central directory is parsed from a memory-mapped file and deflate streams are decoded with
// the system Compression framework (COMPRESSION_ZLIB = raw RFC 1951 deflate), with CRC-32 verification.
// Extraction streams in 1 MiB chunks into a temporary file (the importer runs inside the game process, where iOS
// jetsam would kill it long before a large entry fit in memory) and stops as soon as the output passes the declared
// size, so the declared total (checked by the importer against maxTotalUncompressed) is a hard byte budget.
// Every offset/size from the archive is converted with Int(exactly:) and bounds-checked: a crafted ZIP64 value must
// raise a ZipError, never trap the Swift runtime (that would kill the game).
// Encrypted entries and other methods (deflate64, bzip2, lzma, ...) are rejected with a clear error.
import Foundation
import Compression

struct ZipEntry {
    let path: String              // sanitised, "/"-separated, no leading/trailing slash
    let isDirectory: Bool
    let isSymlink: Bool
    let method: UInt16
    let flags: UInt16
    let crc32: UInt32
    let compressedSize: UInt64
    let uncompressedSize: UInt64
    let localHeaderOffset: UInt64

    var components: [String] { path.split(separator: "/").map(String.init) }
    var lastComponent: String { components.last ?? "" }
    /// macOS resource forks, Finder metadata and similar junk that never belongs in a mod folder.
    var isJunk: Bool {
        let c = components
        return c.contains("__MACOSX") || c.last == ".DS_Store" || (c.last?.hasPrefix("._") ?? false)
    }
}

enum ZipError: LocalizedError {
    case notAZip
    case corrupt(String)
    case encrypted(String)
    case unsupportedMethod(UInt16, String)
    case crcMismatch(String)
    case unsafePath(String)
    case tooLarge

    var errorDescription: String? {
        switch self {
        // the technical detail of .corrupt stays English (it names the ZIP structure that failed)
        case .notAZip: return L.zipNotAZip.s
        case .corrupt(let s): return L.zipCorrupt.f(s)
        case .encrypted(let s): return L.zipEncrypted.f(s)
        case .unsupportedMethod(let m, let s): return L.zipMethod.f(s, "\(m)")
        case .crcMismatch(let s): return L.zipCRC.f(s)
        case .unsafePath(let s): return L.zipUnsafePath.f(s)
        case .tooLarge: return L.zipTooLarge.s
        }
    }
}

extension ZipError: LogDescribable {
    var logDescription: String {
        switch self {
        case .notAZip: return L.zipNotAZip.en
        case .corrupt(let s): return L.zipCorrupt.fen(s)
        case .encrypted(let s): return L.zipEncrypted.fen(s)
        case .unsupportedMethod(let m, let s): return L.zipMethod.fen(s, "\(m)")
        case .crcMismatch(let s): return L.zipCRC.fen(s)
        case .unsafePath(let s): return L.zipUnsafePath.fen(s)
        case .tooLarge: return L.zipTooLarge.en
        }
    }
}

final class ZipArchive {
    let url: URL
    let entries: [ZipEntry]
    private let data: Data

    static let maxTotalUncompressed: UInt64 = 2 << 30

    init(url: URL) throws {
        self.url = url
        let d = try Data(contentsOf: url, options: .alwaysMapped)
        data = d
        entries = try d.withUnsafeBytes { raw -> [ZipEntry] in try ZipArchive.parseCentralDirectory(Bytes(raw)) }
    }

    var totalUncompressedSize: UInt64 { entries.reduce(0) { $0 &+ $1.uncompressedSize } }

    // MARK: parsing

    private struct Bytes {
        let raw: UnsafeRawBufferPointer
        init(_ r: UnsafeRawBufferPointer) { raw = r }
        var count: Int { raw.count }
        func check(_ o: Int, _ n: Int) throws {
            guard o >= 0, n >= 0, o <= raw.count - n else { throw ZipError.corrupt("unexpected end of data") }
        }
        func u16(_ o: Int) throws -> UInt16 {
            try check(o, 2)
            return UInt16(raw[o]) | UInt16(raw[o + 1]) << 8
        }
        func u32(_ o: Int) throws -> UInt32 {
            try check(o, 4)
            return UInt32(raw[o]) | UInt32(raw[o + 1]) << 8 | UInt32(raw[o + 2]) << 16 | UInt32(raw[o + 3]) << 24
        }
        func u64(_ o: Int) throws -> UInt64 {
            UInt64(try u32(o)) | UInt64(try u32(o + 4)) << 32
        }
        func slice(_ o: Int, _ n: Int) throws -> UnsafeRawBufferPointer {
            try check(o, n)
            return UnsafeRawBufferPointer(rebasing: raw[o..<(o + n)])
        }
    }

    private static func parseCentralDirectory(_ b: Bytes) throws -> [ZipEntry] {
        guard b.count >= 22 else { throw ZipError.notAZip }
        // End of central directory: scan backwards over a possible archive comment (<= 64 KiB).
        var eocd = -1
        var i = b.count - 22
        let stop = max(0, b.count - 22 - 0xFFFF)
        while i >= stop {
            if try b.u32(i) == 0x0605_4B50 { eocd = i; break }
            i -= 1
        }
        guard eocd >= 0 else { throw ZipError.notAZip }
        var count = UInt64(try b.u16(eocd + 10))
        var cdSize = UInt64(try b.u32(eocd + 12))
        var cdOffset = UInt64(try b.u32(eocd + 16))
        if count == 0xFFFF || cdSize == 0xFFFF_FFFF || cdOffset == 0xFFFF_FFFF {
            // ZIP64 end of central directory locator sits right before the EOCD record.
            let loc = eocd - 20
            if loc >= 0, try b.u32(loc) == 0x0706_4B50 {
                let z64 = try b.u64(loc + 8)
                guard z64 < UInt64(b.count), try b.u32(Int(z64)) == 0x0606_4B50 else { throw ZipError.corrupt("bad ZIP64 record") }
                count = try b.u64(Int(z64) + 32)
                cdSize = try b.u64(Int(z64) + 40)
                cdOffset = try b.u64(Int(z64) + 48)
            }
        }
        guard cdOffset <= UInt64(b.count), cdSize <= UInt64(b.count) - cdOffset, count < 200_000 else {
            throw ZipError.corrupt("central directory out of range")
        }
        var entries: [ZipEntry] = []
        entries.reserveCapacity(Int(count))
        var p = Int(cdOffset)
        for _ in 0..<count {
            guard try b.u32(p) == 0x0201_4B50 else { throw ZipError.corrupt("bad central directory entry") }
            let madeBy = try b.u16(p + 4)
            let flags = try b.u16(p + 8)
            let method = try b.u16(p + 10)
            let crc = try b.u32(p + 16)
            var csize = UInt64(try b.u32(p + 20))
            var usize = UInt64(try b.u32(p + 24))
            let nameLen = Int(try b.u16(p + 28))
            let extraLen = Int(try b.u16(p + 30))
            let commentLen = Int(try b.u16(p + 32))
            let external = try b.u32(p + 38)
            var offset = UInt64(try b.u32(p + 42))
            let nameBytes = try b.slice(p + 46, nameLen)
            let entryEnd = p + 46 + nameLen + extraLen + commentLen
            let extra = try b.slice(p + 46 + nameLen, extraLen)

            var unicodeName: String?
            var e = 0
            while e + 4 <= extra.count {
                let tag = UInt16(extra[e]) | UInt16(extra[e + 1]) << 8
                let len = Int(UInt16(extra[e + 2]) | UInt16(extra[e + 3]) << 8)
                let body = e + 4
                guard body + len <= extra.count else { break }
                let eb = Bytes(UnsafeRawBufferPointer(rebasing: extra[body..<(body + len)]))
                if tag == 0x0001 {          // ZIP64 extended information: only the saturated fields, in this order
                    var q = 0
                    if usize == 0xFFFF_FFFF, q + 8 <= len { usize = try eb.u64(q); q += 8 }
                    if csize == 0xFFFF_FFFF, q + 8 <= len { csize = try eb.u64(q); q += 8 }
                    if offset == 0xFFFF_FFFF, q + 8 <= len { offset = try eb.u64(q); q += 8 }
                } else if tag == 0x7075, len > 5, extra[body] == 1 {   // Info-ZIP Unicode Path
                    unicodeName = String(bytes: UnsafeRawBufferPointer(rebasing: extra[(body + 5)..<(body + len)]), encoding: .utf8)
                }
                e = body + len
            }

            let rawName: String
            if let u = unicodeName {
                rawName = u
            } else if flags & 0x0800 != 0, let s = String(bytes: nameBytes, encoding: .utf8) {
                rawName = s
            } else {
                rawName = String(bytes: nameBytes, encoding: .utf8)
                    ?? String(bytes: nameBytes, encoding: .windowsCP1252)
                    ?? String(decoding: nameBytes, as: UTF8.self)
            }
            // Local headers always precede the central directory; a size larger than the file cannot be real.
            guard offset < cdOffset, csize <= UInt64(b.count) else { throw ZipError.corrupt("entry \(rawName) points outside the archive") }
            let isDir = rawName.hasSuffix("/") || rawName.hasSuffix("\\")
            let unixMode = (madeBy >> 8) == 3 ? UInt16(truncatingIfNeeded: external >> 16) : 0
            let isLink = unixMode & 0xF000 == 0xA000
            let path = try sanitize(rawName)
            if !path.isEmpty {
                entries.append(ZipEntry(path: path, isDirectory: isDir, isSymlink: isLink, method: method, flags: flags, crc32: crc,
                                        compressedSize: csize, uncompressedSize: usize, localHeaderOffset: offset))
            }
            p = entryEnd
        }
        return entries
    }

    /// Normalises separators and rejects absolute paths / parent references (zip-slip).
    static func sanitize(_ name: String) throws -> String {
        guard !name.contains("\0") else { throw ZipError.unsafePath(name) }
        let unified = name.replacingOccurrences(of: "\\", with: "/")
        if unified.hasPrefix("/") { throw ZipError.unsafePath(name) }
        var parts: [Substring] = []
        for c in unified.split(separator: "/", omittingEmptySubsequences: true) {
            if c == "." { continue }
            if c == ".." { throw ZipError.unsafePath(name) }
            parts.append(c)
        }
        if let first = parts.first, first.count == 2, first.hasSuffix(":") { throw ZipError.unsafePath(name) }   // "C:"
        return parts.joined(separator: "/")
    }

    // MARK: extraction

    /// Decompresses one entry into `destination` (parent folders are created). Directories and symlinks are skipped.
    /// Streams through a temporary file next to the destination, which replaces `destination` only after the size and
    /// CRC-32 checked out.
    func extract(_ entry: ZipEntry, to destination: URL) throws {
        let fm = FileManager.default
        if entry.isDirectory {
            try fm.createDirectory(at: destination, withIntermediateDirectories: true)
            return
        }
        if entry.isSymlink { return }
        if entry.flags & 0x0001 != 0 { throw ZipError.encrypted(entry.path) }
        guard entry.method == 0 || entry.method == 8 else { throw ZipError.unsupportedMethod(entry.method, entry.path) }
        guard entry.uncompressedSize < ZipArchive.maxTotalUncompressed else { throw ZipError.tooLarge }
        guard let lh = Int(exactly: entry.localHeaderOffset), let cs = Int(exactly: entry.compressedSize),
              let usize = Int(exactly: entry.uncompressedSize) else { throw ZipError.corrupt("entry \(entry.path) is out of range") }

        let dir = destination.deletingLastPathComponent()
        try fm.createDirectory(at: dir, withIntermediateDirectories: true)
        let tmp = dir.appendingPathComponent(".\(destination.lastPathComponent).bd2part-\(UUID().uuidString)")
        guard fm.createFile(atPath: tmp.path, contents: nil) else { throw ZipError.corrupt("cannot create \(tmp.lastPathComponent)") }
        var committed = false
        defer { if !committed { try? fm.removeItem(at: tmp) } }
        let out = try FileHandle(forWritingTo: tmp)
        var closed = false
        defer { if !closed { try? out.close() } }

        var crc = CRC32.start
        var written = 0
        try data.withUnsafeBytes { raw in
            let b = Bytes(raw)
            guard try b.u32(lh) == 0x0403_4B50 else { throw ZipError.corrupt("bad local header for \(entry.path)") }
            // lh <= count - 4 here, so this sum cannot overflow
            let start = lh + 30 + Int(try b.u16(lh + 26)) + Int(try b.u16(lh + 28))
            let src = try b.slice(start, cs)
            func emit(_ chunk: UnsafeRawBufferPointer) throws {
                guard chunk.count > 0 else { return }
                guard written + chunk.count <= usize else {
                    throw ZipError.corrupt("\(entry.path) expands beyond its declared size")
                }
                crc = CRC32.update(crc, chunk)
                try out.write(contentsOf: Data(chunk))
                written += chunk.count
            }
            if entry.method == 0 {
                guard cs == usize else { throw ZipError.corrupt("size mismatch for \(entry.path)") }
                var off = 0
                while off < cs {
                    let n = min(ZipArchive.chunkSize, cs - off)
                    try emit(UnsafeRawBufferPointer(rebasing: src[off..<(off + n)]))
                    off += n
                }
                return
            }
            if usize == 0 && cs <= 2 { return }   // empty deflate stream (0x03 0x00)
            try ZipArchive.inflate(src, entry: entry.path, emit: emit)
        }
        guard written == usize else {
            throw ZipError.corrupt("deflate stream of \(entry.path) decoded to \(written) of \(usize) bytes")
        }
        if CRC32.finish(crc) != entry.crc32 { throw ZipError.crcMismatch(entry.path) }
        try out.close()
        closed = true
        if rename(tmp.path, destination.path) != 0 {   // atomic replace, like Data.write(options: .atomic)
            throw ZipError.corrupt("cannot write \(destination.lastPathComponent) (errno \(errno))")
        }
        committed = true
    }

    static let chunkSize = 1 << 20

    /// Raw deflate -> `emit` in chunks of at most `chunkSize` bytes (compression_stream, COMPRESSION_ZLIB).
    private static func inflate(_ src: UnsafeRawBufferPointer, entry: String,
                                emit: (UnsafeRawBufferPointer) throws -> Void) throws {
        guard let srcBase = src.bindMemory(to: UInt8.self).baseAddress else {
            throw ZipError.corrupt("empty deflate stream for \(entry)")
        }
        let stream = UnsafeMutablePointer<compression_stream>.allocate(capacity: 1)
        defer { stream.deallocate() }
        guard compression_stream_init(stream, COMPRESSION_STREAM_DECODE, COMPRESSION_ZLIB) == COMPRESSION_STATUS_OK else {
            throw ZipError.corrupt("cannot start the deflate decoder")
        }
        defer { compression_stream_destroy(stream) }
        let dst = UnsafeMutablePointer<UInt8>.allocate(capacity: chunkSize)
        defer { dst.deallocate() }
        stream.pointee.src_ptr = srcBase
        stream.pointee.src_size = src.count
        while true {
            stream.pointee.dst_ptr = dst
            stream.pointee.dst_size = chunkSize
            let before = stream.pointee.src_size
            let status = compression_stream_process(stream, Int32(bitPattern: COMPRESSION_STREAM_FINALIZE.rawValue))
            let produced = chunkSize - stream.pointee.dst_size
            switch status {
            case COMPRESSION_STATUS_OK, COMPRESSION_STATUS_END:
                if produced > 0 { try emit(UnsafeRawBufferPointer(start: dst, count: produced)) }
                if status == COMPRESSION_STATUS_END { return }
                if produced == 0 && stream.pointee.src_size == before {
                    throw ZipError.corrupt("deflate stream of \(entry) is truncated")
                }
            default:
                throw ZipError.corrupt("deflate stream of \(entry) is invalid")
            }
        }
    }
}

enum CRC32 {
    private static let table: [UInt32] = (0..<256).map { i -> UInt32 in
        var c = UInt32(i)
        for _ in 0..<8 { c = (c & 1) != 0 ? 0xEDB8_8320 ^ (c >> 1) : c >> 1 }
        return c
    }

    /// Incremental use: `var c = CRC32.start; c = CRC32.update(c, chunk) ...; CRC32.finish(c)`.
    static let start: UInt32 = 0xFFFF_FFFF
    static func update(_ crc: UInt32, _ raw: UnsafeRawBufferPointer) -> UInt32 {
        var c = crc
        table.withUnsafeBufferPointer { t in
            for byte in raw { c = t[Int((c ^ UInt32(byte)) & 0xFF)] ^ (c >> 8) }
        }
        return c
    }
    static func finish(_ crc: UInt32) -> UInt32 { crc ^ 0xFFFF_FFFF }

    static func checksum(_ data: Data) -> UInt32 {
        finish(data.withUnsafeBytes { update(start, $0) })
    }
}
