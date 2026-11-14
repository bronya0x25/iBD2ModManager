// ZIP reading (with the checks of Python's zipfile) and the rewrite of the IPA:
// untouched entries are referenced as slices of the input, never read into memory, and the result is a list of
// parts (slices of the input and new bytes) in file order.
//
// A source is anything with { size, read(offset, length) -> Promise<Uint8Array>, slice(start, end) -> a part }:
// BlobSource wraps a File or Blob (the page: its slices are Blobs, and the parts become one Blob). The command line's
// FileSource (bd2ipa.mjs) reads a file handle, and its slices are [start, end) ranges it copies from the file itself.

import {
  Writer, asciiBytes, crc32, decodeCp437, decodeUtf8Strict, deflate, encodeCp437, equal, inflate, isAscii,
  le16, le32, le64, put16, put32, utf8,
} from "./bytes.js";
import { IpaError, pyRepr } from "./errors.js";

export const LH_SIG = 0x04034b50, CD_SIG = 0x02014b50, EOCD_SIG = 0x06054b50, EOCD64_SIG = 0x06064b50, EOCD64_LOC_SIG = 0x07064b50;
const MAX_EXTRACT_VERSION = 63;

export class BadZipFile extends Error {
  constructor(m) { super(m); this.name = "BadZipFile"; }
}
export class ZipUnsupported extends Error {
  constructor(m) { super(m); this.name = "NotImplementedError"; }
}

export class BlobSource {
  constructor(blob) { this.blob = blob; this.size = blob.size; }
  async read(offset, length) {
    const end = Math.min(this.size, offset + length);
    if (!(end > offset)) return new Uint8Array(0);
    return new Uint8Array(await this.blob.slice(offset, end).arrayBuffer());
  }
  slice(start, end) { return this.blob.slice(start, end); }
}

// The local headers (30 bytes + the name) of the given entries, read with as few and as small reads as possible:
// ranges closer than GAP are read together, nothing else of the archive is touched. Map(offset -> bytes).
export async function readLocalHeaders(src, wants, GAP = 4096) {
  const ranges = [];
  for (const [off, len] of [...wants].sort((a, b) => a[0] - b[0])) {
    const last = ranges[ranges.length - 1];
    if (last && off - last.end <= GAP) { last.end = Math.max(last.end, off + len); last.items.push([off, len]); }
    else ranges.push({ start: off, end: off + len, items: [[off, len]] });
  }
  const out = new Map();
  const CONCURRENCY = 8;
  for (let i = 0; i < ranges.length; i += CONCURRENCY) {
    const batch = ranges.slice(i, i + CONCURRENCY);
    const bufs = await Promise.all(batch.map((r) => src.read(r.start, r.end - r.start)));
    batch.forEach((r, k) => {
      for (const [off, len] of r.items) out.set(off, bufs[k].slice(off - r.start, off - r.start + len));
    });
  }
  return out;
}

// ------------------------------------------------------------------------------------------------ reading ---
async function endRecData64(src, offset, endrec) {
  // offset: negative position of the EOCD from the end of the file
  const locPos = src.size + offset - 20;
  if (locPos < 0) return endrec;
  const data = await src.read(locPos, 20);
  if (data.length !== 20) return endrec;
  const sig = le32(data, 0), diskno = le32(data, 4), disks = le32(data, 16);
  if (sig !== EOCD64_LOC_SIG) return endrec;
  if (diskno !== 0 || disks > 1) throw new BadZipFile("zipfiles that span multiple disks are not supported");
  const recPos = src.size + offset - 20 - 56;
  if (recPos < 0) return endrec;
  const rec = await src.read(recPos, 56);
  if (rec.length !== 56) return endrec;
  if (le32(rec, 0) !== EOCD64_SIG) return endrec;
  endrec.sig = EOCD64_SIG;
  endrec.diskNumber = le32(rec, 16);
  endrec.diskStart = le32(rec, 20);
  endrec.entriesThisDisk = le64(rec, 24);
  endrec.entriesTotal = le64(rec, 32);
  endrec.size = le64(rec, 40);
  endrec.offset = le64(rec, 48);
  return endrec;
}

