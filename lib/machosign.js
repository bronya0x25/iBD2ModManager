// Ad-hoc code signing of Mach-O files, the same bytes as
//   codesign --force --sign - [-i IDENTIFIER] --entitlements ent.plist --generate-entitlement-der FILE
// Hashes come from crypto.subtle (SHA-256, and SHA-1 for old deployment targets). test/machosign.test.mjs compares the
// result with codesign's.
//
// What goes into every slice (a thin file, or each slice of a fat file). Blob fields are big-endian:
//   SuperBlob 0xfade0cc0, index sorted by slot:
//     slot 0        CodeDirectory 0xfade0c02 (SHA-256, or SHA-1 when the deployment target predates SHA-256:
//                   iOS/tvOS < 11, macOS < 10.11.4, watchOS < 12, the SHA-256 one then goes to slot 0x1000)
//     slot 2        Requirements 0xfade0c01, empty (ad-hoc: no designated requirement)
//     slot 5        Entitlements 0xfade7171, the XML plist     } main executables (MH_EXECUTE) only:
//     slot 7        DER entitlements 0xfade7172                } codesign drops entitlements on dylibs and bundles
//     slot 0x1000   SHA-256 CodeDirectory, when slot 0 is SHA-1
//     slot 0x10000  CMS signature 0xfade0b01, empty (ad-hoc)
//   CodeDirectory: version 0x20400, flags CS_ADHOC, 88-byte header, identifier, special slot hashes -n..-1 (-1 an
//   embedded __TEXT,__info_plist, -2 requirements, -5 and -7 entitlements, others zero), then one hash per page of
//   [0, signature offset). Pages are 4 KiB, or 16 KiB on arm64 except iOS < 16, tvOS and watchOS < 9. Exec segment
//   = __TEXT, flags CS_EXECSEG_MAIN_BINARY for MH_EXECUTE plus those of some true entitlements (get-task-allow, ...).
//
//   Placement: the signature replaces an existing one at its offset, or starts at the end of __LINKEDIT rounded up
//   to 16 (a new LC_CODE_SIGNATURE goes after the last load command). Its size (datasize) is the SuperBlob size plus
//   8 per CodeDirectory, rounded up to 16 (codesign's estimate). The rest of that area keeps the bytes the slice had
//   there (the old signature), zeros past the old end of the slice. __LINKEDIT then ends with the signature, its
//   vmsize rounded up to 16 KiB. Fat files keep their slice order: each slice starts at the end of the previous one
//   rounded up to 16 KiB and every fat_arch gets align 14.
//
// Identifier when none is given (codesign's choice: with --force it does NOT keep the old signature's identifier):
// CFBundleIdentifier of an embedded __TEXT,__info_plist, else fileName without its extension and, when that has no
// dot, "-" + hex("UUID" + LC_UUID) (without LC_UUID: hex SHA-1 of the first 28 header bytes + load commands), read
// from the slice codesign treats as native on Apple silicon (arm64e, else arm64, else the first).
//
//   readEntitlements(data) -> Map or null
//   readIdentifier(data) -> string or null
//   signAdhoc(data, entitlements (Map or null), {identifier, fileName = "exe"}) -> Promise<Uint8Array>
//   derEntitlements(entitlements) -> Uint8Array

import { Writer, be32, concat, digest, hex, le32, le64, put32, put64, utf8 } from "./bytes.js";
import { PDate, UID, dumpsXml, loads } from "./plist.js";

export class SignError extends Error {
  constructor(m) { super(m); this.name = "ValueError"; }
}

const MH_MAGIC_64 = 0xfeedfacf, MH_MAGIC = 0xfeedface, MH_CIGAM = 0xcefaedfe, MH_CIGAM_64 = 0xcffaedfe;
const FAT_MAGIC = 0xcafebabe, FAT_MAGIC_64 = 0xcafebabf;
const CPU_TYPE_ARM64 = 0x0100000c, CPU_SUBTYPE_ARM64E = 2;
const MH_EXECUTE = 2;
const LC_SEGMENT_64 = 0x19, LC_UUID = 0x1b, LC_CODE_SIGNATURE = 0x1d, LC_BUILD_VERSION = 0x32;
const VERSION_MIN_PLATFORM = { 0x24: 1, 0x25: 2, 0x2f: 3, 0x30: 4 };
const PLATFORM_MACOS = 1, PLATFORM_IOS = 2, PLATFORM_TVOS = 3, PLATFORM_WATCHOS = 4;
const SECTION_TYPE_ZEROFILL = [0x1, 0xc, 0x12];

