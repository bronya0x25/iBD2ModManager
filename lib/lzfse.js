// LZFSE decompression (a port of the decoder of Apple's reference implementation,
// github.com/lzfse/lzfse, BSD-3-Clause), for the app icon in Assets.car.
//
// The reference reads its bit streams backwards through a 64-bit accumulator. Here a stream is a bit cursor into
// the buffer instead: the accumulator always holds the bits just below the cursor, so taking k bits from its top is
// reading bits [cursor - k, cursor), and a refill only moves the low end (where the overrun check happens).

import { le32 } from "./bytes.js";

export class LzfseError extends Error {
  constructor(m) { super(m); this.name = "LzfseError"; }
}

const MAGIC_END = 0x24787662, MAGIC_RAW = 0x2d787662, MAGIC_V1 = 0x31787662, MAGIC_V2 = 0x32787662, MAGIC_LZVN = 0x6e787662;
const L_SYMBOLS = 20, M_SYMBOLS = 20, D_SYMBOLS = 64, LIT_SYMBOLS = 256;
const L_STATES = 64, M_STATES = 64, D_STATES = 256, LIT_STATES = 1024;
const L_EXTRA = [...Array(16).fill(0), 2, 3, 5, 8];
const L_BASE = [...Array(16).keys(), 16, 20, 28, 60];
const M_EXTRA = [...Array(16).fill(0), 3, 5, 8, 11];
const M_BASE = [...Array(16).keys(), 16, 24, 56, 312];
const D_EXTRA = [...Array(16).keys()].flatMap((b) => [b, b, b, b]);
const D_BASE = [0, 1, 2, 3, 4, 6, 8, 10, 12, 16, 20, 24, 28, 36, 44, 52, 60, 76, 92, 108, 124, 156, 188, 220, 252, 316,
  380, 444, 508, 636, 764, 892, 1020, 1276, 1532, 1788, 2044, 2556, 3068, 3580, 4092, 5116, 6140, 7164, 8188,
  10236, 12284, 14332, 16380, 20476, 24572, 28668, 32764, 40956, 49148, 57340, 65532, 81916, 98300, 114684,
  131068, 163836, 196604, 229372];
const FREQ_NBITS = [2, 3, 2, 5, 2, 3, 2, 8, 2, 3, 2, 5, 2, 3, 2, 14, 2, 3, 2, 5, 2, 3, 2, 8, 2, 3, 2, 5, 2, 3, 2, 14];
const FREQ_VALUE = [0, 2, 1, 4, 0, 3, 1, -1, 0, 2, 1, 5, 0, 3, 1, -1, 0, 2, 1, 6, 0, 3, 1, -1, 0, 2, 1, 7, 0, 3, 1, -1];
const NFREQ = L_SYMBOLS + M_SYMBOLS + D_SYMBOLS + LIT_SYMBOLS;

const bitLength = (n) => (n === 0 ? 0 : 32 - Math.clz32(n));

function u64(data, p) {
  let v = 0n;
  for (let i = 7; i >= 0; i--) v = (v << 8n) | BigInt(data[p + i] ?? 0);
  return v;
}
const field = (v, offset, nbits) => Number((v >> BigInt(offset)) & ((1n << BigInt(nbits)) - 1n));

function v2Header(data, pos) {
  if (pos + 32 > data.length) throw new LzfseError("truncated block header");
  const nRaw = le32(data, pos + 4);
  const v0 = u64(data, pos + 8), v1 = u64(data, pos + 16), v2 = u64(data, pos + 24);
  const f = {
    nRaw, nLiterals: field(v0, 0, 20), nLiteralPayload: field(v0, 20, 20), nMatches: field(v0, 40, 20),
    literalBits: field(v0, 60, 3) - 7,
    literalState: [field(v1, 0, 10), field(v1, 10, 10), field(v1, 20, 10), field(v1, 30, 10)],
    nLmdPayload: field(v1, 40, 20), lmdBits: field(v1, 60, 3) - 7,
    lState: field(v2, 32, 10), mState: field(v2, 42, 10), dState: field(v2, 52, 10),
  };
  const headerSize = field(v2, 0, 32);
  const freqs = new Array(NFREQ).fill(0);
  let src = pos + 32;
  const end = pos + headerSize;
  if (end > data.length) throw new LzfseError("truncated block header");
  if (src !== end) {
    let accum = 0, nbits = 0;   // at most 32 bits: kept in a double, exact
    for (let i = 0; i < NFREQ; i++) {
      while (src < end && nbits + 8 <= 32) { accum += data[src] * 2 ** nbits; nbits += 8; src++; }
      const b = accum % 32;
      const n = FREQ_NBITS[b];
      let value;
      if (n === 8) value = 8 + (Math.floor(accum / 16) % 16);
      else if (n === 14) value = 24 + (Math.floor(accum / 16) % 1024);
      else value = FREQ_VALUE[b];
      if (n > nbits) throw new LzfseError("bad frequency table");
      freqs[i] = value;
      accum = Math.floor(accum / 2 ** n);
      nbits -= n;
    }
    if (nbits >= 8 || src !== end) throw new LzfseError("bad frequency table end");
  }
  return [f, freqs, headerSize];
}