function unpackEocd(b) {
  return {
    sig: le32(b, 0), diskNumber: le16(b, 4), diskStart: le16(b, 6), entriesThisDisk: le16(b, 8),
    entriesTotal: le16(b, 10), size: le32(b, 12), offset: le32(b, 16), commentSize: le16(b, 20),
  };
}

async function endRecData(src) {
  const size = src.size;
  if (size >= 22) {
    const data = await src.read(size - 22, 22);
    if (data.length === 22 && le32(data, 0) === EOCD_SIG && data[20] === 0 && data[21] === 0) {
      const endrec = unpackEocd(data);
      endrec.comment = new Uint8Array(0);
      endrec.location = size - 22;
      return endRecData64(src, -22, endrec);
    }
  }
  const maxCommentStart = Math.max(size - 65536 - 22, 0);
  const data = await src.read(maxCommentStart, size - maxCommentStart);
  let start = -1;
  for (let i = data.length - 4; i >= 0; i--) {
    if (data[i] === 0x50 && data[i + 1] === 0x4b && data[i + 2] === 0x05 && data[i + 3] === 0x06) { start = i; break; }
  }
  if (start >= 0) {
    const rec = data.subarray(start, start + 22);
    if (rec.length !== 22) return null;
    const endrec = unpackEocd(rec);
    endrec.comment = data.slice(start + 22, start + 22 + endrec.commentSize);
    endrec.location = maxCommentStart + start;
    return endRecData64(src, maxCommentStart + start - size, endrec);
  }
  return null;
}

function decodeName(b, flags) {
  if (flags & 0x800) {
    try { return decodeUtf8Strict(b); } catch (e) { throw new BadZipFile("a file name is not valid UTF-8"); }
  }
  return decodeCp437(b);
}

// The ZipInfo fields the patcher uses, for every central-directory record in archive order.
export async function openZip(src) {
  const endrec = await endRecData(src);
  if (!endrec) throw new BadZipFile("File is not a zip file");
  const sizeCd = endrec.size, offsetCd = endrec.offset;
  let concat = endrec.location - sizeCd - offsetCd;
  if (endrec.sig === EOCD64_SIG) concat -= 56 + 20;
  const startDir = offsetCd + concat;
  if (startDir < 0) throw new BadZipFile("Bad offset for central directory");
  const data = await src.read(startDir, sizeCd);
  const infos = [];
  const nameToInfo = new Map();
  let p = 0, total = 0;
  while (total < sizeCd) {
    if (p + 46 > data.length) throw new BadZipFile("Truncated central directory");
    if (le32(data, p) !== CD_SIG) throw new BadZipFile("Bad magic number for central directory");
    const n = le16(data, p + 28), m = le16(data, p + 30), k = le16(data, p + 32);
    const flags = le16(data, p + 8);
    const nameBytes = data.subarray(p + 46, p + 46 + n);
    const orig = decodeName(nameBytes, flags);
    const nul = orig.indexOf("\0");
    const zi = {
      origFilename: orig,
      filename: nul >= 0 ? orig.slice(0, nul) : orig,
      nameLength: n,
      extra: data.slice(p + 46 + n, p + 46 + n + m),
      comment: data.slice(p + 46 + n + m, p + 46 + n + m + k),
      headerOffset: le32(data, p + 42),
      createVersion: data[p + 4], createSystem: data[p + 5], extractVersion: data[p + 6], reserved: data[p + 7],
      flagBits: flags, compressType: le16(data, p + 10),
      rawTime: le16(data, p + 12), rawDate: le16(data, p + 14),
      CRC: le32(data, p + 16), compressSize: le32(data, p + 20), fileSize: le32(data, p + 24),
      volume: le16(data, p + 34), internalAttr: le16(data, p + 36), externalAttr: le32(data, p + 38),
    };
    if (zi.extractVersion > MAX_EXTRACT_VERSION) throw new ZipUnsupported(`zip file version ${(zi.extractVersion / 10).toFixed(1)}`);
    const d = zi.rawDate, t = zi.rawTime;
    zi.dateTime = [(d >> 9) + 1980, (d >> 5) & 0xf, d & 0x1f, t >> 11, (t >> 5) & 0x3f, (t & 0x1f) * 2];
    decodeExtra(zi);
    zi.headerOffset += concat;
    infos.push(zi);
    nameToInfo.set(zi.filename, zi);
    total += 46 + n + m + k;
    p += 46 + n + m + k;
  }
  return { infos, nameToInfo, startDir, endrec, names: infos.map((zi) => zi.filename) };
}

