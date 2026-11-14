// Property lists, read and written the way Python's plistlib (3.9 to 3.12) does it, so the Info.plist and the
// entitlements the patcher writes are byte for byte the ones the former Python patcher wrote.
//
// Values:  dict -> Map (keeps key order)   array -> Array   string -> string   true/false -> boolean
//          integer -> BigInt   real -> number   date -> PDate   data -> Uint8Array   UID -> UID   (binary null -> null)
//
//   loads(bytes)                         XML or binary, detected like plistlib.loads
//   dumpsXml(value, {sortKeys = true})   plistlib.dumps(value)
//   dumpsBinary(value, {sortKeys = true}) plistlib.dumps(value, fmt=FMT_BINARY)
//   pyEq(a, b)                           Python's == on such values (True == 1 == 1.0, dicts ignore order)

import { Writer, asciiBytes, isAscii, utf8 } from "./bytes.js";

export class InvalidFileException extends Error {
  constructor(message = "Invalid file") { super(message); this.name = "InvalidFileException"; }
}

export class UID {
  constructor(data) { this.data = BigInt(data); }
}

// ------------------------------------------------------------------------------------------------- dates ---
// A naive datetime, kept as microseconds since 2001-01-01 00:00:00 (plistlib's epoch for binary dates).
const US_PER_DAY = 86400000000n;
const ORD_2001 = 730486;   // date(2001, 1, 1).toordinal()

function daysBeforeYear(y) { y -= 1; return y * 365 + Math.floor(y / 4) - Math.floor(y / 100) + Math.floor(y / 400); }
function isLeap(y) { return y % 4 === 0 && (y % 100 !== 0 || y % 400 === 0); }
const DIM = [0, 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31];
function daysInMonth(y, m) { return m === 2 && isLeap(y) ? 29 : DIM[m]; }
function ymd2ord(y, m, d) {
  let n = daysBeforeYear(y);
  for (let i = 1; i < m; i++) n += daysInMonth(y, i);
  return n + d;
}
function ord2ymd(n) {
  // simple and exact: find the year, then the month
  let y = Math.max(1, Math.floor((n - 1) / 365.2425) + 1);
  while (daysBeforeYear(y) >= n) y--;
  while (daysBeforeYear(y + 1) < n) y++;
  let rest = n - daysBeforeYear(y);
  let m = 1;
  while (rest > daysInMonth(y, m)) { rest -= daysInMonth(y, m); m++; }
  return [y, m, rest];
}

export class PDate {
  constructor(us) { this.us = BigInt(us); }
  static fromParts(y, mo = 1, d = 1, h = 0, mi = 0, s = 0) {
    if (!(y >= 1 && y <= 9999) || !(mo >= 1 && mo <= 12) || !(d >= 1 && d <= daysInMonth(y, mo)) ||
        !(h >= 0 && h < 24) || !(mi >= 0 && mi < 60) || !(s >= 0 && s < 60)) throw new RangeError("date value out of range");
    const days = BigInt(ymd2ord(y, mo, d) - ORD_2001);
    return new PDate(days * US_PER_DAY + BigInt(((h * 60 + mi) * 60 + s)) * 1000000n);
  }
  parts() {
    let days = this.us / US_PER_DAY;
    let rem = this.us % US_PER_DAY;
    if (rem < 0n) { rem += US_PER_DAY; days -= 1n; }
    const [y, mo, d] = ord2ymd(Number(days) + ORD_2001);
    const secs = Number(rem / 1000000n);
    return [y, mo, d, Math.floor(secs / 3600), Math.floor(secs / 60) % 60, secs % 60];
  }
  // datetime(2001, 1, 1) + timedelta(seconds=f), with CPython's rounding of the fractional microseconds
  static fromSeconds(f) {
    if (!Number.isFinite(f)) throw new RangeError("cannot convert float to integer");
    const trunc = (x) => (x < 0 ? Math.ceil(x) : Math.floor(x));
    let ip = trunc(f);
    const fp = f - ip;
    let x = BigInt(ip) * 1000000n;
    let leftover = 0;
    if (fp !== 0) {
      const d = 1000000 * fp;
      const ip2 = trunc(d);
      x += BigInt(ip2);
      leftover += d - ip2;
    }
    if (leftover) {
      let whole = cRound(leftover);                     // C round(): half away from zero
      if (Math.abs(whole - leftover) === 0.5) {         // then CPython makes it half to even
        const odd = Number(((x % 2n) + 2n) % 2n);
        whole = 2.0 * cRound((leftover + odd) * 0.5) - odd;
      }
      x += BigInt(whole);
    }
    const out = new PDate(x);
    const y = out.parts()[0];
    if (y < 1 || y > 9999) throw new RangeError("date value out of range");
    return out;
  }
  totalSeconds() { return Number(this.us) / 1e6; }
}

