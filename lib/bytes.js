// Byte helpers shared by the patcher modules (browser and Node alike: no Node or DOM APIs here).

export const utf8 = new TextEncoder();
const utf8Dec = new TextDecoder("utf-8");                  // invalid sequences become U+FFFD, like Python's errors="replace"
const utf8Strict = new TextDecoder("utf-8", { fatal: true });

export function decodeUtf8(b) { return utf8Dec.decode(b); }
export function decodeUtf8Strict(b) { return utf8Strict.decode(b); }

export function isAscii(s) {
  for (let i = 0; i < s.length; i++) if (s.charCodeAt(i) > 0x7f) return false;
  return true;
}

export function asciiBytes(s) {
  const out = new Uint8Array(s.length);
  for (let i = 0; i < s.length; i++) out[i] = s.charCodeAt(i);
  return out;
}

export function latin1(b, start = 0, end = b.length) {
  let s = "";
  for (let i = start; i < end; i += 8192) s += String.fromCharCode.apply(null, b.subarray(i, Math.min(end, i + 8192)));
  return s;
}

// cp437 (Python's codec: 0x00-0x7F are ASCII, the rest below)
const CP437_HIGH = "ÇüéâäàåçêëèïîìÄÅ" +
  "ÉæÆôöòûùÿÖÜ¢£¥₧ƒ" +
  "áíóúñÑªº¿⌐¬½¼¡«»" +
  "░▒▓│┤╡╢╖╕╣║╗╝╜╛┐" +
  "└┴┬├─┼╞╟╚╔╩╦╠═╬╧" +
  "╨╤╥╙╘╒╓╫╪┘┌█▄▌▐▀" +
  "αßΓπΣσµτΦΘΩδ∞φε∩" +
  "≡±≥≤⌠⌡÷≈°∙·√ⁿ²■ ";
const CP437_ENC = new Map([...CP437_HIGH].map((c, i) => [c, 0x80 + i]));

export function decodeCp437(b) {
  let s = "";
  for (const v of b) s += v < 0x80 ? String.fromCharCode(v) : CP437_HIGH[v - 0x80];
  return s;
}

export function encodeCp437(s) {
  const out = [];
  for (const c of s) {
    const v = c.charCodeAt(0);
    if (c.length === 1 && v < 0x80) out.push(v);
    else if (CP437_ENC.has(c)) out.push(CP437_ENC.get(c));
    else throw new RangeError(`'charmap' codec can't encode character '${c}'`);
  }
  return Uint8Array.from(out);
}

export function concat(parts) {
  let n = 0;
  for (const p of parts) n += p.length;
  const out = new Uint8Array(n);
  let o = 0;
  for (const p of parts) { out.set(p, o); o += p.length; }
  return out;
}

export function equal(a, b) {
  if (a.length !== b.length) return false;
  for (let i = 0; i < a.length; i++) if (a[i] !== b[i]) return false;
  return true;
}

export function dv(b) { return new DataView(b.buffer, b.byteOffset, b.byteLength); }

// Little-endian and big-endian readers. Out-of-range reads throw RangeError (Python's struct.error).
export const le16 = (b, o) => dv(b).getUint16(o, true);
export const le32 = (b, o) => dv(b).getUint32(o, true);
export const lei32 = (b, o) => dv(b).getInt32(o, true);
export const le64 = (b, o) => { const d = dv(b); return d.getUint32(o + 4, true) * 0x100000000 + d.getUint32(o, true); };
export const le64n = (b, o) => dv(b).getBigUint64(o, true);
export const be16 = (b, o) => dv(b).getUint16(o, false);
export const bei16 = (b, o) => dv(b).getInt16(o, false);
export const be32 = (b, o) => dv(b).getUint32(o, false);
export const bei32 = (b, o) => dv(b).getInt32(o, false);
export const be64 = (b, o) => { const d = dv(b); return d.getUint32(o, false) * 0x100000000 + d.getUint32(o + 4, false); };

export function put16(b, o, v) { dv(b).setUint16(o, v, true); }
export function put32(b, o, v) { dv(b).setUint32(o, v >>> 0, true); }
export function put64(b, o, v) {
  const d = dv(b);
  d.setUint32(o, v % 0x100000000, true);
  d.setUint32(o + 4, Math.floor(v / 0x100000000), true);
}
export function putBe32(b, o, v) { dv(b).setUint32(o, v >>> 0, false); }
export function putBe64(b, o, v) {
  const d = dv(b);
  d.setUint32(o, Math.floor(v / 0x100000000), false);
  d.setUint32(o + 4, v % 0x100000000, false);
}