function v1Header(data, pos) {
  const dv = new DataView(data.buffer, data.byteOffset, data.byteLength);
  const p = pos + 4;
  const f = {
    nRaw: dv.getUint32(p, true), nLiterals: dv.getUint32(p + 8, true), nMatches: dv.getUint32(p + 12, true),
    nLiteralPayload: dv.getUint32(p + 16, true), nLmdPayload: dv.getUint32(p + 20, true),
    literalBits: dv.getInt32(p + 24, true),
    literalState: [dv.getUint16(p + 28, true), dv.getUint16(p + 30, true), dv.getUint16(p + 32, true), dv.getUint16(p + 34, true)],
    lmdBits: dv.getInt32(p + 36, true), lState: dv.getUint16(p + 40, true), mState: dv.getUint16(p + 42, true),
    dState: dv.getUint16(p + 44, true),
  };
  const off = p + 46;
  const freqs = [];
  for (let i = 0; i < NFREQ; i++) freqs.push(dv.getUint16(off + 2 * i, true));
  return [f, freqs, off + 2 * NFREQ - pos];
}

// FSE decoder entries by state: literals [k, symbol, delta], values [total_bits, value_bits, delta, base]
function literalTable(nstates, freq) {
  const k_ = new Int32Array(nstates), sym_ = new Int32Array(nstates), delta_ = new Int32Array(nstates);
  let total = 0, t = 0;
  const nbl = bitLength(nstates);
  for (let sym = 0; sym < freq.length; sym++) {
    const fq = freq[sym];
    if (fq === 0) continue;
    total += fq;
    if (total > nstates) throw new LzfseError("bad literal frequencies");
    const k = nbl - bitLength(fq);
    const j0 = ((2 * nstates) >> k) - fq;
    for (let j = 0; j < fq; j++, t++) {
      if (j < j0) { k_[t] = k; sym_[t] = sym; delta_[t] = ((fq + j) << k) - nstates; }
      else { k_[t] = k - 1; sym_[t] = sym; delta_[t] = (j - j0) << (k - 1); }
    }
  }
  return { k: k_, sym: sym_, delta: delta_ };
}

function valueTable(nstates, freq, vbits, vbase) {
  const tb = new Int32Array(nstates), vb_ = new Int32Array(nstates), delta = new Int32Array(nstates), base = new Int32Array(nstates);
  let total = 0, t = 0;
  const nbl = bitLength(nstates);
  for (let sym = 0; sym < freq.length; sym++) {
    const fq = freq[sym];
    if (fq === 0) continue;
    total += fq;
    if (total > nstates) throw new LzfseError("bad value frequencies");
    const k = nbl - bitLength(fq);
    const j0 = ((2 * nstates) >> k) - fq;
    const vb = vbits[sym], bs = vbase[sym];
    for (let j = 0; j < fq; j++, t++) {
      if (j < j0) { tb[t] = k + vb; vb_[t] = vb; delta[t] = ((fq + j) << k) - nstates; base[t] = bs; }
      else { tb[t] = k - 1 + vb; vb_[t] = vb; delta[t] = (j - j0) << (k - 1); base[t] = bs; }
    }
  }
  return { tb, vb: vb_, delta, base };
}

// The backwards bit stream as a cursor (absolute bit index, bits numbered LSB first within bytes).
class BackStream {
  constructor(data, end, start, n) {
    this.data = data;
    this.start = start;
    let pos, nbits;
    if (n) {
      if (end < start + 8) throw new LzfseError("bit stream too short");
      pos = end - 8; nbits = n + 64;
    } else {
      if (end < start + 7) throw new LzfseError("bit stream too short");
      pos = end - 7; nbits = 56;
    }
    if (nbits < 56 || nbits >= 64) throw new LzfseError("bad bit stream start");
    this.cursor = pos * 8 + nbits;
    // the bits above the cursor, inside the first accumulator, must be zero
    const top = end * 8;
    for (let b = this.cursor; b < top; b++) {
      if ((data[b >> 3] >> (b & 7)) & 1) throw new LzfseError("bad bit stream start");
    }
  }
  flush() {
    const pos = Math.floor(this.cursor / 8) - 7;
    if (pos < this.start) throw new LzfseError("bit stream overrun");
  }
  pull(k) {
    if (k === 0) return 0;
    const b0 = this.cursor - k;
    if (b0 < 0) throw new LzfseError("bit stream overrun");
    const i0 = b0 >> 3, sh = b0 & 7, d = this.data;
    const v = (d[i0] | (d[i0 + 1] << 8) | (d[i0 + 2] << 16) | ((d[i0 + 3] ?? 0) << 24)) >>> 0;
    this.cursor = b0;
    return (v >>> sh) & ((1 << k) - 1);
  }
}

