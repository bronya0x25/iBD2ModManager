// The iBD2ModManager-tagged app icon (step 4 of the patch), so the patched game is told apart from the original on
// the home screen. The pixel math is that of the former Python patcher (the same floating-point operations in the
// same order), so the command line draws the same pixels it did.
//
//   taggedIcons(car, pngs, sizes, {asset = "AppIcon", loadFont}) -> Promise<[Map(file name -> PNG bytes), source]>
//     car    the app's Assets.car bytes (or null): its largest image of `asset` is used (assetcar.js)
//     pngs   [[name, bytes]] the app's loose icon PNGs (Apple's CgBI form too), used when the catalog has none
//     sizes  [[file name, pixels]]
//
// The tag: the icon, opaque on black, with a capsule near the bottom that reads "iBD2ModManager". The capsule is 16%
// of the side high, centred, its bottom 7.5% of the side above the icon's bottom edge, as wide as its text plus
// padding (42% of its height each side) and at most 84% of the side. Under it a soft shadow (blur 3.5% of the side,
// 0.8% down), in it the icon blurred (drawn at 48 px, three box-blur passes of radius 2) and darkened by 46% black,
// around it a white hairline at 30%, then the text in white, 56% of the capsule's height, optically centred on its
// capital letters. Images are downscaled by area averaging (halving first while the source is at least twice the
// size), enlarged bilinearly when only a smaller source exists.
//
// The text is Arial Bold, which macOS and Windows both ship. A page cannot read the system's font files, and no font
// or picture of text ships with the tools, so loadFont decides where the letters come from:
//   TrueTypeFont(bytes)  the outlines of a font file, filled with anti-aliasing (the command line: the system's Arial
//                        Bold, DejaVu Sans Bold or Liberation Sans Bold elsewhere)
//   CanvasFont()         the browser draws the letters with its own Arial Bold (the same layout: advances, positions
//                        and cap height. Only the anti-aliasing of the letters differs)

import { be16, bei16, be32, crc32, deflate, inflate, ZlibError } from "./bytes.js";
import * as assetcar from "./assetcar.js";

export const TAG_TEXT = "iBD2ModManager";

export class IconError extends Error {
  constructor(m) { super(m); this.name = "IconError"; }
}

// -------------------------------------------------------------------------------------------------------- PNG ---
const PNG_SIG = [0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a];
const tag = (b, p) => String.fromCharCode(b[p], b[p + 1], b[p + 2], b[p + 3]);