function decodeExtra(zi) {
  let extra = zi.extra;
  while (extra.length >= 4) {
    const tp = le16(extra, 0), ln = le16(extra, 2);
    if (ln + 4 > extra.length) throw new BadZipFile(`Corrupt extra field ${tp.toString(16).padStart(4, "0")} (size=${ln})`);
    if (tp === 1) {
      let data = extra.subarray(4, ln + 4);
      let field = "";
      const q = () => { if (data.length < 8) throw new BadZipFile(`Corrupt zip64 extra field. ${field} not found.`); const v = le64(data, 0); data = data.subarray(8); return v; };
      if (zi.fileSize === 0xffffffff || zi.fileSize === 2 ** 64 - 1) { field = "File size"; zi.fileSize = q(); }
      if (zi.compressSize === 0xffffffff) { field = "Compress size"; zi.compressSize = q(); }
      if (zi.headerOffset === 0xffffffff) { field = "Header offset"; zi.headerOffset = q(); }
    }
    extra = extra.subarray(ln + 4);
  }
}

export function getInfo(zip, name) {
  const zi = zip.nameToInfo.get(name);
  if (!zi) {
    const e = new IpaError(`"There is no item named ${pyRepr(name)} in the archive"`, "missing-entry");
    e.entry = name;
    throw e;
  }
  return zi;
}

// zipfile's ZipFile.read(name): local header checks, decompression and the CRC check.
export async function readEntry(src, zip, name) {
  const zi = getInfo(zip, name);
  const lh = await src.read(zi.headerOffset, 30);
  if (lh.length !== 30) throw new BadZipFile("Truncated file header");
  if (le32(lh, 0) !== LH_SIG) throw new BadZipFile("Bad magic number for file header");
  const n = le16(lh, 26), m = le16(lh, 28);
  const fname = await src.read(zi.headerOffset + 30, n);
  if (zi.flagBits & 0x20) throw new ZipUnsupported("compressed patched data (flag bit 5)");
  if (zi.flagBits & 0x40) throw new ZipUnsupported("strong encryption (flag bit 6)");
  const fnameStr = le16(lh, 6) & 0x800 ? decodeName(fname, 0x800) : decodeCp437(fname);
  if (fnameStr !== zi.origFilename) {
    throw new BadZipFile(`File name in directory ${pyRepr(zi.origFilename)} and header ${pyRepr(fnameStr)} differ.`);
  }
  if (zi.flagBits & 1) throw new ZipUnsupported(`File ${pyRepr(name)} is encrypted, password required for extraction`);
  if (zi.compressType !== 0 && zi.compressType !== 8) throw new ZipUnsupported("That compression method is not supported");
  const start = zi.headerOffset + 30 + n + m;
  const comp = await src.read(start, zi.compressSize);
  if (comp.length !== zi.compressSize) throw new BadZipFile("Truncated file data");
  let data = zi.compressType === 8 ? await inflate(comp, "deflate-raw") : comp;
  if (data.length > zi.fileSize) data = data.subarray(0, zi.fileSize);
  if (crc32(data) !== zi.CRC) throw new BadZipFile(`Bad CRC-32 for file ${pyRepr(name)}`);
  return data;
}

// The raw central-directory records, in archive order
export async function readCentral(src, start, count, size) {
  const data = await src.read(start, size);
  const recs = [];
  let p = 0;
  for (let i = 0; i < count; i++) {
    if (p + 46 > data.length || le32(data, p) !== CD_SIG) throw new IpaError(`bad central directory record #${i}`, "bad-zip");
    const n = le16(data, p + 28), m = le16(data, p + 30), k = le16(data, p + 32);
    recs.push(data.subarray(p, p + 46 + n + m + k));
    p += 46 + n + m + k;
  }
  return recs;
}