const CSMAGIC_EMBEDDED_SIGNATURE = 0xfade0cc0, CSMAGIC_CODEDIRECTORY = 0xfade0c02, CSMAGIC_REQUIREMENTS = 0xfade0c01;
const CSMAGIC_EMBEDDED_ENTITLEMENTS = 0xfade7171, CSMAGIC_EMBEDDED_DER_ENTITLEMENTS = 0xfade7172, CSMAGIC_BLOBWRAPPER = 0xfade0b01;
const CSSLOT_CODEDIRECTORY = 0, CSSLOT_INFOSLOT = 1, CSSLOT_REQUIREMENTS = 2, CSSLOT_ENTITLEMENTS = 5, CSSLOT_DER_ENTITLEMENTS = 7;
const CSSLOT_ALTERNATE_CODEDIRECTORIES = 0x1000, CSSLOT_SIGNATURESLOT = 0x10000;
const CD_VERSION = 0x20400, CD_HEADER_SIZE = 88, CS_ADHOC = 0x2, CS_EXECSEG_MAIN_BINARY = 0x1;
const EXECSEG_ENTITLEMENT_FLAGS = [
  ["get-task-allow", 0x10], ["run-unsigned-code", 0x10], ["com.apple.private.cs.debugger", 0x20],
  ["dynamic-codesigning", 0x40], ["com.apple.private.skip-library-validation", 0x80],
  ["com.apple.private.amfi.can-load-cdhash", 0x100], ["com.apple.private.amfi.can-execute-cdhash", 0x200],
];
const HASH_SHA1 = 1, HASH_SHA256 = 2;
const HASHES = { [HASH_SHA1]: ["SHA-1", 20], [HASH_SHA256]: ["SHA-256", 32] };
const SIZE_ESTIMATE_PER_CD = 8, LINKEDIT_VM_ALIGN = 0x4000, FAT_ALIGN = 14;

const round = (n, a) => Math.ceil(n / a) * a;
const ver = (major, minor = 0, patch = 0) => (major << 16) | (minor << 8) | patch;
const asciiName = (b) => { const z = b.indexOf(0); let s = ""; for (const c of z >= 0 ? b.subarray(0, z) : b) s += c < 0x80 ? String.fromCharCode(c) : "�"; return s; };

class Slice {
  constructor(data, offset, size, fatArch = null) {
    this.data = data; this.offset = offset; this.size = size; this.fatArch = fatArch;
    if (size < 32) throw new SignError(`Mach-O image too small (${size} bytes)`);
    const magic = le32(data, offset);
    if (magic === MH_MAGIC) throw new SignError("32-bit Mach-O images are not supported");
    if (magic === MH_CIGAM || magic === MH_CIGAM_64) throw new SignError("big-endian Mach-O images are not supported");
    if (magic !== MH_MAGIC_64) throw new SignError(`not a Mach-O file (magic 0x${magic.toString(16)})`);
    this.cputype = le32(data, offset + 4);
    this.cpusubtype = le32(data, offset + 8);
    this.filetype = le32(data, offset + 12);
    this.ncmds = le32(data, offset + 16);
    this.sizeofcmds = le32(data, offset + 20);
    if (32 + this.sizeofcmds > size) throw new SignError("load commands run past the end of the Mach-O image");
    this.segments = new Map();
    this.codeSig = null;
    this.uuid = null;
    this.platform = 0; this.minos = 0;
    this.infoPlist = null;
    this.minContentOff = size;
    let versionSeen = false;
    let off = 32;
    const end = 32 + this.sizeofcmds;
    for (let i = 0; i < this.ncmds; i++) {
      if (off + 8 > end) throw new SignError("load command runs past sizeofcmds");
      const cmd = le32(data, offset + off), cmdsize = le32(data, offset + off + 4);
      if (cmdsize < 8 || off + cmdsize > end) throw new SignError(`bad load command size at 0x${off.toString(16)}`);
      if (cmd === LC_SEGMENT_64) this._segment(off, cmdsize);
      else if (cmd === LC_CODE_SIGNATURE) {
        if (this.codeSig !== null) throw new SignError("more than one LC_CODE_SIGNATURE");
        this.codeSig = [off, le32(data, offset + off + 8), le32(data, offset + off + 12)];
      } else if (cmd === LC_UUID) {
        if (cmdsize !== 24) throw new SignError("bad LC_UUID size");
        if (this.uuid === null) this.uuid = data.slice(offset + off + 8, offset + off + 24);
      } else if (cmd === LC_BUILD_VERSION && !versionSeen) {
        this.platform = le32(data, offset + off + 8);
        this.minos = le32(data, offset + off + 12);
        versionSeen = true;
      } else if (cmd in VERSION_MIN_PLATFORM && !versionSeen) {
        this.platform = VERSION_MIN_PLATFORM[cmd];
        this.minos = le32(data, offset + off + 8);
        versionSeen = true;
      }
      off += cmdsize;
    }
    this.cmdsEnd = off;
    if (!this.segments.has("__LINKEDIT")) throw new SignError("no __LINKEDIT segment");
  }