export async function readPng(data) {
  for (let i = 0; i < 8; i++) if (data[i] !== PNG_SIG[i]) throw new IconError("not a PNG");
  let p = 8, cgbi = false, plte = null, trns = null, ihdr = null;
  const idat = [];
  while (p + 8 <= data.length) {
    const n = be32(data, p), kind = tag(data, p + 4);
    const body = data.subarray(p + 8, p + 8 + n);
    if (kind === "CgBI") cgbi = true;
    else if (kind === "IHDR") {
      if (body.length !== 13) throw new IconError("unpack requires a buffer of 13 bytes");
      ihdr = [be32(body, 0), be32(body, 4), body[8], body[9], body[10], body[11], body[12]];
    } else if (kind === "PLTE") plte = body;
    else if (kind === "tRNS") trns = body;
    else if (kind === "IDAT") idat.push(body);
    else if (kind === "IEND") break;
    p += 12 + n;
  }
  if (!ihdr) throw new IconError("PNG without IHDR");
  const [w, h, depth, ctype, , , interlace] = ihdr;
  if (depth !== 8 || interlace || ![0, 2, 3, 4, 6].includes(ctype)) {
    throw new IconError(`unsupported PNG (bit depth ${depth}, colour type ${ctype}, interlace ${interlace})`);
  }
  let total = 0;
  for (const b of idat) total += b.length;
  const all = new Uint8Array(total);
  let o = 0;
  for (const b of idat) { all.set(b, o); o += b.length; }
  const raw = await inflate(all, cgbi ? "deflate-raw" : "deflate");
  const bpp = { 0: 1, 2: 3, 3: 1, 4: 2, 6: 4 }[ctype];
  const stride = w * bpp;
  const out = new Uint8Array(w * h * 4);
  let prev = new Uint8Array(stride), q = 0;
  for (let y = 0; y < h; y++) {
    if (q >= raw.length) throw new IconError("truncated PNG data");
    const f = raw[q];
    const line = raw.slice(q + 1, q + 1 + stride);
    if (line.length !== stride) throw new IconError("truncated PNG data");
    q += 1 + stride;
    if (f === 1) { for (let i = bpp; i < stride; i++) line[i] = (line[i] + line[i - bpp]) & 255; }
    else if (f === 2) { for (let i = 0; i < stride; i++) line[i] = (line[i] + prev[i]) & 255; }
    else if (f === 3) {
      for (let i = 0; i < stride; i++) { const left = i >= bpp ? line[i - bpp] : 0; line[i] = (line[i] + ((left + prev[i]) >> 1)) & 255; }
    } else if (f === 4) {
      for (let i = 0; i < stride; i++) {
        const a = i >= bpp ? line[i - bpp] : 0, b = prev[i], c = i >= bpp ? prev[i - bpp] : 0;
        const pa = Math.abs(b - c), pb = Math.abs(a - c), pc = Math.abs(a + b - 2 * c);
        line[i] = (line[i] + (pa <= pb && pa <= pc ? a : pb <= pc ? b : c)) & 255;
      }
    } else if (f !== 0) throw new IconError(`bad PNG filter ${f}`);
    const ob = y * w * 4;
    for (let x = 0; x < w; x++) {
      const d = ob + 4 * x;
      if (ctype === 6) { out[d] = line[4 * x]; out[d + 1] = line[4 * x + 1]; out[d + 2] = line[4 * x + 2]; out[d + 3] = line[4 * x + 3]; }
      else if (ctype === 2) { out[d] = line[3 * x]; out[d + 1] = line[3 * x + 1]; out[d + 2] = line[3 * x + 2]; out[d + 3] = 255; }
      else if (ctype === 0 || ctype === 4) {
        const g = line[x * bpp];
        out[d] = out[d + 1] = out[d + 2] = g;
        out[d + 3] = ctype === 4 ? line[x * 2 + 1] : 255;
      } else {
        if (plte === null) throw new IconError("palette PNG without PLTE");
        const k = line[x];
        out[d] = plte[3 * k]; out[d + 1] = plte[3 * k + 1]; out[d + 2] = plte[3 * k + 2];
        out[d + 3] = trns && k < trns.length ? trns[k] : 255;
      }
    }
    prev = line;
  }
  if (cgbi && (ctype === 2 || ctype === 6)) {
    for (let i = 0; i < out.length; i += 4) { const r = out[i]; out[i] = out[i + 2]; out[i + 2] = r; }
    if (ctype === 6) {
      for (let i = 0; i < out.length; i += 4) {
        const a = out[i + 3];
        if (a > 0 && a < 255) for (let c = 0; c < 3; c++) out[i + c] = Math.min(255, Math.floor((out[i + c] * 255 + (a >> 1)) / a));
      }
    }
  }
  return [w, h, out];
}

function chunk(kind, body) {
  const out = new Uint8Array(12 + body.length);
  const dv = new DataView(out.buffer);
  dv.setUint32(0, body.length);
  for (let i = 0; i < 4; i++) out[4 + i] = kind.charCodeAt(i);
  out.set(body, 8);
  dv.setUint32(8 + body.length, crc32(out.subarray(4, 8 + body.length)));
  return out;
}

// 8-bit RGB PNG, the filter per row chosen by the smallest sum of signed bytes among None, Sub and Up
export async function writePng(w, h, rgb) {
  const stride = w * 3;
  const raw = new Uint8Array(h * (stride + 1));
  let prev = new Uint8Array(stride);
  const sub = new Uint8Array(stride), up = new Uint8Array(stride);
  const score = (b) => { let s = 0; for (const v of b) s += v < 128 ? v : 256 - v; return s; };
  for (let y = 0; y < h; y++) {
    const line = rgb.subarray(y * stride, (y + 1) * stride);
    for (let i = 0; i < stride; i++) {
      sub[i] = i < 3 ? line[i] : (line[i] - line[i - 3]) & 255;
      up[i] = (line[i] - prev[i]) & 255;
    }
    let best = 0, bestLine = line, bestScore = score(line);
    const s1 = score(sub);
    if (s1 < bestScore) { best = 1; bestLine = sub; bestScore = s1; }
    const s2 = score(up);
    if (s2 < bestScore) { best = 2; bestLine = up; bestScore = s2; }
    const o = y * (stride + 1);
    raw[o] = best;
    raw.set(bestLine, o + 1);
    prev = line;
  }
  const ihdr = new Uint8Array(13);
  const dv = new DataView(ihdr.buffer);
  dv.setUint32(0, w); dv.setUint32(4, h);
  ihdr[8] = 8; ihdr[9] = 2;
  const parts = [Uint8Array.from(PNG_SIG), chunk("IHDR", ihdr), chunk("IDAT", await deflate(raw, "deflate")), chunk("IEND", new Uint8Array(0))];
  let n = 0;
  for (const p of parts) n += p.length;
  const out = new Uint8Array(n);
  let o = 0;
  for (const p of parts) { out.set(p, o); o += p.length; }
  return out;
}