// ------------------------------------------------------------------------------------------------ writing ---
function stripZip64(extra) {
  const out = [];
  let i = 0;
  while (i + 4 <= extra.length) {
    const tag = le16(extra, i), ln = le16(extra, i + 2);
    if (tag !== 1) out.push(extra.subarray(i, i + 4 + ln));
    i += 4 + ln;
  }
  const w = new Writer();
  for (const p of out) w.bytes(p);
  return w.result();
}

function relocatedCd(rec, zi, newOff, limit) {
  rec = rec.slice();
  const n = le16(rec, 28), m = le16(rec, 30);
  const csize32 = le32(rec, 20), usize32 = le32(rec, 24), off32 = le32(rec, 42);
  if (newOff < limit && off32 !== 0xffffffff) {
    put32(rec, 42, newOff);
    return rec;
  }
  const name = rec.subarray(46, 46 + n), extra = rec.subarray(46 + n, 46 + n + m), comment = rec.subarray(46 + n + m);
  const vals = [];
  if (usize32 === 0xffffffff) vals.push(zi.fileSize);
  if (csize32 === 0xffffffff) vals.push(zi.compressSize);
  let offField;
  if (newOff >= limit) { vals.push(newOff); offField = 0xffffffff; } else offField = newOff;
  const w = new Writer();
  if (vals.length) { w.u16(1).u16(8 * vals.length); for (const v of vals) w.u64(v); }
  w.bytes(stripZip64(extra));
  const newExtra = w.result();
  const head = rec.slice(0, 46);
  put16(head, 30, newExtra.length);
  put32(head, 42, offField);
  if (vals.length) put16(head, 6, Math.max(45, le16(head, 6)));
  const out = new Writer(46 + n + newExtra.length + comment.length);
  return out.bytes(head).bytes(name).bytes(newExtra).bytes(comment).result();
}

function dosTime(dt) {
  let [y, mo, d, h, mi, s] = dt;
  y = Math.min(Math.max(y, 1980), 2107);
  return [(h << 11) | (mi << 5) | Math.floor(s / 2), ((y - 1980) << 9) | (mo << 5) | d];
}

// A new entry's name: UTF-8 + flag 0x800, else cp437
function nameBytes(name, useUtf8) {
  if (isAscii(name)) return [asciiBytes(name), 0];
  if (useUtf8) return [utf8.encode(name), 0x800];
  try { return [encodeCp437(name), 0]; } catch (e) { throw new IpaError(`${name}: ${e.message}`, "other"); }
}

// A new entry: [local header + data, central record]
async function writeNew(name, nameB, flags, data, mode, dateTime, off, limit) {
  let cdata = await deflate(data, "deflate-raw");
  let method = 8;
  if (cdata.length >= data.length) { cdata = data; method = 0; }
  if (cdata.length >= 0xffffffff || data.length >= 0xffffffff) throw new IpaError(`${name}: entries of 4 GiB or more are not supported`, "too-big");
  const crc = crc32(data);
  flags &= 0x800;
  const [t, d] = dosTime(dateTime);
  const lh = new Writer(30 + nameB.length);
  lh.u32(LH_SIG).u16(20).u16(flags).u16(method).u16(t).u16(d).u32(crc).u32(cdata.length).u32(data.length)
    .u16(nameB.length).u16(0).bytes(nameB);
  let extra = new Uint8Array(0), offField = off, need = 20;
  if (off >= limit) {
    extra = new Writer(12).u16(1).u16(8).u64(off).result();
    offField = 0xffffffff;
    need = 45;
  }
  const extAttr = ((((mode & 0xffff) << 16) >>> 0) | (name.endsWith("/") ? 0x10 : 0)) >>> 0;
  const cd = new Writer(46 + nameB.length + extra.length);
  cd.u32(CD_SIG).u16((3 << 8) | 20).u16(need).u16(flags).u16(method).u16(t).u16(d).u32(crc).u32(cdata.length)
    .u32(data.length).u16(nameB.length).u16(extra.length).u16(0).u16(0).u16(0).u32(extAttr).u32(offField)
    .bytes(nameB).bytes(extra);
  return { header: lh.result(), data: cdata, cd: cd.result(), method };
}

