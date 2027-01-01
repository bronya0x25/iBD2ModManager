// Reads an image set out of an iOS asset catalog (Assets.car), only what the tagged icon needs.
//   largest(data, name = "AppIcon") -> Promise<[width, height, straight RGBA, rendition name]>

import { be16, be32, le16, le32, inflate } from "./bytes.js";
import * as lzfse from "./lzfse.js";

export class CarError extends Error {
  constructor(m) { super(m); this.name = "CarError"; }
}

const IDENTIFIER = 17;
const FMT_ARGB = 0x41524742;

function ascii(b) { let s = ""; for (const c of b) s += c < 0x80 ? String.fromCharCode(c) : "�"; return s; }
function startsWith(b, s) { for (let i = 0; i < s.length; i++) if (b[i] !== s.charCodeAt(i)) return false; return b.length >= s.length; }

class Bom {
  constructor(data) {
    if (!startsWith(data, "BOMStore")) throw new CarError("not an asset catalog (no BOMStore header)");
    this.data = data;
    const idxOff = be32(data, 16), varsOff = be32(data, 24);
    const count = be32(data, idxOff);
    this.blocks = [];
    for (let i = 0; i < count; i++) this.blocks.push([be32(data, idxOff + 4 + 8 * i), be32(data, idxOff + 8 + 8 * i)]);
    const nvars = be32(data, varsOff);
    let p = varsOff + 4;
    this.vars = new Map();
    for (let i = 0; i < nvars; i++) {
      const bi = be32(data, p), nl = data[p + 4];
      this.vars.set(ascii(data.subarray(p + 5, p + 5 + nl)), bi);
      p += 5 + nl;
    }
  }
  block(i) {
    if (i >= this.blocks.length) throw new CarError(`block ${i} out of range`);
    const [a, n] = this.blocks[i];
    if (a + n > this.data.length) throw new CarError(`block ${i} runs past the end of the file`);
    return this.data.subarray(a, a + n);
  }
  var(name) {
    if (!this.vars.has(name)) throw new CarError(`the catalog has no ${name}`);
    return this.block(this.vars.get(name));
  }
  *tree(name) {
    const t = this.var(name);
    if (!startsWith(t, "tree")) throw new CarError(`${name} is not a tree`);
    let node = be32(t, 8);
    let depth = 0;
    for (; depth < 64; depth++) {
      const b = this.block(node);
      const isLeaf = be16(b, 0), count = be16(b, 2);
      if (isLeaf) break;
      if (count === 0) return;
      node = be32(b, 12);
    }
    if (depth === 64) throw new CarError(`${name}: tree too deep`);
    const seen = new Set();
    while (node && !seen.has(node)) {
      seen.add(node);
      const b = this.block(node);
      const count = be16(b, 2), forward = be32(b, 4);
      for (let i = 0; i < count; i++) {
        const vi = be32(b, 12 + 8 * i), ki = be32(b, 16 + 8 * i);
        yield [this.block(ki), this.block(vi)];
      }
      node = forward;
    }
  }
}

function identifier(bom, name) {
  const want = new TextEncoder().encode(name);
  for (const [key, value] of bom.tree("FACETKEYS")) {
    let end = key.length;
    while (end > 0 && key[end - 1] === 0) end--;
    if (end !== want.length || !want.every((v, i) => key[i] === v)) continue;
    const n = le16(value, 4);
    const attrs = new Map();
    for (let i = 0; i < n; i++) attrs.set(le16(value, 6 + 4 * i), le16(value, 8 + 4 * i));
    if (attrs.has(IDENTIFIER)) return attrs.get(IDENTIFIER);
  }
  throw new CarError(`the catalog has no asset named ${name}`);
}

async function decompress(kind, payload) {
  if (kind === 0) return payload;
  if (kind === 2) return inflate(payload, "deflate");
  if (kind === 4) return lzfse.decompress(payload);
  throw new CarError(`compression ${kind} is not supported`);
}