// ------------------------------------------------------------------------------------------------ resampling ---
// Images are four float planes (R, G, B, A premultiplied), row-major.
function planesOf(w, h, rgba) {
  const n = w * h;
  const a = new Float64Array(n);
  for (let i = 0; i < n; i++) a[i] = rgba[4 * i + 3];
  const planes = [];
  for (let c = 0; c < 3; c++) {
    const p = new Float64Array(n);
    for (let i = 0; i < n; i++) p[i] = rgba[4 * i + c] * a[i] / 255.0;
    planes.push(p);
  }
  planes.push(a);
  return planes;
}

function halve(w, h, planes) {
  const nw = Math.floor(w / 2), nh = Math.floor(h / 2);
  const out = planes.map((pl) => {
    const res = new Float64Array(nw * nh);
    for (let y = 0; y < nh; y++) {
      const r0 = 2 * y * w, r1 = (2 * y + 1) * w;
      for (let x = 0; x < nw; x++) {
        res[y * nw + x] = (pl[r0 + 2 * x] + pl[r0 + 2 * x + 1] + pl[r1 + 2 * x] + pl[r1 + 2 * x + 1]) * 0.25;
      }
    }
    return res;
  });
  return [nw, nh, out];
}

function weights(src, dst) {
  const out = [];
  const scale = src / dst;
  for (let i = 0; i < dst; i++) {
    let ws;
    if (scale >= 1) {
      const a = i * scale, b = (i + 1) * scale;
      ws = [];
      let j = Math.trunc(a);
      while (j < b && j < src) {
        const lo = Math.max(a, j), hi = Math.min(b, j + 1);
        if (hi > lo) ws.push([j, (hi - lo) / scale]);
        j += 1;
      }
    } else {
      const x = (i + 0.5) * scale - 0.5;
      const j = Math.floor(x);
      const f = x - j;
      const j0 = Math.min(Math.max(j, 0), src - 1), j1 = Math.min(Math.max(j + 1, 0), src - 1);
      ws = [[j0, 1 - f], [j1, f]];
    }
    out.push(ws);
  }
  return out;
}

// Halvings already made of a set of planes: every size starts from the same source, so the pyramid is built once
// (the same numbers as halving again, without the garbage a phone's browser may keep around).
const halves = new WeakMap();

function resize(w, h, planes, nw, nh) {
  while (w >= 2 * nw && h >= 2 * nh && w % 2 === 0 && h % 2 === 0) {
    let next = halves.get(planes);
    if (!next) { next = halve(w, h, planes); halves.set(planes, next); }
    [w, h, planes] = next;
  }
  if (w === nw && h === nh) return planes;
  const wx = weights(w, nw), wy = weights(h, nh);
  return planes.map((pl) => {
    const tmp = new Float64Array(h * nw);
    for (let y = 0; y < h; y++) {
      const o = y * w;
      for (let x = 0; x < nw; x++) {
        let s = 0;
        for (const [j, k] of wx[x]) s += pl[o + j] * k;
        tmp[y * nw + x] = s;
      }
    }
    const res = new Float64Array(nw * nh);
    for (let y = 0; y < nh; y++) {
      const ws = wy[y];
      for (let x = 0; x < nw; x++) {
        let s = 0;
        for (const [j, k] of ws) s += tmp[j * nw + x] * k;
        res[y * nw + x] = s;
      }
    }
    return res;
  });
}

function boxBlur(n, planes, r, passes) {
  const k = 1.0 / (2 * r + 1);
  return planes.map((pl) => {
    const a = Float64Array.from(pl);
    for (let p = 0; p < passes; p++) {
      const b = new Float64Array(n * n);
      for (let y = 0; y < n; y++) {
        const o = y * n;
        for (let x = 0; x < n; x++) {
          let s = 0;
          for (let d = -r; d <= r; d++) s += a[o + Math.min(n - 1, Math.max(0, x + d))];
          b[o + x] = s * k;
        }
      }
      for (let y = 0; y < n; y++) {
        for (let x = 0; x < n; x++) {
          let s = 0;
          for (let d = -r; d <= r; d++) s += b[Math.min(n - 1, Math.max(0, y + d)) * n + x];
          a[y * n + x] = s * k;
        }
      }
    }
    return a;
  });
}