// The output as parts: Blob slices of the input (merged when contiguous) and new bytes.
class PartList {
  constructor(src) { this.src = src; this.parts = []; this.pos = 0; this.run = null; }
  copy(start, length) {
    if (this.run && this.run[1] === start) this.run[1] += length;
    else { this.flush(); this.run = [start, start + length]; }
    this.pos += length;
  }
  bytes(b) { this.flush(); this.parts.push(b); this.pos += b.length; }
  flush() { if (this.run) { this.parts.push(this.src.slice(this.run[0], this.run[1])); this.run = null; } }
  done() { this.flush(); return this.parts; }
}

/**
 * rewriteZip: names for which drop(name) is true are removed, replace = Map(name -> {data, mode}) get new
 * contents where the old entry was (keeping its timestamp, and its unix mode when it had one), add = [{name, data, mode}]
 * is appended. Everything else is copied raw: local header + compressed data + data descriptor, its central record
 * verbatim except for the offset. Returns { parts, size }.
 */
export async function rewriteZip(src, zip, { drop, replace, add, now, zip64Limit = 0xffffffff, zip64CountLimit = 0xffff, onEntry }) {
  const limit = zip64Limit;
  const infos = zip.infos;
  const rawCd = await readCentral(src, zip.startDir, infos.length, src.size - zip.startDir);
  const starts = [...new Set(infos.map((zi) => zi.headerOffset))].sort((a, b) => a - b);
  const spanEnd = new Map(starts.map((s, i) => [s, i + 1 < starts.length ? starts[i + 1] : zip.startDir]));
  // every local header that gets copied: its 30 bytes and the name (the central record says how long that is)
  const wants = [];
  infos.forEach((zi, k) => {
    if (!drop(zi.filename) && !replace.has(zi.filename)) wants.push([zi.headerOffset, 30 + le16(rawCd[k], 28)]);
  });
  const localHeaders = await readLocalHeaders(src, wants);
  const out = new PartList(src);
  const cds = [];
  const written = [];   // [offset, local header bytes] for the check at the end
  let i = 0;
  for (const zi of infos) {
    const rec = rawCd[i++];
    const name = zi.filename;
    if (onEntry) onEntry(i, infos.length);
    if (drop(name)) continue;
    if (replace.has(name)) {
      const { data, mode } = replace.get(name);
      const cdN = le16(rec, 28);
      const mine = (zi.externalAttr >>> 16) || mode;
      const e = await writeNew(name, rec.slice(46, 46 + cdN), zi.flagBits & 0x800, data, mine, zi.dateTime, out.pos, limit);
      written.push([out.pos, e.header]);
      out.bytes(e.header);
      out.bytes(e.data);
      cds.push(e.cd);
      continue;
    }
    const start = zi.headerOffset;
    const head = localHeaders.get(start);
    if (head.length < 30 || le32(head, 0) !== LH_SIG) throw new IpaError(`bad local header for ${name}`, "bad-zip");
    const n = le16(head, 26), m = le16(head, 28);
    const cdN = le16(rec, 28);
    // bd2ipa reads n name bytes and compares them with the central record's: a different length never matches
    if (n !== cdN || !equal(head.subarray(30, 30 + n), rec.subarray(46, 46 + cdN))) {
      throw new IpaError(`local/central name mismatch for ${name}`, "bad-zip");
    }
    const length = spanEnd.get(start) - start;
    if (length < 30 + n + m + zi.compressSize) throw new IpaError(`entry ${name} overlaps the next one`, "bad-zip");
    if (start + length > src.size) throw new IpaError("unexpected end of input zip", "bad-zip");
    written.push([out.pos, head]);
    const newOff = out.pos;
    out.copy(start, length);
    cds.push(relocatedCd(rec, zi, newOff, limit));
  }
  const nowParts = now;
  for (const { name, data, mode } of add) {
    // same encoding as the deepest source entry whose folder contains the new name
    let ref = null, refLen = -1;
    for (const zi of infos) {
      if (isAscii(zi.filename)) continue;
      const fn = zi.filename;
      const slash = fn.lastIndexOf("/");
      const dir = slash >= 0 ? fn.slice(0, slash) : fn;
      if (name.startsWith(dir + "/") && dir.length > refLen) { ref = zi; refLen = dir.length; }
    }
    const [nameB, flags] = nameBytes(name, Boolean(ref && ref.flagBits & 0x800));
    const e = await writeNew(name, nameB, flags, data, mode, nowParts, out.pos, limit);
    written.push([out.pos, e.header]);
    out.bytes(e.header);
    out.bytes(e.data);
    cds.push(e.cd);
  }
  const cdStart = out.pos;
  const tail = new Writer(1024);
  for (const r of cds) tail.bytes(r);
  const cdSize = tail.length;
  const count = cds.length;
  if (count >= zip64CountLimit || cdStart >= limit || cdSize >= limit) {
    const eocd64 = cdStart + cdSize;
    tail.u32(EOCD64_SIG).u64(44).u16(45).u16(45).u32(0).u32(0).u64(count).u64(count).u64(cdSize).u64(cdStart);
    tail.u32(EOCD64_LOC_SIG).u32(0).u64(eocd64).u32(1);
  }
  tail.u32(EOCD_SIG).u16(0).u16(0).u16(Math.min(count, 0xffff)).u16(Math.min(count, 0xffff))
    .u32(Math.min(cdSize, 0xffffffff)).u32(Math.min(cdStart, 0xffffffff)).u16(0);
  const tailBytes = tail.result();
  out.bytes(tailBytes);
  const parts = out.done();
  await checkOutput(parts, out.pos, cdStart, tailBytes, written);
  return { parts, size: out.pos };
}