function cRound(v) { return v < 0 ? -Math.floor(-v + 0.5) : Math.floor(v + 0.5); }

// ------------------------------------------------------------------------------------- Python semantics ---
function numeric(v) {
  if (typeof v === "boolean") return v ? 1n : 0n;
  if (typeof v === "bigint" || typeof v === "number") return v;
  return undefined;
}

export function pyEq(a, b) {
  if (a === b) return true;
  const na = numeric(a), nb = numeric(b);
  if (na !== undefined || nb !== undefined) {
    if (na === undefined || nb === undefined) return false;
    if (typeof na === "bigint" && typeof nb === "bigint") return na === nb;
    if (typeof na === "number" && typeof nb === "number") return na === nb;
    const f = typeof na === "number" ? na : nb;
    const i = typeof na === "bigint" ? na : nb;
    return Number.isInteger(f) && BigInt(f) === i;
  }
  if (typeof a === "string" || typeof b === "string") return false;
  if (a === null || b === null) return false;
  if (a instanceof Uint8Array && b instanceof Uint8Array) {
    if (a.length !== b.length) return false;
    for (let i = 0; i < a.length; i++) if (a[i] !== b[i]) return false;
    return true;
  }
  if (a instanceof PDate && b instanceof PDate) return a.us === b.us;
  if (a instanceof UID && b instanceof UID) return a.data === b.data;
  if (Array.isArray(a) && Array.isArray(b)) {
    if (a.length !== b.length) return false;
    for (let i = 0; i < a.length; i++) if (!pyEq(a[i], b[i])) return false;
    return true;
  }
  if (a instanceof Map && b instanceof Map) {
    if (a.size !== b.size) return false;
    for (const [k, v] of a) {
      if (!b.has(k)) return false;
      if (!pyEq(v, b.get(k))) return false;
    }
    return true;
  }
  return false;
}

// Python's `x in container`
export function pyIn(x, container) {
  if (Array.isArray(container)) return container.some((e) => pyEq(x, e));
  if (container instanceof Map) return container.has(x);
  if (typeof container === "string") {
    if (typeof x !== "string") throw new TypeError("'in <string>' requires string as left operand");
    return container.includes(x);
  }
  throw new TypeError("argument of type is not iterable");
}

export function isDict(v) { return v instanceof Map; }
export function isList(v) { return Array.isArray(v); }

// Python's truthiness, for `x or []`
export function truthy(v) {
  if (v === null || v === undefined || v === false) return false;
  if (typeof v === "bigint") return v !== 0n;
  if (typeof v === "number") return v !== 0;
  if (typeof v === "string" || Array.isArray(v) || v instanceof Uint8Array) return v.length > 0;
  if (v instanceof Map) return v.size > 0;
  return true;
}

// Iterating a value as Python's `for x in value` does (only what update_plist meets)
export function pyIter(v) {
  if (Array.isArray(v)) return v;
  if (v instanceof Map) return [...v.keys()];
  if (typeof v === "string") return [...v];
  if (v instanceof Uint8Array) return [...v].map(BigInt);
  throw new TypeError("object is not iterable");
}

// codepoint order, as Python sorts str
export function cmpStr(a, b) {
  if (a === b) return 0;
  const n = Math.min(a.length, b.length);
  for (let i = 0; i < n; i++) {
    const x = a.codePointAt(i), y = b.codePointAt(i);
    if (x !== y) return x < y ? -1 : 1;
    if (x > 0xffff) i++;
  }
  return a.length < b.length ? -1 : a.length > b.length ? 1 : 0;
}

function sortedItems(map) {
  const items = [...map.entries()];
  for (const [k] of items) if (typeof k !== "string") throw new TypeError("'<' not supported between keys");
  return items.sort((x, y) => cmpStr(x[0], y[0]));
}

// --------------------------------------------------------------------------------------------- detection ---
function startsWith(b, prefix) {
  if (b.length < prefix.length) return false;
  for (let i = 0; i < prefix.length; i++) if (b[i] !== prefix[i]) return false;
  return true;
}

export function isBinary(raw) { return startsWith(raw, asciiBytes("bplist00")); }