// --------------------------------------------------------------------------------------------------- TrueType ---
// The parts of a TrueType (glyf) font the tag needs: cmap format 4, advances, outlines, kern format 0.
export class TrueTypeFont {
  constructor(data, name = "the font") {
    this.d = data;
    const d = data;
    const sfnt = be32(d, 0);
    if (sfnt !== 0x00010000 && sfnt !== 0x74727565) throw new IconError(`${name} is not a TrueType font`);
    const n = be16(d, 4);
    this.t = new Map();
    for (let i = 0; i < n; i++) {
      const o = 12 + 16 * i;
      this.t.set(tag(d, o), [be32(d, o + 8), be32(d, o + 12)]);
    }
    for (const need of ["head", "cmap", "hhea", "hmtx", "loca", "glyf", "maxp"]) {
      if (!this.t.has(need)) throw new IconError(`${name} has no ${need} table`);
    }
    const head = this.t.get("head")[0];
    this.upem = be16(d, head + 18);
    this.locaLong = bei16(d, head + 50) === 1;
    this.nglyphs = be16(d, this.t.get("maxp")[0] + 4);
    this.nmetrics = be16(d, this.t.get("hhea")[0] + 34);
    this.cmap = this._cmap();
    this.kern = this._kern();
    this.cap = null;
    if (this.t.has("OS/2")) {
      const [off, length] = this.t.get("OS/2");
      if (be16(d, off) >= 2 && length >= 90) this.cap = bei16(d, off + 88);
    }
    if (!this.cap) {
      let max = null;
      for (const c of this.outline(this.glyph("H"))) for (const p of c) if (max === null || p[1] > max) max = p[1];
      this.cap = max !== null ? max : this.upem * 0.7;
    }
  }

  _cmap() {
    const d = this.d, off = this.t.get("cmap")[0];
    const n = be16(d, off + 2);
    for (let i = 0; i < n; i++) {
      const pid = be16(d, off + 4 + 8 * i), eid = be16(d, off + 6 + 8 * i), sub = be32(d, off + 8 + 8 * i);
      const ok = (pid === 3 && eid === 1) || (pid === 0 && eid === 3) || (pid === 0 && eid === 4) || (pid === 3 && eid === 10);
      if (ok && be16(d, off + sub) === 4) return off + sub;
    }
    throw new IconError("the font has no Unicode cmap (format 4)");
  }

  glyph(ch) {
    const d = this.d, p = this.cmap;
    const seg2 = be16(d, p + 6);
    const ends = p + 14, starts = p + 16 + seg2;
    const deltas = starts + seg2, ranges = starts + 2 * seg2;
    const c = ch.codePointAt(0);
    for (let i = 0; i < seg2 / 2; i++) {
      if (be16(d, ends + 2 * i) >= c) {
        const start = be16(d, starts + 2 * i);
        if (start > c) return 0;
        const delta = bei16(d, deltas + 2 * i);
        const ro = be16(d, ranges + 2 * i);
        if (ro === 0) return (c + delta) & 0xffff;
        const g = be16(d, ranges + 2 * i + ro + 2 * (c - start));
        return g ? (g + delta) & 0xffff : 0;
      }
    }
    return 0;
  }

  advance(g) {
    return be16(this.d, this.t.get("hmtx")[0] + 4 * Math.min(g, this.nmetrics - 1));
  }

  kernPair(a, b) { return this.kern.get(a * 65536 + b) ?? 0; }

  _kern() {
    const pairs = new Map();
    if (!this.t.has("kern")) return pairs;
    const d = this.d, off = this.t.get("kern")[0];
    const version = be16(d, off), n = be16(d, off + 2);
    if (version !== 0) return pairs;
    let p = off + 4;
    for (let i = 0; i < n; i++) {
      const length = be16(d, p + 2), coverage = be16(d, p + 4);
      if ((coverage >> 8) === 0 && coverage & 1) {
        const np = be16(d, p + 6);
        for (let k = 0; k < np; k++) {
          const l = be16(d, p + 14 + 6 * k), r = be16(d, p + 16 + 6 * k), v = bei16(d, p + 18 + 6 * k);
          pairs.set(l * 65536 + r, v);
        }
      }
      p += length;
    }
    return pairs;
  }

  _glyf(g) {
    const d = this.d, loca = this.t.get("loca")[0];
    let a, b;
    if (this.locaLong) { a = be32(d, loca + 4 * g); b = be32(d, loca + 4 * g + 4); }
    else { a = 2 * be16(d, loca + 2 * g); b = 2 * be16(d, loca + 2 * g + 2); }
    return [this.t.get("glyf")[0] + a, b - a];
  }