  _segment(off, cmdsize) {
    const data = this.data, base = this.offset + off;
    const name = asciiName(data.subarray(base + 8, base + 24));
    const vmaddr = le64(data, base + 24), vmsize = le64(data, base + 32), fileoff = le64(data, base + 40), filesize = le64(data, base + 48);
    const nsects = le32(data, base + 64);
    if (72 + nsects * 80 > cmdsize) throw new SignError(`segment ${name}: sections run past the load command`);
    if (fileoff + filesize > this.size) throw new SignError(`segment ${name} runs past the end of the Mach-O image`);
    if (!this.segments.has(name)) this.segments.set(name, [off, vmaddr, vmsize, fileoff, filesize]);
    if (filesize && fileoff) this.minContentOff = Math.min(this.minContentOff, fileoff);
    for (let i = 0; i < nsects; i++) {
      const s = base + 72 + i * 80;
      const sectname = asciiName(data.subarray(s, s + 16)), segname = asciiName(data.subarray(s + 16, s + 32));
      const size = le64(data, s + 40), sectOff = le32(data, s + 48), flags = le32(data, s + 64);
      if (SECTION_TYPE_ZEROFILL.includes(flags & 0xff) || !size || !sectOff) continue;
      if (sectOff + size > this.size) throw new SignError(`section ${segname},${sectname} runs past the end of the Mach-O image`);
      this.minContentOff = Math.min(this.minContentOff, sectOff);
      if (segname === "__TEXT" && sectname === "__info_plist" && this.infoPlist === null) {
        this.infoPlist = data.slice(this.offset + sectOff, this.offset + sectOff + size);
      }
    }
  }

  blob(magic) {
    if (this.codeSig === null) return null;
    const [, dataoff, datasize] = this.codeSig;
    if (dataoff + datasize > this.size || datasize < 12) throw new SignError("the existing code signature runs past the end of the Mach-O image");
    const sb = this.offset + dataoff;
    const sbMagic = be32(this.data, sb);
    let sbLen = be32(this.data, sb + 4);
    const count = be32(this.data, sb + 8);
    if (sbMagic !== CSMAGIC_EMBEDDED_SIGNATURE) throw new SignError(`the existing code signature is not an embedded signature (magic 0x${sbMagic.toString(16)})`);
    sbLen = Math.min(sbLen, datasize);
    if (12 + count * 8 > sbLen) throw new SignError("the existing code signature's index runs past its end");
    for (let i = 0; i < count; i++) {
      const blobOff = be32(this.data, sb + 12 + i * 8 + 4);
      if (blobOff + 8 > sbLen) throw new SignError(`blob ${i} of the existing code signature runs past its end`);
      const bMagic = be32(this.data, sb + blobOff), bLen = be32(this.data, sb + blobOff + 4);
      if (bMagic === magic) {
        if (bLen < 8 || blobOff + bLen > sbLen) throw new SignError(`blob 0x${magic.toString(16)} of the existing code signature runs past its end`);
        return this.data.slice(sb + blobOff + 8, sb + blobOff + bLen);
      }
    }
    return null;
  }

  async identification() {
    if (this.uuid !== null) return hex(concat([utf8.encode("UUID"), this.uuid]));
    const head = this.data.subarray(this.offset, this.offset + 28);
    const cmds = this.data.subarray(this.offset + 32, this.offset + 32 + this.sizeofcmds);
    return hex(await digest("SHA-1", concat([head, cmds])));
  }
}

function truncated(e) {
  if (e instanceof RangeError) return new SignError(`truncated Mach-O file (${e.message})`);
  return e;
}