class Out {
  constructor() { this.buf = new Uint8Array(1 << 16); this.n = 0; }
  room(k) {
    if (this.n + k <= this.buf.length) return;
    let m = this.buf.length * 2;
    while (m < this.n + k) m *= 2;
    const nb = new Uint8Array(m);
    nb.set(this.buf.subarray(0, this.n));
    this.buf = nb;
  }
}

function lzfseBlock(data, pos, f, freqs, headerSize, out) {
  const lf = freqs.slice(0, L_SYMBOLS);
  const mf = freqs.slice(L_SYMBOLS, L_SYMBOLS + M_SYMBOLS);
  const df = freqs.slice(L_SYMBOLS + M_SYMBOLS, L_SYMBOLS + M_SYMBOLS + D_SYMBOLS);
  const litf = freqs.slice(L_SYMBOLS + M_SYMBOLS + D_SYMBOLS);
  const litT = literalTable(LIT_STATES, litf);
  const lT = valueTable(L_STATES, lf, L_EXTRA, L_BASE);
  const mT = valueTable(M_STATES, mf, M_EXTRA, M_BASE);
  const dT = valueTable(D_STATES, df, D_EXTRA, D_BASE);

  const payload = pos + headerSize;
  const litEnd = payload + f.nLiteralPayload;
  const lmdEnd = litEnd + f.nLmdPayload;
  if (lmdEnd > data.length) throw new LzfseError("truncated block payload");

  const nLit = f.nLiterals;
  const literals = new Uint8Array(nLit + 4);
  let s = new BackStream(data, litEnd, 0, f.literalBits);
  let [s0, s1, s2, s3] = f.literalState;
  const lk = litT.k, lsym = litT.sym, ldelta = litT.delta;
  for (let i = 0; i < nLit; i += 4) {
    s.flush();
    literals[i] = lsym[s0]; s0 = ldelta[s0] + s.pull(lk[s0]);
    literals[i + 1] = lsym[s1]; s1 = ldelta[s1] + s.pull(lk[s1]);
    literals[i + 2] = lsym[s2]; s2 = ldelta[s2] + s.pull(lk[s2]);
    literals[i + 3] = lsym[s3]; s3 = ldelta[s3] + s.pull(lk[s3]);
  }

  s = new BackStream(data, lmdEnd, 0, f.lmdBits);
  let ls = f.lState, ms = f.mState, ds = f.dState;
  let lit = 0, dPrev = -1;
  const start = out.n;
  const target = start + f.nRaw;
  for (let i = 0; i < f.nMatches; i++) {
    s.flush();
    let x = s.pull(lT.tb[ls]);
    const L = lT.base[ls] + (x & ((1 << lT.vb[ls]) - 1));
    ls = lT.delta[ls] + (x >>> lT.vb[ls]);
    x = s.pull(mT.tb[ms]);
    const M = mT.base[ms] + (x & ((1 << mT.vb[ms]) - 1));
    ms = mT.delta[ms] + (x >>> mT.vb[ms]);
    x = s.pull(dT.tb[ds]);
    let D = dT.base[ds] + (x & ((1 << dT.vb[ds]) - 1));
    ds = dT.delta[ds] + (x >>> dT.vb[ds]);
    if (D) dPrev = D; else D = dPrev;
    if (L) {
      if (lit + L > nLit) throw new LzfseError("literal overrun");
      out.room(L);
      out.buf.set(literals.subarray(lit, lit + L), out.n);
      out.n += L;
      lit += L;
    }
    if (M) {
      if (D <= 0 || D > out.n) throw new LzfseError("bad match distance");
      out.room(M);
      const b = out.buf;
      let src = out.n - D, dst = out.n;
      if (D >= M) b.copyWithin(dst, src, src + M);
      else for (let k = 0; k < M; k++) b[dst++] = b[src++];
      out.n += M;
    }
  }
  if (out.n !== target) throw new LzfseError(`block size mismatch (${out.n - start} of ${f.nRaw} bytes)`);
}

export function decompress(data) {
  const out = new Out();
  let pos = 0;
  for (;;) {
    if (pos + 4 > data.length) throw new LzfseError("stream ends without an end-of-stream block");
    const magic = le32(data, pos);
    if (magic === MAGIC_END) return out.buf.slice(0, out.n);
    if (magic === MAGIC_RAW) {
      const n = le32(data, pos + 4);
      const chunk = data.subarray(pos + 8, pos + 8 + n);
      out.room(chunk.length);
      out.buf.set(chunk, out.n);
      out.n += chunk.length;
      pos += 8 + n;
    } else if (magic === MAGIC_V1 || magic === MAGIC_V2) {
      const [f, freqs, hs] = magic === MAGIC_V2 ? v2Header(data, pos) : v1Header(data, pos);
      lzfseBlock(data, pos, f, freqs, hs, out);
      pos += hs + f.nLiteralPayload + f.nLmdPayload;
    } else if (magic === MAGIC_LZVN) {
      throw new LzfseError("LZVN blocks are not supported (the encoder uses them for inputs under 4 KiB only)");
    } else {
      throw new LzfseError(`unknown block magic 0x${magic.toString(16).padStart(8, "0")} at ${pos}`);
    }
  }
}