function isFmtXml(h) {
  for (const p of ["<?xml", "<plist"]) if (startsWith(h, asciiBytes(p))) return true;
  const enc16 = (s, be) => { const o = []; for (const c of s) { const v = c.charCodeAt(0); o.push(...(be ? [0, v] : [v, 0])); } return o; };
  for (const p of ["<?xml", "<plist"]) {
    if (startsWith(h, Uint8Array.from([0xef, 0xbb, 0xbf, ...asciiBytes(p)]))) return true;
    if (startsWith(h, Uint8Array.from([0xfe, 0xff, ...enc16(p, true)]))) return true;
    if (startsWith(h, Uint8Array.from([0xff, 0xfe, ...enc16(p, false)]))) return true;
  }
  return false;
}

export function loads(raw) {
  const header = raw.subarray(0, 32);
  if (isFmtXml(header)) return parseXml(raw);
  if (isBinary(header)) return parseBinary(raw);
  throw new InvalidFileException();
}

// ---------------------------------------------------------------------------------------- binary reader ---
const UNDEF = Symbol("undefined");

function parseBinary(raw) {
  const n = raw.length;
  let pos = 0;
  const read = (k) => { const s = raw.subarray(Math.min(pos, n), Math.min(pos + k, n)); pos += k; return s; };
  const beInt = (b) => { let v = 0n; for (const x of b) v = (v << 8n) | BigInt(x); return v; };
  const toNum = (v) => { if (v > BigInt(Number.MAX_SAFE_INTEGER)) throw new RangeError("too large"); return Number(v); };
  try {
    if (n < 32) throw new RangeError("negative seek value");
    pos = n - 32;
    const trailer = read(32);
    const offsetSize = trailer[6], refSize = trailer[7];
    const dv = new DataView(trailer.buffer, trailer.byteOffset, 32);
    const numObjects = toNum(dv.getBigUint64(8)), topObject = toNum(dv.getBigUint64(16)), offsetTable = toNum(dv.getBigUint64(24));
    const readInts = (count, size) => {
      const data = read(size * count);
      if (size === 1 || size === 2 || size === 4 || size === 8) {
        if (data.length !== size * count) throw new RangeError("unpack requires a buffer");
      } else if (!size || data.length !== size * count) {
        throw new InvalidFileException();
      }
      const out = new Array(count);
      for (let i = 0; i < count; i++) out[i] = toNum(beInt(data.subarray(i * size, (i + 1) * size)));
      return out;
    };
    pos = offsetTable;
    const offsets = readInts(numObjects, offsetSize);
    const objects = new Array(numObjects).fill(UNDEF);
    const getSize = (tokenL) => {
      if (tokenL === 0xf) {
        const b = read(1);
        if (!b.length) throw new RangeError("index out of range");
        const s = 1 << (b[0] & 3);
        const d = read(s);
        if (d.length !== s) throw new RangeError("unpack requires a buffer");
        return toNum(beInt(d));
      }
      return tokenL;
    };
    const readObject = (ref) => {
      if (!(ref >= 0 && ref < objects.length)) throw new RangeError("list index out of range");
      let result = objects[ref];
      if (result !== UNDEF) return result;
      pos = offsets[ref];
      const tb = read(1);
      if (!tb.length) throw new RangeError("index out of range");
      const token = tb[0], tokenH = token & 0xf0, tokenL = token & 0x0f;
      if (token === 0x00) result = null;
      else if (token === 0x08) result = false;
      else if (token === 0x09) result = true;
      else if (token === 0x0f) result = new Uint8Array(0);
      else if (tokenH === 0x10) {
        const b = read(1 << tokenL);
        let v = beInt(b);
        if (tokenL >= 3 && b.length && b[0] & 0x80) v -= 1n << BigInt(8 * b.length);
        result = v;
      } else if (token === 0x22) {
        const b = read(4);
        if (b.length !== 4) throw new RangeError("unpack requires a buffer of 4 bytes");
        result = new DataView(b.buffer, b.byteOffset, 4).getFloat32(0);
      } else if (token === 0x23) {
        const b = read(8);
        if (b.length !== 8) throw new RangeError("unpack requires a buffer of 8 bytes");
        result = new DataView(b.buffer, b.byteOffset, 8).getFloat64(0);
      } else if (token === 0x33) {
        const b = read(8);
        if (b.length !== 8) throw new RangeError("unpack requires a buffer of 8 bytes");
        result = PDate.fromSeconds(new DataView(b.buffer, b.byteOffset, 8).getFloat64(0));
      } else if (tokenH === 0x40) {
        const s = getSize(tokenL);
        const b = read(s);
        if (b.length !== s) throw new InvalidFileException();
        result = b.slice();
      } else if (tokenH === 0x50) {
        const s = getSize(tokenL);
        const b = read(s);
        if (b.length !== s) throw new InvalidFileException();
        for (const x of b) if (x > 0x7f) throw new RangeError("'ascii' codec can't decode");
        result = String.fromCharCode(...b);
      } else if (tokenH === 0x60) {
        const s = getSize(tokenL) * 2;
        const b = read(s);
        if (b.length !== s) throw new InvalidFileException();
        result = new TextDecoder("utf-16be", { fatal: true }).decode(b);
      } else if (tokenH === 0x80) {
        result = new UID(beInt(read(1 + tokenL)));
      } else if (tokenH === 0xa0) {
        const s = getSize(tokenL);
        const refs = readInts(s, refSize);
        result = [];
        objects[ref] = result;
        for (const r of refs) result.push(readObject(r));
      } else if (tokenH === 0xd0) {
        const s = getSize(tokenL);
        const keyRefs = readInts(s, refSize);
        const objRefs = readInts(s, refSize);
        result = new Map();
        objects[ref] = result;
        for (let i = 0; i < s; i++) {
          const k = readObject(keyRefs[i]);
          if (k instanceof Map || Array.isArray(k)) throw new InvalidFileException();
          result.set(k, readObject(objRefs[i]));
        }
      } else {
        throw new InvalidFileException();
      }
      objects[ref] = result;
      return result;
    };
    return readObject(topObject);
  } catch (e) {
    if (e instanceof InvalidFileException) throw e;
    throw new InvalidFileException();
  }
}