function parse(data) {
  if (!(data instanceof Uint8Array)) throw new TypeError("data must be bytes");
  try {
    if (data.length < 8) throw new SignError("file too small to be a Mach-O");
    const magic = be32(data, 0);
    if (magic !== FAT_MAGIC && magic !== FAT_MAGIC_64) return [null, [new Slice(data, 0, data.length)]];
    const n = be32(data, 4);
    const entry = magic === FAT_MAGIC ? 20 : 32;
    if (n === 0 || 8 + n * entry > data.length) throw new SignError(`bad fat header (${n} slices)`);
    const slices = [], archs = new Set();
    for (let i = 0; i < n; i++) {
      let cpu, sub, off, size;
      if (magic === FAT_MAGIC) {
        const b = 8 + i * 20;
        cpu = be32(data, b); sub = be32(data, b + 4); off = be32(data, b + 8); size = be32(data, b + 12);
      } else {
        const b = 8 + i * 32;
        cpu = be32(data, b); sub = be32(data, b + 4);
        off = be32(data, b + 8) * 0x100000000 + be32(data, b + 12);
        size = be32(data, b + 16) * 0x100000000 + be32(data, b + 20);
      }
      if (off < 8 + n * entry || off + size > data.length) throw new SignError(`fat slice ${i} lies outside the file`);
      const key = cpu + ":" + (sub & 0x00ffffff);
      if (archs.has(key)) throw new SignError("fat file has two slices of the same architecture");
      archs.add(key);
      const s = new Slice(data, off, size, [cpu, sub]);
      if (s.cputype !== cpu) throw new SignError(`fat slice ${i}: the fat header and the Mach-O header disagree on the CPU type`);
      slices.push(s);
    }
    return [magic, slices];
  } catch (e) {
    throw truncated(e);
  }
}

function firstArm64(data) {
  const [, slices] = parse(data);
  for (const s of slices) if (s.cputype === CPU_TYPE_ARM64) return s;
  throw new SignError("no arm64 slice");
}

function nativeSlice(slices) {
  for (const want of [(s) => s.cputype === CPU_TYPE_ARM64 && (s.cpusubtype & 0xff) === CPU_SUBTYPE_ARM64E,
    (s) => s.cputype === CPU_TYPE_ARM64]) {
    for (const s of slices) if (want(s)) return s;
  }
  return slices[0];
}

// ------------------------------------------------------------------------------------------------ reading ---
export function readEntitlements(data) {
  let raw;
  try {
    raw = firstArm64(data).blob(CSMAGIC_EMBEDDED_ENTITLEMENTS);
  } catch (e) {
    throw truncated(e);
  }
  if (raw === null) return null;
  let ents;
  try {
    ents = loads(raw);
  } catch (e) {
    throw new SignError(`the entitlements in the existing signature are not a valid plist (${e.message})`);
  }
  if (!(ents instanceof Map)) throw new SignError("the entitlements in the existing signature are not a dictionary");
  return ents;
}

export function readIdentifier(data) {
  try {
    const cd = firstArm64(data).blob(CSMAGIC_CODEDIRECTORY);
    if (cd === null) return null;
    const identOff = be32(cd, 12) - 8;
    if (!(identOff >= 0 && identOff < cd.length)) throw new SignError("bad identifier offset in the existing CodeDirectory");
    const rest = cd.subarray(identOff);
    const z = rest.indexOf(0);
    return new TextDecoder("utf-8", { fatal: true }).decode(z >= 0 ? rest.subarray(0, z) : rest);
  } catch (e) {
    throw truncated(e);
  }
}

// ----------------------------------------------------------------------------------------- DER entitlements ---
function derLength(n) {
  if (n < 0x80) return Uint8Array.of(n);
  const b = [];
  while (n > 0) { b.unshift(n & 0xff); n = Math.floor(n / 256); }
  return Uint8Array.from([0x80 | b.length, ...b]);
}

function der(tag, content) { return concat([Uint8Array.of(tag), derLength(content.length), content]); }

function typeName(v) {
  if (typeof v === "number") return "float";
  if (v instanceof Uint8Array) return "bytes";
  if (v instanceof PDate) return "datetime";
  if (v instanceof UID) return "UID";
  if (v === null) return "NoneType";
  return typeof v;
}