// A written archive, checked before it is used (the command line runs it on the file it wrote): it opens, and every
// entry's local header is where its central record says, with the same name. Throws IpaError.
export async function verifyZip(src) {
  let z;
  try {
    z = await openZip(src);
  } catch (e) {
    throw new IpaError(`the new archive does not open: ${e.message}`, "internal");
  }
  const heads = await readLocalHeaders(src, z.infos.map((zi) => [zi.headerOffset, 30 + zi.nameLength]));
  for (const zi of z.infos) {
    const h = heads.get(zi.headerOffset);
    if (!h || h.length < 30 || le32(h, 0) !== LH_SIG) throw new IpaError(`the new archive is damaged at ${zi.filename}: Bad magic number for file header`, "internal");
    const n = le16(h, 26);
    const str = le16(h, 6) & 0x800 ? decodeName(h.subarray(30, 30 + n), 0x800) : decodeCp437(h.subarray(30, 30 + n));
    if (str !== zi.origFilename) throw new IpaError(`the new archive is damaged at ${zi.filename}: name mismatch`, "internal");
  }
  return z.infos.length;
}

// The same check on the archive just built, before anything is written: the local headers come from what was
// written (no re-reading).
async function checkOutput(parts, size, cdStart, tailBytes, written) {
  const headers = new Map(written.map(([off, h]) => [off, h]));
  const virt = {
    size,
    async read(offset, length) {
      if (offset >= cdStart) return tailBytes.subarray(offset - cdStart, Math.min(tailBytes.length, offset - cdStart + length));
      const h = headers.get(offset);
      if (h && length <= h.length) return h.subarray(0, length);
      for (const [o, hh] of headers) if (offset > o && offset + length <= o + hh.length) return hh.subarray(offset - o, offset - o + length);
      throw new IpaError("the new archive could not be checked", "internal");
    },
  };
  let z;
  try {
    z = await openZip(virt);
  } catch (e) {
    throw new IpaError(`the new archive does not open: ${e.message}`, "internal");
  }
  for (const zi of z.infos) {
    const h = headers.get(zi.headerOffset);
    if (!h || le32(h, 0) !== LH_SIG) throw new IpaError(`the new archive is damaged at ${zi.filename}: Bad magic number for file header`, "internal");
    const n = le16(h, 26);
    const fname = h.subarray(30, 30 + n);
    const str = le16(h, 6) & 0x800 ? decodeName(fname, 0x800) : decodeCp437(fname);
    if (str !== zi.origFilename) throw new IpaError(`the new archive is damaged at ${zi.filename}: name mismatch`, "internal");
  }
}