// ------------------------------------------------------------------------------------------- XML reader ---
// A small XML reader with what plistlib relies on from expat: elements, character data with the predefined and
// numeric entities, CDATA, comments, processing instructions and a DOCTYPE (entity declarations are refused).
export class XmlError extends Error {}

function decodeXmlBytes(raw) {
  if (raw[0] === 0xfe && raw[1] === 0xff) return new TextDecoder("utf-16be", { fatal: true }).decode(raw.subarray(2));
  if (raw[0] === 0xff && raw[1] === 0xfe) return new TextDecoder("utf-16le", { fatal: true }).decode(raw.subarray(2));
  let body = raw;
  if (raw[0] === 0xef && raw[1] === 0xbb && raw[2] === 0xbf) body = raw.subarray(3);
  const head = String.fromCharCode(...body.subarray(0, Math.min(200, body.length)));
  const m = /^<\?xml[^>]*?encoding\s*=\s*["']([^"']+)["']/.exec(head);
  const enc = m ? m[1].toLowerCase() : "utf-8";
  try {
    if (enc === "utf-8" || enc === "utf8") return new TextDecoder("utf-8", { fatal: true }).decode(body);
    if (enc === "us-ascii" || enc === "ascii") {
      for (const x of body) if (x > 0x7f) throw new XmlError("not well-formed (invalid token)");
      return String.fromCharCode.apply(null, body);
    }
    if (enc === "iso-8859-1" || enc === "latin-1" || enc === "latin1") {
      let s = "";
      for (let i = 0; i < body.length; i += 8192) s += String.fromCharCode.apply(null, body.subarray(i, i + 8192));
      return s;
    }
  } catch (e) {
    throw new XmlError("not well-formed (invalid token)");
  }
  throw new XmlError(`unknown encoding: ${enc}`);
}