  // contours of glyph g as [x, y, onCurve] in font units (y up)
  outline(g, depth = 0) {
    const d = this.d;
    const [off, length] = this._glyf(g);
    if (length === 0 || depth > 8) return [];
    const nc = bei16(d, off);
    let p = off + 10;
    if (nc < 0) {
      const contours = [];
      for (;;) {
        const flags = be16(d, p), gi = be16(d, p + 2);
        p += 4;
        let dx, dy;
        if (flags & 1) { dx = bei16(d, p); dy = bei16(d, p + 2); p += 4; }
        else { dx = (d[p] << 24) >> 24; dy = (d[p + 1] << 24) >> 24; p += 2; }
        let sx = 1.0, sy = 1.0;
        if (flags & 8) { sx = sy = bei16(d, p) / 16384.0; p += 2; }
        else if (flags & 0x40) { sx = bei16(d, p) / 16384.0; sy = bei16(d, p + 2) / 16384.0; p += 4; }
        else if (flags & 0x80) { sx = bei16(d, p) / 16384.0; sy = bei16(d, p + 6) / 16384.0; p += 8; }
        if (!(flags & 2)) dx = dy = 0;
        for (const c of this.outline(gi, depth + 1)) contours.push(c.map(([x, y, on]) => [x * sx + dx, y * sy + dy, on]));
        if (!(flags & 0x20)) return contours;
      }
    }
    const ends = [];
    for (let i = 0; i < nc; i++) ends.push(be16(d, p + 2 * i));
    p += 2 * nc;
    const ilen = be16(d, p);
    p += 2 + ilen;
    const npts = nc ? ends[ends.length - 1] + 1 : 0;
    let flags = [];
    while (flags.length < npts) {
      const f = d[p++];
      flags.push(f);
      if (f & 8) { const r = d[p++]; for (let k = 0; k < r; k++) flags.push(f); }
    }
    flags = flags.slice(0, npts);
    const coords = [];
    for (const [short, same] of [[2, 16], [4, 32]]) {
      let v = 0;
      const vals = [];
      for (const f of flags) {
        if (f & short) { const dd = d[p++]; v += f & same ? dd : -dd; }
        else if (!(f & same)) { v += bei16(d, p); p += 2; }
        vals.push(v);
      }
      coords.push(vals);
    }
    const contours = [];
    let start = 0;
    for (const e of ends) {
      const c = [];
      for (let i = start; i <= e; i++) c.push([coords[0][i], coords[1][i], Boolean(flags[i] & 1)]);
      contours.push(c);
      start = e + 1;
    }
    return contours;
  }

  textWidth(text, size) {
    const scale = size / this.upem;
    let pen = 0.0, prev = null;
    for (const ch of text) {
      const g = this.glyph(ch);
      if (prev !== null) pen += this.kernPair(prev, g);
      pen += this.advance(g);
      prev = g;
    }
    return pen * scale;
  }

  // Coverage (0..1) of `text` set at `size` pixels, its origin at (x0, baseline), on a w x h canvas (y down):
  // non-zero winding, exact horizontal coverage per span, 5 sub-rows per pixel.
  textLayer(text, size, x0, baseline, w, h) {
    const scale = size / this.upem;
    const edges = [];
    let pen = 0.0, prev = null;
    for (const ch of text) {
      const g = this.glyph(ch);
      if (prev !== null) pen += this.kernPair(prev, g);
      for (const contour of this.outline(g)) {
        const poly = polylines(contour).map(([x, y]) => [x0 + (pen + x) * scale, baseline - y * scale]);
        for (let i = 0; i < poly.length; i++) {
          const [ax, ay] = poly[i], [bx, by] = poly[(i + 1) % poly.length];
          if (ay !== by) edges.push([ax, ay, bx, by]);
        }
      }
      pen += this.advance(g);
      prev = g;
    }
    const cov = new Float64Array(w * h);
    const sub = 5;
    if (!edges.length) return cov;
    let mn = Infinity, mx = -Infinity;
    for (const e of edges) { mn = Math.min(mn, Math.min(e[1], e[3])); mx = Math.max(mx, Math.max(e[1], e[3])); }
    const yMin = Math.max(0, Math.trunc(mn)), yMax = Math.min(h - 1, Math.trunc(mx) + 1);
    const row = new Float64Array(w + 1);
    for (let py = yMin; py <= yMax; py++) {
      row.fill(0);
      for (let s = 0; s < sub; s++) {
        const y = py + (s + 0.5) / sub;
        const xs = [];
        for (const [ax, ay, bx, by] of edges) {
          if ((ay <= y && y < by) || (by <= y && y < ay)) xs.push([ax + (y - ay) * (bx - ax) / (by - ay), by > ay ? 1 : -1]);
        }
        xs.sort((p, q) => (p[0] < q[0] ? -1 : p[0] > q[0] ? 1 : p[1] - q[1]));
        let wind = 0;
        for (let i = 0; i < xs.length - 1; i++) {
          wind += xs[i][1];
          if (wind === 0) continue;
          const a = Math.max(0.0, xs[i][0]), b = Math.min(w, xs[i + 1][0]);
          if (b <= a) continue;
          const ia = Math.trunc(a), ib = Math.trunc(b);
          if (ia === ib) row[ia] += (b - a) / sub;
          else {
            row[ia] += (ia + 1 - a) / sub;
            for (let x = ia + 1; x < ib; x++) row[x] += 1.0 / sub;
            if (ib < w) row[ib] += (b - ib) / sub;
          }
        }
      }
      const o = py * w;
      for (let x = 0; x < w; x++) cov[o + x] = Math.min(1.0, row[x]);
    }
    return cov;
  }
}