export function derValue(v, where) {
  if (typeof v === "boolean") return der(0x01, Uint8Array.of(v ? 0xff : 0x00));
  if (typeof v === "bigint") {
    if (!(v >= -(1n << 63n) && v < 1n << 64n)) throw new SignError(`entitlement ${where}: integer ${v} does not fit in 64 bits`);
    if (v >= 1n << 63n) v -= 1n << 64n;
    let n = 1;
    while (!(v >= -(1n << BigInt(8 * n - 1)) && v < 1n << BigInt(8 * n - 1))) n++;
    const out = new Uint8Array(n);
    let x = BigInt.asUintN(8 * n, v);
    for (let i = n - 1; i >= 0; i--) { out[i] = Number(x & 0xffn); x >>= 8n; }
    return der(0x02, out);
  }
  if (typeof v === "string") {
    if (typeof v.isWellFormed === "function" && !v.isWellFormed()) throw new SignError(`entitlement ${where}: string is not valid Unicode`);
    return der(0x0c, utf8.encode(v));
  }
  if (Array.isArray(v)) return der(0x30, concat(v.map((x, i) => derValue(x, `${where}[${i}]`))));
  if (v instanceof Map) return derDict(v, where);
  throw new SignError(`entitlement ${where}: ${typeName(v)} values cannot be signed (codesign accepts only booleans, integers, ` +
    "strings, arrays and dictionaries)");
}

function derDict(d, where = "") {
  const items = [];
  for (const [k, v] of d) {
    if (typeof k !== "string") throw new SignError(`entitlement keys must be strings, not ${typeName(k)}`);
    for (let i = 0; i < k.length; i++) if (k.charCodeAt(i) > 0x7f) throw new SignError(`entitlement key '${k}' is not ASCII`);
    const kb = utf8.encode(k);
    const path = where ? where + "." + k : k;
    items.push([kb, der(0x30, concat([der(0x0c, kb), derValue(v, path)]))]);
  }
  items.sort((a, b) => {
    const n = Math.min(a[0].length, b[0].length);
    for (let i = 0; i < n; i++) if (a[0][i] !== b[0][i]) return a[0][i] - b[0][i];
    return a[0].length - b[0].length;
  });
  return der(0xb0, concat(items.map((x) => x[1])));
}

export function derEntitlements(ents) {
  if (!(ents instanceof Map)) throw new SignError("entitlements must be a dictionary");
  return der(0x70, concat([der(0x02, Uint8Array.of(1)), derDict(ents)]));
}

// ------------------------------------------------------------------------------------------------ signing ---
function needsSha1(s) {
  if (s.platform === PLATFORM_MACOS) return s.minos < ver(10, 11, 4);
  if (s.platform === PLATFORM_IOS || s.platform === PLATFORM_TVOS) return s.minos < ver(11);
  if (s.platform === PLATFORM_WATCHOS) return s.minos < ver(12);
  return false;
}

function pageShift(s) {
  if (s.cputype !== CPU_TYPE_ARM64) return 12;
  if (s.platform === PLATFORM_IOS) return s.minos >= ver(16) ? 14 : 12;
  if (s.platform === PLATFORM_TVOS) return 12;
  if (s.platform === PLATFORM_WATCHOS) return s.minos >= ver(9) ? 14 : 12;
  return 14;
}

function blob(magic, payload) {
  return new Writer(8 + payload.length).be32(magic).be32(8 + payload.length).bytes(payload).result();
}

async function codeDirectory(hashType, ident, special, pageHashes, codeLimit, shift, execSeg) {
  const [alg, hashSize] = HASHES[hashType];
  const nSpecial = special.size ? Math.max(...special.keys()) : 0;
  const identB = utf8.encode(ident + "\0");
  const hashOffset = CD_HEADER_SIZE + identB.length + nSpecial * hashSize;
  const length = hashOffset + pageHashes.length * hashSize;
  const [execBase, execLimit, execFlags] = execSeg;
  const w = new Writer(length);
  w.be32(CSMAGIC_CODEDIRECTORY).be32(length).be32(CD_VERSION).be32(CS_ADHOC).be32(hashOffset).be32(CD_HEADER_SIZE)
    .be32(nSpecial).be32(pageHashes.length).be32(codeLimit).u8(hashSize).u8(hashType).u8(0).u8(shift)
    .be32(0).be32(0).be32(0).be32(0).be64(0).be64(execBase).be64(execLimit).be64(execFlags);
  w.bytes(identB);
  const zero = new Uint8Array(hashSize);
  for (let i = nSpecial; i >= 1; i--) w.bytes(special.has(i) ? await digest(alg, special.get(i)) : zero);
  for (const h of pageHashes) w.bytes(h);
  return w.result();
}