async function pixels(rd, width, height) {
  if (!startsWith(rd, "MLEC")) throw new CarError("the rendition is not a plain bitmap");
  const kind = le32(rd, 8), n = le32(rd, 12);
  const row = width * 4;
  let px;
  if (startsWith(rd.subarray(16), "KCBC")) {
    const parts = [];
    let p = 16, total = 0;
    for (let i = 0; i < n; i++) {
      if (!startsWith(rd.subarray(p), "KCBC")) throw new CarError("bad strip header");
      const clen = le32(rd, p + 16);
      const part = await decompress(kind, rd.subarray(p + 20, p + 20 + clen));
      parts.push(part);
      total += part.length;
      p += 20 + clen;
    }
    px = new Uint8Array(total);
    let o = 0;
    for (const part of parts) { px.set(part, o); o += part.length; }
  } else {
    px = await decompress(kind, rd.subarray(16, 16 + n));
  }
  if (px.length < height * row) throw new CarError(`the rendition holds ${px.length} bytes, ${height * row} expected`);
  return px.subarray(0, height * row);
}

// premultiplied BGRA -> straight RGBA
function unpremultiplyBgra(px) {
  const out = new Uint8Array(px.length);
  let minA = 255;
  for (let i = 0; i < px.length; i += 4) {
    out[i] = px[i + 2]; out[i + 1] = px[i + 1]; out[i + 2] = px[i]; out[i + 3] = px[i + 3];
    if (px[i + 3] < minA) minA = px[i + 3];
  }
  if (minA < 255) {
    for (let i = 0; i < out.length; i += 4) {
      const a = out[i + 3];
      if (a === 0) { out[i] = out[i + 1] = out[i + 2] = 0; }
      else if (a < 255) {
        for (let c = 0; c < 3; c++) out[i + c] = Math.min(255, Math.floor((out[i + c] * 255 + (a >> 1)) / a));
      }
    }
  }
  return out;
}

function candidates(data, name) {
  const bom = new Bom(data);
  const ident = identifier(bom, name);
  const kf = bom.var("KEYFORMAT");
  const count = le32(kf, 8);
  const attrs = [];
  for (let i = 0; i < count; i++) attrs.push(le32(kf, 12 + 4 * i));
  const slot = attrs.indexOf(IDENTIFIER);
  if (slot < 0) throw new CarError("rendition keys carry no identifier");
  const found = [];
  for (const [key, csi] of bom.tree("RENDITIONS")) {
    if (key.length < 2 * count || le16(key, 2 * slot) !== ident) continue;
    if (!startsWith(csi, "ISTC") || csi.length < 184) continue;
    const width = le32(csi, 12), height = le32(csi, 16), fmt = le32(csi, 24);
    if (width === 0 || height === 0) continue;
    const nameBytes = csi.subarray(40, 168);
    const z = nameBytes.indexOf(0);
    const rname = new TextDecoder().decode(z >= 0 ? nameBytes.subarray(0, z) : nameBytes);
    const tlvLen = le32(csi, 168), rlen = le32(csi, 180);
    found.push([width * height, width, height, fmt, csi.subarray(184 + tlvLen, 184 + tlvLen + rlen), rname]);
  }
  // Python's list.sort is stable: equal sizes keep catalog order
  found.sort((a, b) => b[0] - a[0]);
  return found;
}

async function decode(width, height, fmt, rd) {
  if (fmt !== FMT_ARGB) {
    const b = [fmt & 0xff, (fmt >> 8) & 0xff, (fmt >> 16) & 0xff, (fmt >>> 24) & 0xff];
    throw new CarError(`pixel format b'${String.fromCharCode(...b)}'`);
  }
  try {
    return unpremultiplyBgra(await pixels(rd, width, height));
  } catch (e) {
    if (e instanceof CarError) throw e;
    throw new CarError(e.message);
  }
}

export async function largest(data, name = "AppIcon") {
  const errors = [];
  let list;
  try {
    list = candidates(data, name);
  } catch (e) {
    if (e instanceof CarError) throw e;
    if (e instanceof RangeError) throw new CarError(`truncated catalog (${e.message})`);
    throw e;
  }
  for (const [, width, height, fmt, rd, rname] of list) {
    try {
      return [width, height, await decode(width, height, fmt, rd), rname];
    } catch (e) {
      if (!(e instanceof CarError)) throw e;
      errors.push(`${rname}: ${e.message}`);
    }
  }
  throw new CarError(`no readable image of ${name} (${errors.slice(0, 3).join(" / ") || "no bitmap renditions"})`);
}