function decodeEntities(s, line) {
  if (/&(?!(#x[0-9a-fA-F]+|#[0-9]+|[A-Za-z_][\w.-]*);)/.test(s)) throw new XmlError(`not well-formed (invalid token): line ${line}`);
  return s.replace(/&(#x[0-9a-fA-F]+|#[0-9]+|[A-Za-z_][\w.-]*);?/g, (m, ent) => {
    if (!m.endsWith(";")) throw new XmlError(`not well-formed (invalid token): line ${line}`);
    if (ent[0] === "#") {
      const cp = ent[1] === "x" ? parseInt(ent.slice(2), 16) : parseInt(ent.slice(1), 10);
      if (!(cp > 0 && cp <= 0x10ffff) || (cp >= 0xd800 && cp <= 0xdfff)) throw new XmlError(`reference to invalid character number: line ${line}`);
      return String.fromCodePoint(cp);
    }
    const named = { amp: "&", lt: "<", gt: ">", quot: '"', apos: "'" }[ent];
    if (named === undefined) throw new XmlError(`undefined entity: line ${line}`);
    return named;
  });
}

function parseXml(raw) {
  let text = decodeXmlBytes(raw);
  text = text.replace(/\r\n?/g, "\n");
  const p = new PlistXmlBuilder();
  const stack = [];
  let i = 0, line = 1, seenRoot = false;
  const lineAt = (k) => { for (; i < k; i++) if (text.charCodeAt(i) === 10) line++; };
  const n = text.length;
  let pos = 0;
  while (pos < n) {
    const lt = text.indexOf("<", pos);
    const end = lt < 0 ? n : lt;
    if (end > pos) {
      const chunk = text.slice(pos, end);
      lineAt(pos);
      if (stack.length) p.data(decodeEntities(chunk, line));
      else if (chunk.trim()) throw new XmlError(`syntax error: line ${line}`);
      pos = end;
      continue;
    }
    lineAt(pos);
    p.line = line;
    if (text.startsWith("<!--", pos)) {
      const e = text.indexOf("-->", pos + 4);
      if (e < 0) throw new XmlError(`unclosed token: line ${line}`);
      pos = e + 3;
    } else if (text.startsWith("<![CDATA[", pos)) {
      const e = text.indexOf("]]>", pos + 9);
      if (e < 0 || !stack.length) throw new XmlError(`unclosed CDATA section: line ${line}`);
      p.data(text.slice(pos + 9, e));
      pos = e + 3;
    } else if (text.startsWith("<?", pos)) {
      const e = text.indexOf("?>", pos + 2);
      if (e < 0) throw new XmlError(`unclosed token: line ${line}`);
      pos = e + 2;
    } else if (text.startsWith("<!DOCTYPE", pos)) {
      let k = pos + 9, depth = 0, quote = null;
      for (; k < n; k++) {
        const c = text[k];
        if (quote) { if (c === quote) quote = null; continue; }
        if (c === '"' || c === "'") quote = c;
        else if (c === "[") depth++;
        else if (c === "]") depth--;
        else if (c === ">" && depth <= 0) break;
      }
      if (k >= n) throw new XmlError(`unclosed token: line ${line}`);
      if (/<!ENTITY/.test(text.slice(pos, k))) throw new InvalidFileException("XML entity declarations are not supported in plist files");
      pos = k + 1;
    } else if (text[pos + 1] === "/") {
      const e = text.indexOf(">", pos);
      if (e < 0) throw new XmlError(`unclosed token: line ${line}`);
      const name = text.slice(pos + 2, e).trim();
      if (stack.pop() !== name) throw new XmlError(`mismatched tag: line ${line}`);
      p.end(name);
      pos = e + 1;
    } else {
      let k = pos + 1, quote = null;
      for (; k < n; k++) {
        const c = text[k];
        if (quote) { if (c === quote) quote = null; continue; }
        if (c === '"' || c === "'") quote = c;
        else if (c === ">") break;
      }
      if (k >= n) throw new XmlError(`unclosed token: line ${line}`);
      let inner = text.slice(pos + 1, k);
      const selfClosing = inner.endsWith("/");
      if (selfClosing) inner = inner.slice(0, -1);
      const name = /^[^\s/>]+/.exec(inner);
      if (!name) throw new XmlError(`not well-formed (invalid token): line ${line}`);
      if (!stack.length && seenRoot) throw new XmlError(`junk after document element: line ${line}`);
      seenRoot = true;
      p.begin(name[0]);
      if (selfClosing) p.end(name[0]);
      else stack.push(name[0]);
      pos = k + 1;
    }
  }
  if (stack.length) throw new XmlError(`no element found: line ${line}`);
  if (!seenRoot) throw new XmlError(`no element found: line ${line}`);
  return p.root;
}

function pyInt(raw, base) {
  let s = raw.trim();
  let neg = false;
  if (s[0] === "+" || s[0] === "-") { neg = s[0] === "-"; s = s.slice(1); }
  if (base === 16) { if (/^0[xX]/.test(s)) s = s.slice(2); if (!/^_?[0-9a-fA-F]+(_[0-9a-fA-F]+)*$/.test(s)) throw new XmlError(`invalid literal for int() with base 16: '${raw}'`); }
  else if (!/^[0-9]+(_[0-9]+)*$/.test(s)) throw new XmlError(`invalid literal for int() with base 10: '${raw}'`);
  s = s.replace(/_/g, "");
  const v = BigInt(base === 16 ? "0x" + s : s);
  return neg ? -v : v;
}

function pyFloat(raw) {
  const s = raw.trim().toLowerCase();
  const m = /^([+-]?)(inf|infinity|nan)$/.exec(s);
  if (m) return m[2] === "nan" ? NaN : m[1] === "-" ? -Infinity : Infinity;
  if (!/^[+-]?((\d(_?\d)*)?\.?\d(_?\d)*|\d(_?\d)*\.)(e[+-]?\d(_?\d)*)?$/.test(s)) throw new XmlError(`could not convert string to float: '${raw}'`);
  return Number(s.replace(/_/g, ""));
}

function b64decode(s) {
  // binascii.a2b_base64: characters outside the alphabet are skipped
  const A = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  const out = [];
  let acc = 0, bits = 0, pads = 0;
  for (const c of s) {
    if (c === "=") { pads++; if (bits >= 2 && pads >= 1) break; continue; }
    const v = A.indexOf(c);
    if (v < 0) continue;
    acc = (acc << 6) | v;
    bits += 6;
    if (bits >= 8) { bits -= 8; out.push((acc >> bits) & 0xff); }
  }
  if (bits === 6) throw new XmlError("Incorrect padding");
  return Uint8Array.from(out);
}

const DATE_RE = /^(\d\d\d\d)(?:-(\d\d)(?:-(\d\d)(?:T(\d\d)(?::(\d\d)(?::(\d\d))?)?)?)?)?Z/;

class PlistXmlBuilder {
  constructor() { this.stack = []; this.currentKey = null; this.root = null; this.chunks = []; this.line = 1; }
  data(s) { this.chunks.push(s); }
  getData() { const d = this.chunks.join(""); this.chunks = []; return d; }
  add(v) {
    if (this.currentKey !== null) {
      if (!(this.stack[this.stack.length - 1] instanceof Map)) throw new XmlError(`unexpected element at line ${this.line}`);
      this.stack[this.stack.length - 1].set(this.currentKey, v);
      this.currentKey = null;
    } else if (!this.stack.length) {
      this.root = v;
    } else {
      if (!Array.isArray(this.stack[this.stack.length - 1])) throw new XmlError(`unexpected element at line ${this.line}`);
      this.stack[this.stack.length - 1].push(v);
    }
  }
  begin(name) {
    this.chunks = [];
    if (name === "dict") { const d = new Map(); this.add(d); this.stack.push(d); }
    else if (name === "array") { const a = []; this.add(a); this.stack.push(a); }
  }
  end(name) {
    switch (name) {
      case "dict":
        if (this.currentKey) throw new XmlError(`missing value for key '${this.currentKey}' at line ${this.line}`);
        this.stack.pop();
        break;
      case "array": this.stack.pop(); break;
      case "key":
        if (this.currentKey || !(this.stack[this.stack.length - 1] instanceof Map)) throw new XmlError(`unexpected key at line ${this.line}`);
        this.currentKey = this.getData();
        break;
      case "true": this.add(true); break;
      case "false": this.add(false); break;
      case "integer": {
        const raw = this.getData();
        this.add(raw.startsWith("0x") || raw.startsWith("0X") ? pyInt(raw, 16) : pyInt(raw, 10));
        break;
      }
      case "real": this.add(pyFloat(this.getData())); break;
      case "string": this.add(this.getData()); break;
      case "data": this.add(b64decode(this.getData())); break;
      case "date": {
        const m = DATE_RE.exec(this.getData());
        if (!m) throw new XmlError("bad date");
        const parts = m.slice(1).filter((x) => x !== undefined).map(Number);
        if (parts.length < 3) throw new XmlError("function missing required argument");
        this.add(PDate.fromParts(...parts));
        break;
      }
      default: break;
    }
  }
}

// ------------------------------------------------------------------------------------------- XML writer ---
const HEADER = '<?xml version="1.0" encoding="UTF-8"?>\n' +
  '<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">\n';
const CONTROL = /[\x00-\x08\x0b\x0c\x0e-\x1f]/;

function escapeXml(text) {
  if (CONTROL.test(text)) throw new RangeError("strings can't contain control characters, use bytes instead");
  return text.replace(/\r\n/g, "\n").replace(/\r/g, "\n").replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;");
}

// Python's repr(float)
export function pyFloatRepr(x) {
  if (Number.isNaN(x)) return "nan";
  if (x === Infinity) return "inf";
  if (x === -Infinity) return "-inf";
  if (x === 0) return Object.is(x, -0) ? "-0.0" : "0.0";
  const [m, e] = x.toExponential().split("e");
  const neg = m[0] === "-";
  const digits = (neg ? m.slice(1) : m).replace(".", "");
  const decpt = parseInt(e, 10) + 1;
  let s;
  if (decpt <= -4 || decpt > 16) {
    const ex = decpt - 1;
    s = digits[0] + (digits.length > 1 ? "." + digits.slice(1) : "") + "e" + (ex < 0 ? "-" : "+") + String(Math.abs(ex)).padStart(2, "0");
  } else if (decpt <= 0) {
    s = "0." + "0".repeat(-decpt) + digits;
  } else if (decpt < digits.length) {
    s = digits.slice(0, decpt) + "." + digits.slice(decpt);
  } else {
    s = digits + "0".repeat(decpt - digits.length) + ".0";
  }
  return (neg ? "-" : "") + s;
}

function b64lines(data, maxlinelength) {
  const A = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  const maxbin = Math.floor(maxlinelength / 4) * 3;
  const lines = [];
  for (let i = 0; i < data.length; i += maxbin) {
    const chunk = data.subarray(i, i + maxbin);
    let s = "";
    for (let j = 0; j < chunk.length; j += 3) {
      const a = chunk[j], b = chunk[j + 1], c = chunk[j + 2];
      s += A[a >> 2] + A[((a & 3) << 4) | ((b ?? 0) >> 4)];
      s += j + 1 < chunk.length ? A[((b & 15) << 2) | ((c ?? 0) >> 6)] : "=";
      s += j + 2 < chunk.length ? A[c & 63] : "=";
    }
    lines.push(s);
  }
  return lines;
}

export function dumpsXml(value, { sortKeys = true } = {}) {
  const out = [HEADER];
  let level = 0;
  const writeln = (line) => { out.push("\t".repeat(level) + line + "\n"); };
  const simple = (el, v) => { writeln(v === undefined ? `<${el}/>` : `<${el}>${escapeXml(v)}</${el}>`); };
  const two = (n) => String(n).padStart(2, "0");
  const writeValue = (v) => {
    if (typeof v === "string") simple("string", v);
    else if (v === true) simple("true");
    else if (v === false) simple("false");
    else if (typeof v === "bigint") {
      if (!(v >= -(1n << 63n) && v < 1n << 64n)) throw new RangeError(String(v));
      simple("integer", v.toString());
    } else if (typeof v === "number") simple("real", pyFloatRepr(v));
    else if (v instanceof Map) {
      if (v.size) {
        writeln("<dict>"); level++;
        for (const [k, x] of sortKeys ? sortedItems(v) : v) {
          if (typeof k !== "string") throw new TypeError("keys must be strings");
          simple("key", k);
          writeValue(x);
        }
        level--; writeln("</dict>");
      } else simple("dict");
    } else if (v instanceof Uint8Array) {
      writeln("<data>"); level++;
      level--;
      const maxlen = Math.max(16, 76 - 8 * level);
      for (const line of b64lines(v, maxlen)) if (line) writeln(line);
      level++;
      level--; writeln("</data>");
    } else if (v instanceof PDate) {
      const [y, mo, d, h, mi, s] = v.parts();
      simple("date", `${String(y).padStart(4, "0")}-${two(mo)}-${two(d)}T${two(h)}:${two(mi)}:${two(s)}Z`);
    } else if (Array.isArray(v)) {
      if (v.length) {
        writeln("<array>"); level++;
        for (const x of v) writeValue(x);
        level--; writeln("</array>");
      } else simple("array");
    } else throw new TypeError(`unsupported type: ${v === null ? "NoneType" : typeof v}`);
  };
  writeln('<plist version="1.0">');
  writeValue(value);
  writeln("</plist>");
  return utf8.encode(out.join(""));
}

// ---------------------------------------------------------------------------------------- binary writer ---
function countToSize(n) { return n < 2 ** 8 ? 1 : n < 2 ** 16 ? 2 : n < 2 ** 32 ? 4 : 8; }

function scalarKey(v) {
  if (typeof v === "string") return "s:" + v;
  if (typeof v === "bigint") return "i:" + v;
  if (typeof v === "boolean") return "b:" + v;
  if (typeof v === "number") return Number.isNaN(v) ? null : "f:" + (v === 0 ? "0" : String(v));
  if (v instanceof PDate) return "d:" + v.us;
  if (v instanceof Uint8Array) { let s = "y:"; for (const x of v) s += String.fromCharCode(x); return s; }
  return null;   // containers, None, UID: by identity
}

export function dumpsBinary(value, { sortKeys = true } = {}) {
  const objlist = [];
  const objtable = new Map();
  const idtable = new Map();
  const refnum = (v) => {
    const k = scalarKey(v);
    return k !== null ? objtable.get(k) : idtable.get(v);
  };
  const items = (d) => {
    const its = sortKeys ? sortedItems(d) : [...d.entries()];
    for (const [k] of its) if (typeof k !== "string") throw new TypeError("keys must be strings");
    return its;
  };
  const flatten = (v) => {
    const k = scalarKey(v);
    if (k !== null) { if (objtable.has(k)) return; }
    else if (idtable.has(v)) return;
    const ref = objlist.length;
    objlist.push(v);
    if (k !== null) objtable.set(k, ref); else idtable.set(v, ref);
    if (v instanceof Map) {
      const its = items(v);
      for (const [key] of its) flatten(key);
      for (const [, x] of its) flatten(x);
    } else if (Array.isArray(v)) {
      for (const x of v) flatten(x);
    }
  };
  flatten(value);
  const num = objlist.length;
  const offsets = new Array(num).fill(0);
  const refSize = countToSize(num);
  const w = new Writer(1024);
  const writeRef = (r) => { for (let i = refSize - 1; i >= 0; i--) w.u8(Math.floor(r / 2 ** (8 * i)) & 0xff); };
  const writeSize = (token, size) => {
    if (size < 15) w.u8(token | size);
    else if (size < 2 ** 8) w.u8(token | 0xf).u8(0x10).u8(size);
    else if (size < 2 ** 16) w.u8(token | 0xf).u8(0x11).be16(size);
    else if (size < 2 ** 32) w.u8(token | 0xf).u8(0x12).be32(size);
    else w.u8(token | 0xf).u8(0x13).be64(size);
  };
  const beBig = (v, n) => { const out = new Uint8Array(n); let x = BigInt.asUintN(8 * n, v); for (let i = n - 1; i >= 0; i--) { out[i] = Number(x & 0xffn); x >>= 8n; } return out; };
  w.bytes(asciiBytes("bplist00"));
  for (const v of objlist) {
    offsets[refnum(v)] = w.length;
    if (v === null) w.u8(0x00);
    else if (v === false) w.u8(0x08);
    else if (v === true) w.u8(0x09);
    else if (typeof v === "bigint") {
      if (v < 0n) { if (v < -(1n << 63n)) throw new RangeError(String(v)); w.u8(0x13).bytes(beBig(v, 8)); }
      else if (v < 1n << 8n) w.u8(0x10).u8(Number(v));
      else if (v < 1n << 16n) w.u8(0x11).be16(Number(v));
      else if (v < 1n << 32n) w.u8(0x12).be32(Number(v));
      else if (v < 1n << 63n) w.u8(0x13).bytes(beBig(v, 8));
      else if (v < 1n << 64n) w.u8(0x14).bytes(beBig(v, 16));
      else throw new RangeError(String(v));
    } else if (typeof v === "number") {
      const b = new Uint8Array(8); new DataView(b.buffer).setFloat64(0, v); w.u8(0x23).bytes(b);
    } else if (v instanceof PDate) {
      const b = new Uint8Array(8); new DataView(b.buffer).setFloat64(0, v.totalSeconds()); w.u8(0x33).bytes(b);
    } else if (v instanceof Uint8Array) {
      writeSize(0x40, v.length); w.bytes(v);
    } else if (typeof v === "string") {
      if (isAscii(v)) { writeSize(0x50, v.length); w.bytes(asciiBytes(v)); }
      else {
        if (typeof v.isWellFormed === "function" && !v.isWellFormed()) throw new RangeError("'utf-16-be' codec can't encode: surrogates not allowed");
        writeSize(0x60, v.length);
        for (let i = 0; i < v.length; i++) w.be16(v.charCodeAt(i));
      }
    } else if (v instanceof UID) {
      const d = v.data;
      if (d < 0n) throw new RangeError("UIDs must be positive");
      else if (d < 1n << 8n) w.u8(0x80).u8(Number(d));
      else if (d < 1n << 16n) w.u8(0x81).be16(Number(d));
      else if (d < 1n << 32n) w.u8(0x83).be32(Number(d));
      else if (d < 1n << 64n) w.u8(0x87).bytes(beBig(d, 8));
      else throw new RangeError(String(d));
    } else if (Array.isArray(v)) {
      writeSize(0xa0, v.length);
      for (const x of v) writeRef(refnum(x));
    } else if (v instanceof Map) {
      const its = items(v);
      writeSize(0xd0, its.length);
      for (const [k] of its) writeRef(refnum(k));
      for (const [, x] of its) writeRef(refnum(x));
    } else throw new TypeError(String(v));
  }
  const top = refnum(value);
  const tableOffset = w.length;
  const offSize = countToSize(tableOffset);
  for (const o of offsets) for (let i = offSize - 1; i >= 0; i--) w.u8(Math.floor(o / 2 ** (8 * i)) & 0xff);
  w.zeros(5).u8(0).u8(offSize).u8(refSize).be64(num).be64(top).be64(tableOffset);
  return w.result();
}

export function dumps(value, { binary = false, sortKeys = true } = {}) {
  return binary ? dumpsBinary(value, { sortKeys }) : dumpsXml(value, { sortKeys });
}