function cdLength(hashType, ident, nSpecial, nPages) {
  return CD_HEADER_SIZE + utf8.encode(ident).length + 1 + (nSpecial + nPages) * HASHES[hashType][1];
}

async function signSlice(s, hashTypes, ident, entXml, entDer, entDict, infoPlist) {
  const data = s.data, base = s.offset;
  const [leOff, , , leFileoff, leFilesize] = s.segments.get("__LINKEDIT");
  const linkeditEnd = leFileoff + leFilesize;
  for (const [name, seg] of s.segments) {
    if (seg[3] + seg[4] > leFileoff && seg[4] && name !== "__LINKEDIT") throw new SignError("__LINKEDIT is not the last segment in the file");
  }
  let sigCmd, dataoff, addCmd;
  if (s.codeSig !== null) {
    const [cmdOff, off, oldSize] = s.codeSig;
    if (off < leFileoff || off + oldSize !== linkeditEnd) throw new SignError("the existing code signature is not at the end of __LINKEDIT");
    sigCmd = cmdOff; dataoff = off; addCmd = false;
  } else {
    sigCmd = s.cmdsEnd; dataoff = round(linkeditEnd, 16); addCmd = true;
    if (32 + s.sizeofcmds + 16 > s.minContentOff) throw new SignError("no room after the load commands for LC_CODE_SIGNATURE");
  }
  if (s.size !== linkeditEnd) throw new SignError(`the Mach-O image has ${s.size - linkeditEnd} bytes after __LINKEDIT`);
  if (dataoff >= 2 ** 32) throw new SignError("Mach-O image too large to sign (4 GiB or more)");

  const mainBinary = s.filetype === MH_EXECUTE;
  const special = new Map([[CSSLOT_REQUIREMENTS, blob(CSMAGIC_REQUIREMENTS, Uint8Array.of(0, 0, 0, 0))]]);
  if (infoPlist !== null) special.set(CSSLOT_INFOSLOT, infoPlist);
  let execFlags = 0;
  if (mainBinary) {
    execFlags |= CS_EXECSEG_MAIN_BINARY;
    if (entXml !== null) {
      special.set(CSSLOT_ENTITLEMENTS, blob(CSMAGIC_EMBEDDED_ENTITLEMENTS, entXml));
      special.set(CSSLOT_DER_ENTITLEMENTS, blob(CSMAGIC_EMBEDDED_DER_ENTITLEMENTS, entDer));
      for (const [key, flag] of EXECSEG_ENTITLEMENT_FLAGS) if (entDict.get(key) === true) execFlags |= flag;
    }
  }
  const text = s.segments.get("__TEXT");
  const execSeg = text ? [text[3], text[4], execFlags] : [0, 0, execFlags];
  const shift = pageShift(s);
  const page = 2 ** shift;
  const nPages = Math.ceil(dataoff / page);
  const nSpecial = Math.max(...special.keys());

  const cdSlots = [CSSLOT_CODEDIRECTORY, ...hashTypes.slice(1).map(() => CSSLOT_ALTERNATE_CODEDIRECTORIES)];
  const other = [...special.entries()].filter(([slot]) => slot !== CSSLOT_INFOSLOT).sort((a, b) => a[0] - b[0]);
  other.push([CSSLOT_SIGNATURESLOT, blob(CSMAGIC_BLOBWRAPPER, new Uint8Array(0))]);
  const indexLen = 12 + 8 * (other.length + hashTypes.length);
  let sbLen = indexLen;
  for (const [, b] of other) sbLen += b.length;
  for (const h of hashTypes) sbLen += cdLength(h, ident, nSpecial, nPages);
  const datasize = round(sbLen + SIZE_ESTIMATE_PER_CD * hashTypes.length, 16);

  const out = new Uint8Array(dataoff + datasize);
  out.set(data.subarray(base, base + Math.min(dataoff, s.size)));
  if (addCmd) { put32(out, 16, s.ncmds + 1); put32(out, 20, s.sizeofcmds + 16); }
  put32(out, sigCmd, LC_CODE_SIGNATURE); put32(out, sigCmd + 4, 16); put32(out, sigCmd + 8, dataoff); put32(out, sigCmd + 12, datasize);
  const leSize = dataoff + datasize - leFileoff;
  put64(out, leOff + 32, round(leSize, LINKEDIT_VM_ALIGN));
  put64(out, leOff + 48, leSize);

  const cds = new Map();
  for (const h of hashTypes) {
    const alg = HASHES[h][0];
    const jobs = [];
    for (let i = 0; i < dataoff; i += page) jobs.push(digest(alg, out.subarray(i, Math.min(i + page, dataoff))));
    const pages = await Promise.all(jobs);
    cds.set(h, await codeDirectory(h, ident, special, pages, dataoff, shift, execSeg));
  }
  const blobs = cdSlots.map((slot, i) => [slot, cds.get(hashTypes[i])]).concat(other);
  blobs.sort((a, b) => a[0] - b[0]);
  const sig = new Writer(sbLen);
  sig.be32(CSMAGIC_EMBEDDED_SIGNATURE).be32(sbLen).be32(blobs.length);
  let pos = indexLen;
  for (const [slot, b] of blobs) { sig.be32(slot).be32(pos); pos += b.length; }
  for (const [, b] of blobs) sig.bytes(b);
  if (pos !== sbLen) throw new Error("SuperBlob size mismatch");
  // codesign writes the SuperBlob over the bytes the slice already had there, zero-filling only past its old end
  const keep = Math.max(0, Math.min(dataoff + datasize, s.size) - dataoff);
  out.set(data.subarray(base + dataoff, base + dataoff + keep), dataoff);
  out.set(sig.result(), dataoff);
  return out;
}