// A contour's quadratic outline as a closed polyline (implied on-curve points between two off-curve ones)
function polylines(contour, steps = 6) {
  let pts = contour;
  if (!pts.length) return [];
  if (!pts[0][2]) {
    const k = pts.findIndex((p) => p[2]);
    if (k < 0) {
      const a = pts[0], b = pts[1 % pts.length];
      pts = [[(a[0] + b[0]) / 2, (a[1] + b[1]) / 2, true], ...pts];
    } else pts = pts.slice(k).concat(pts.slice(0, k));
  }
  const out = [[pts[0][0], pts[0][1]]];
  const n = pts.length;
  let i = 1;
  let cur = [pts[0][0], pts[0][1]];
  while (i <= n) {
    const p = pts[i % n];
    if (p[2]) {
      cur = [p[0], p[1]];
      out.push(cur);
      i += 1;
      continue;
    }
    const nxt = pts[(i + 1) % n];
    const end = nxt[2] ? [nxt[0], nxt[1]] : [(p[0] + nxt[0]) / 2, (p[1] + nxt[1]) / 2];
    for (let s = 1; s <= steps; s++) {
      const t = s / steps;
      const mt = 1 - t;
      out.push([mt * mt * cur[0] + 2 * mt * t * p[0] + t * t * end[0], mt * mt * cur[1] + 2 * mt * t * p[1] + t * t * end[1]]);
    }
    cur = end;
    i += nxt[2] ? 2 : 1;
  }
  return out;
}

// The browser's own Arial Bold, drawn on a canvas. Advances and the cap height are measured at a large size, so the
// letters sit where TrueTypeFont puts them, and the coverage is the canvas's anti-aliasing.
export class CanvasFont {
  constructor(family = 'Arial, "Liberation Sans", Arimo, "DejaVu Sans", Helvetica, sans-serif') {
    this.family = family;
    this.upem = 1000;   // measurements are in pixels at this size
    const ctx = makeContext(8, 8);
    ctx.font = this._font(this.upem);
    this.adv = new Map();
    this.measure = (s) => ctx.measureText(s);
    this.cap = ctx.measureText("H").actualBoundingBoxAscent;
    this.kerns = new Map();
  }
  _font(size) { return `bold ${size}px ${this.family}`; }
  advance(ch) {
    if (!this.adv.has(ch)) this.adv.set(ch, this.measure(ch).width);
    return this.adv.get(ch);
  }
  kernPair(a, b) {
    const k = a + b;
    if (!this.kerns.has(k)) {
      const v = this.measure(k).width - this.advance(a) - this.advance(b);
      this.kerns.set(k, Math.abs(v) < 0.01 ? 0 : v);
    }
    return this.kerns.get(k);
  }
  textWidth(text, size) {
    const scale = size / this.upem;
    let pen = 0.0, prev = null;
    for (const ch of text) {
      if (prev !== null) pen += this.kernPair(prev, ch);
      pen += this.advance(ch);
      prev = ch;
    }
    return pen * scale;
  }
  // TrueTypeFont's sampling with the browser's glyph shapes: the text is drawn SX times wider and SUB * K times taller, so
  // one canvas row is centred on each of the 5 sub-rows TrueTypeFont samples per pixel row, and a pixel's coverage on a
  // sub-row is the mean of its SX canvas columns (a thin cell's anti-aliasing is then close to its exact span).
  textLayer(text, size, x0, baseline, w, h) {
    const SX = 16, SUB = 5, K = 9, SY = SUB * K;
    const scale = size / this.upem;
    const probe = makeContext(8, 8);
    probe.font = this._font(size);
    const m = probe.measureText(text);
    const tw = this.textWidth(text, size);
    const yTop = Math.max(0, Math.floor(baseline - m.actualBoundingBoxAscent) - 2);
    const yBot = Math.min(h, Math.ceil(baseline + m.actualBoundingBoxDescent) + 2);
    const xLeft = Math.max(0, Math.floor(x0 - Math.max(0, m.actualBoundingBoxLeft)) - 2);
    const xRight = Math.min(w, Math.ceil(x0 + Math.max(tw, m.actualBoundingBoxRight)) + 2);
    const cov = new Float64Array(w * h);
    if (yBot <= yTop || xRight <= xLeft) return cov;
    const cw = (xRight - xLeft) * SX, ch = (yBot - yTop) * SY;
    const ctx = makeContext(cw, ch);
    ctx.clearRect(0, 0, cw, ch);
    ctx.setTransform(SX, 0, 0, SY, -xLeft * SX, -yTop * SY);
    ctx.font = this._font(size);
    ctx.fillStyle = "#ffffff";
    ctx.textBaseline = "alphabetic";
    ctx.textAlign = "left";
    let pen = 0.0, prev = null;
    for (const c of text) {
      if (prev !== null) pen += this.kernPair(prev, c);
      ctx.fillText(c, x0 + pen * scale, baseline);
      pen += this.advance(c);
      prev = c;
    }
    // read back only the sampled rows (one canvas row per sub-row), not the whole canvas
    const rows = (yBot - yTop) * SUB;
    const alpha = new Uint8Array(rows * cw);
    for (let r = 0; r < rows; r++) {
      const py = Math.floor(r / SUB), s = r % SUB;
      const img = ctx.getImageData(0, py * SY + s * K + (K - 1) / 2, cw, 1).data;
      for (let i = 0; i < cw; i++) alpha[r * cw + i] = img[4 * i + 3];
    }
    ctx.canvas.width = ctx.canvas.height = 0;   // give the memory back now (iOS limits canvas memory)
    for (let py = yTop; py < yBot; py++) {
      for (let x = xLeft; x < xRight; x++) {
        let sum = 0;
        for (let s = 0; s < SUB; s++) {
          const o = ((py - yTop) * SUB + s) * cw + (x - xLeft) * SX;
          let a = 0;
          for (let k = 0; k < SX; k++) a += alpha[o + k];
          sum += a / (255 * SX) / SUB;
        }
        cov[py * w + x] = Math.min(1.0, sum);
      }
    }
    return cov;
  }
}