// A growable byte buffer for building records.
export class Writer {
  constructor(n = 256) { this.b = new Uint8Array(n); this.n = 0; }
  _room(k) {
    if (this.n + k <= this.b.length) return;
    let m = this.b.length * 2;
    while (m < this.n + k) m *= 2;
    const nb = new Uint8Array(m);
    nb.set(this.b.subarray(0, this.n));
    this.b = nb;
  }
  bytes(x) { this._room(x.length); this.b.set(x, this.n); this.n += x.length; return this; }
  u8(v) { this._room(1); this.b[this.n++] = v & 0xff; return this; }
  u16(v) { this._room(2); put16(this.b, this.n, v); this.n += 2; return this; }
  u32(v) { this._room(4); put32(this.b, this.n, v); this.n += 4; return this; }
  u64(v) { this._room(8); put64(this.b, this.n, v); this.n += 8; return this; }
  be16(v) { this._room(2); dv(this.b).setUint16(this.n, v, false); this.n += 2; return this; }
  be32(v) { this._room(4); putBe32(this.b, this.n, v); this.n += 4; return this; }
  be64(v) { this._room(8); putBe64(this.b, this.n, v); this.n += 8; return this; }
  zeros(k) { this._room(k); this.b.fill(0, this.n, this.n + k); this.n += k; return this; }
  get length() { return this.n; }
  result() { return this.b.slice(0, this.n); }
}

// CRC-32 (zlib's), slicing by 4.
const CRC_T = (() => {
  const t = new Uint32Array(4 * 256);
  for (let i = 0; i < 256; i++) {
    let c = i;
    for (let k = 0; k < 8; k++) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1;
    t[i] = c >>> 0;
  }
  for (let i = 0; i < 256; i++) {
    t[256 + i] = (t[t[i] & 0xff] ^ (t[i] >>> 8)) >>> 0;
    t[512 + i] = (t[t[256 + i] & 0xff] ^ (t[256 + i] >>> 8)) >>> 0;
    t[768 + i] = (t[t[512 + i] & 0xff] ^ (t[512 + i] >>> 8)) >>> 0;
  }
  return t;
})();

export function crc32(b, crc = 0) {
  let c = ~crc >>> 0;
  let i = 0;
  const n = b.length;
  const t = CRC_T;
  for (; i + 4 <= n; i += 4) {
    c ^= b[i] | (b[i + 1] << 8) | (b[i + 2] << 16) | (b[i + 3] << 24);
    c = t[768 + (c & 0xff)] ^ t[512 + ((c >>> 8) & 0xff)] ^ t[256 + ((c >>> 16) & 0xff)] ^ t[c >>> 24];
  }
  for (; i < n; i++) c = t[(c ^ b[i]) & 0xff] ^ (c >>> 8);
  return ~c >>> 0;
}

export function hex(b) {
  let s = "";
  for (const v of b) s += v.toString(16).padStart(2, "0");
  return s;
}

// Python's "%#x"
export function pyHex(v) { return "0x" + (typeof v === "bigint" ? v : Math.trunc(v)).toString(16); }

// ---- compression: the platform's own (de)compressors (CompressionStream / DecompressionStream) ----
async function runStream(stream, data) {
  const out = [];
  const writer = stream.writable.getWriter();
  const reader = stream.readable.getReader();
  const pump = (async () => {
    for (;;) {
      const { value, done } = await reader.read();
      if (done) break;
      out.push(value);
    }
  })();
  // Feed in pieces so big inputs never sit twice in a single internal buffer.
  const STEP = 1 << 20;
  try {
    for (let i = 0; i < data.length; i += STEP) await writer.write(data.subarray(i, Math.min(data.length, i + STEP)));
    await writer.close();
  } catch (e) {
    await pump.catch(() => {});
    throw e;
  }
  await pump;
  return out.length === 1 ? out[0] : concat(out);
}

export class ZlibError extends Error {}

// format: "deflate-raw" (zip entries, CgBI PNGs) or "deflate" (zlib wrapper: PNG, Assets.car)
export async function inflate(data, format = "deflate-raw") {
  try {
    return await runStream(new DecompressionStream(format), data);
  } catch (e) {
    throw new ZlibError(`Error while decompressing data: ${e && e.message ? e.message : e}`);
  }
}

export async function deflate(data, format = "deflate-raw") {
  return runStream(new CompressionStream(format), data);
}

// Hashes through Web Crypto (crypto.subtle: a secure context in browsers, localhost counts).
export async function digest(alg, data) {
  return new Uint8Array(await globalThis.crypto.subtle.digest(alg, data));
}