async function defaultIdentifier(native, infoPlist, fileName) {
  if (infoPlist !== null) {
    let info;
    try { info = loads(infoPlist); } catch (e) { throw new SignError(`the embedded __info_plist is not a valid plist (${e.message})`); }
    const ident = info instanceof Map ? info.get("CFBundleIdentifier") : undefined;
    if (ident !== undefined) {
      if (typeof ident !== "string") throw new SignError("CFBundleIdentifier in the embedded __info_plist is not a string");
      return ident;
    }
  }
  let name = fileName.replace(/\\/g, "/").split("/").pop();
  if (name.includes(".")) name = name.slice(0, name.lastIndexOf("."));
  if (!name.includes(".")) name += "-" + (await native.identification());
  return name;
}

export async function signAdhoc(data, entitlements, { identifier = null, fileName = "exe" } = {}) {
  if (identifier !== null && (typeof identifier !== "string" || !identifier || identifier.includes("\0"))) {
    throw new SignError("identifier must be a non-empty string without NUL");
  }
  let entDer = null, entXml = null;
  if (entitlements !== null) {
    if (!(entitlements instanceof Map)) throw new SignError("entitlements must be a dictionary");
    entDer = derEntitlements(entitlements);
    try {
      entXml = dumpsXml(entitlements);
    } catch (e) {
      throw new SignError(`entitlements cannot be written as a plist: ${e.message}`);
    }
  }
  const [fatMagic, slices] = parse(data);
  if (fatMagic === FAT_MAGIC_64) throw new SignError("64-bit fat headers are not supported (codesign does not sign them as Mach-O either)");
  let signed;
  try {
    const native = nativeSlice(slices);
    const infoPlist = native.infoPlist;
    if (identifier === null) identifier = await defaultIdentifier(native, infoPlist, fileName);
    const hashTypes = slices.some(needsSha1) ? [HASH_SHA1, HASH_SHA256] : [HASH_SHA256];
    signed = [];
    for (const s of slices) signed.push(await signSlice(s, hashTypes, identifier, entXml, entDer, entitlements || new Map(), infoPlist));
  } catch (e) {
    throw truncated(e);
  }
  if (fatMagic === null) return signed[0];
  const w = new Writer();
  w.be32(FAT_MAGIC).be32(slices.length);
  let pos = 8 + 20 * slices.length;
  const parts = [];
  slices.forEach((s, i) => {
    const off = round(pos, 2 ** FAT_ALIGN);
    if (off + signed[i].length >= 2 ** 32) throw new SignError("signed fat file too large for a 32-bit fat header");
    w.be32(s.fatArch[0]).be32(s.fatArch[1]).be32(off).be32(signed[i].length).be32(FAT_ALIGN);
    parts.push(new Uint8Array(off - pos), signed[i]);
    pos = off + signed[i].length;
  });
  return concat([w.result(), ...parts]);
}