function makeContext(w, h) {
  let canvas;
  if (typeof document !== "undefined") {
    canvas = document.createElement("canvas");
    canvas.width = w;
    canvas.height = h;
  } else if (typeof OffscreenCanvas !== "undefined") {
    canvas = new OffscreenCanvas(w, h);
  } else {
    throw new IconError("no canvas to draw the tag's text with");
  }
  const ctx = canvas.getContext("2d", { willReadFrequently: true });
  if (!ctx) throw new IconError("no canvas to draw the tag's text with");
  return ctx;
}

// -------------------------------------------------------------------------------------------------------- tag ---
const pyRound = (v) => {   // Python's round(): half to even
  const f = Math.floor(v), d = v - f;
  if (d > 0.5) return f + 1;
  if (d < 0.5) return f;
  return f % 2 === 0 ? f : f + 1;
};

// the tagged icon at s x s pixels as RGB bytes
function render(srcW, srcH, srcPlanes, blurred48, font, s) {
  const base = resize(srcW, srcH, srcPlanes, s, s);
  const r = Float64Array.from(base[0]), g = Float64Array.from(base[1]), b = Float64Array.from(base[2]);
  const blur = resize(48, 48, blurred48, s, s);

  const h = s * 0.16;
  const pad = h * 0.42;
  const maxW = s * 0.84;
  let size = h * 0.56;
  let tw = font.textWidth(TAG_TEXT, size);
  if (tw > maxW - 2 * pad) {
    size *= (maxW - 2 * pad) / tw;
    tw = font.textWidth(TAG_TEXT, size);
  }
  const w = Math.min(maxW, tw + 2 * pad);
  const cx = s / 2.0, cy = s - s * 0.075 - h / 2.0;
  const rad = h / 2.0;
  const half = Math.max(0.0, w / 2.0 - rad);
  const dist = (x, y) => {
    const dx = Math.max(Math.abs(x - cx) - half, 0.0);
    const dy = y - cy;
    return Math.sqrt(dx * dx + dy * dy) - rad;
  };
  const cover = (d) => Math.min(1.0, Math.max(0.0, 0.5 - d));

  // shadow: the capsule blurred, 0.8% of the side down
  const sigma = s * 0.035 / 2;
  const br = Math.max(1, Math.trunc(pyRound(Math.sqrt(sigma * sigma + 0.25) - 0.5)));
  const off = s * 0.008;
  const padPx = Math.trunc(3 * br + 2);
  const xLo = Math.max(0, Math.trunc(cx - w / 2) - padPx), xHi = Math.min(s, Math.trunc(cx + w / 2) + padPx + 1);
  const yLo = Math.max(0, Math.trunc(cy - rad + off) - padPx), yHi = Math.min(s, Math.trunc(cy + rad + off) + padPx + 1);
  const bw = xHi - xLo, bh = yHi - yLo;
  const n = Math.max(bw, bh);
  let mask = new Float64Array(n * n);
  for (let y = 0; y < bh; y++) for (let x = 0; x < bw; x++) mask[y * n + x] = cover(dist(xLo + x + 0.5, yLo + y + 0.5 - off));
  mask = boxBlur(n, [mask], br, 3)[0];
  for (let y = 0; y < bh; y++) {
    for (let x = 0; x < bw; x++) {
      const a = 0.27 * mask[y * n + x];
      if (a > 0) {
        const i = (yLo + y) * s + xLo + x;
        r[i] *= 1 - a;
        g[i] *= 1 - a;
        b[i] *= 1 - a;
      }
    }
  }

  // the capsule: black 0.6, then (clipped) the blurred icon darkened by 0.46 black, then the hairline
  const hw = Math.max(1.0, s * 0.006);
  const y0 = Math.max(0, Math.trunc(cy - rad) - 1), y1 = Math.min(s, Math.trunc(cy + rad) + 2);
  const x0 = Math.max(0, Math.trunc(cx - w / 2) - 1), x1 = Math.min(s, Math.trunc(cx + w / 2) + 2);
  const planes = [[r, blur[0]], [g, blur[1]], [b, blur[2]]];
  for (let y = y0; y < y1; y++) {
    for (let x = x0; x < x1; x++) {
      const d = dist(x + 0.5, y + 0.5);
      const c = cover(d);
      const i = y * s + x;
      if (c > 0) {
        for (const [pl, bl] of planes) {
          let v = pl[i] * (1 - 0.6 * c);
          v = v * (1 - c) + bl[i] * c;
          pl[i] = v * (1 - 0.46 * c);
        }
      }
      const hc = Math.min(1.0, Math.max(0.0, hw / 2 + 0.5 - Math.abs(d + hw / 2)));
      if (hc > 0) {
        const a = 0.3 * hc;
        r[i] = r[i] * (1 - a) + 255 * a;
        g[i] = g[i] * (1 - a) + 255 * a;
        b[i] = b[i] * (1 - a) + 255 * a;
      }
    }
  }

  // the text, white, its baseline half a cap height under the capsule's middle
  const cap = font.cap * size / font.upem;
  const cov = font.textLayer(TAG_TEXT, size, cx - tw / 2, cy + cap / 2, s, s);
  for (let i = 0; i < cov.length; i++) {
    const c = cov[i];
    if (c > 0) {
      r[i] = r[i] * (1 - c) + 255 * c;
      g[i] = g[i] * (1 - c) + 255 * c;
      b[i] = b[i] * (1 - c) + 255 * c;
    }
  }

  const out = new Uint8Array(s * s * 3);
  const q = (v) => Math.min(255, Math.max(0, Math.trunc(v + 0.5)));
  for (let i = 0; i < s * s; i++) { out[3 * i] = q(r[i]); out[3 * i + 1] = q(g[i]); out[3 * i + 2] = q(b[i]); }
  return out;
}

export async function taggedIcons(car, pngs, sizes, { asset = "AppIcon", loadFont }) {
  const candidates = [], notes = [];
  if (car && car.length) {
    try {
      const [w, h, px] = await assetcar.largest(car, asset);
      candidates.push([w * h, w, h, px, `Assets.car ${asset} ${w}x${h}`]);
    } catch (e) {
      if (!(e instanceof assetcar.CarError)) throw e;
      notes.push(`Assets.car: ${e.message}`);
    }
  }
  for (const [name, data] of pngs) {
    try {
      const [w, h, px] = await readPng(data);
      candidates.push([w * h, w, h, px, `${name} ${w}x${h}`]);
    } catch (e) {
      if (!(e instanceof IconError || e instanceof ZlibError || e instanceof RangeError)) throw e;
      notes.push(`${name}: ${e.message}`);
    }
  }
  let pool = candidates.filter((c) => c[1] === c[2]);
  if (!pool.length) pool = candidates;
  if (!pool.length) throw new IconError(`no readable icon (${notes.join(" / ") || "no sources"})`);
  let best = pool[0];
  for (const c of pool) if (c[0] > best[0]) best = c;
  const [, w, h, px, source] = best;
  const font = await loadFont();
  const planes = planesOf(w, h, px);
  const blurred = boxBlur(48, resize(w, h, planes, 48, 48), 2, 3);
  const files = new Map();
  for (const [fname, side] of sizes) files.set(fname, await writePng(side, side, render(w, h, planes, blurred, font, side)));
  return [files, source];
}

