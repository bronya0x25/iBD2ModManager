// Shared fixtures for the tests (node --test web/test/, or bun test web/test/): zip files written the way Python's
// zipfile writes them (data descriptors on request), plain PNGs, minimal arm64 Mach-O files (thin, fat, encrypted,
// dylib), the game IPA's fixture entries of the former tools/test_bd2ipa.py, and access to the outputs.
//
// Environment:
//   BD2IPA_TEST_EXE=/path/to/BrownDustII    a decrypted game executable as the fixtures' main executable (default:
//                                           a generated one, or the one inside BD2IPA_TEST_IPA)
//   BD2IPA_TEST_IPA=/path/to/game.ipa       a decrypted game IPA: the real-IPA tests, codesign on the game's executable
//   BD2IPA_TEST_CAR=/path/to/Assets.car     the game's asset catalog (default: the one inside BD2IPA_TEST_IPA)
//   BD2IPA_TEST_VERBOSE=1                   print what the tests use and the timings
// Everything is written to a temporary folder ($TMPDIR) that is removed afterwards.

import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import zlib from "node:zlib";
import { spawnSync } from "node:child_process";
import { fileURLToPath } from "node:url";
import { describe, test } from "node:test";
import assert from "node:assert/strict";
import { crc32, utf8 } from "../lib/bytes.js";
import { dumps } from "../lib/plist.js";
import { openZip, readEntry, readCentral } from "../lib/zip.js";
import { machoInfo, slices } from "../lib/macho.js";
import { LOAD_PATH } from "../lib/bd2ipa.js";
import { FileSource } from "../bd2ipa.mjs";

export const WEB = path.dirname(path.dirname(fileURLToPath(import.meta.url)));
export const CLI = path.join(WEB, "bd2ipa.mjs");
export const APP = "Payload/BrownDustII.app/";
export const EXE_NAME = APP + "BrownDustII";

export function tmpdir(prefix = "bd2ipa-test-") {
  return fs.mkdtempSync(path.join(os.tmpdir(), prefix));
}

// --------------------------------------------------------------------------------------------- the runner ---
// A test or group that runs unless `reason` says why it cannot. (Bun 1.3 ignores node:test's {skip} option, so a
// skipped one is declared with test.skip / describe.skip, the reason in its name.)
export function testUnless(reason, name, fn) {
  return reason ? test.skip(`${name} (skipped: ${reason})`, fn) : test(name, fn);
}

export function describeUnless(reason, name, fn) {
  return reason ? describe.skip(`${name} (skipped: ${reason})`, fn) : describe(name, fn);
}

export const VERBOSE = process.env.BD2IPA_TEST_VERBOSE === "1";
export function note(...a) {
  if (VERBOSE) process.stderr.write(a.join(" ") + "\n");
}

// Two byte strings are equal (the first difference in the message when not: assert.deepEqual on 100 MB is slow)
export function sameBytes(a, b, what = "bytes") {
  const x = Buffer.from(a.buffer, a.byteOffset, a.byteLength), y = Buffer.from(b.buffer, b.byteOffset, b.byteLength);
  if (x.equals(y)) return;
  let i = 0;
  while (i < Math.min(x.length, y.length) && x[i] === y[i]) i++;
  assert.fail(`${what} differ (sizes ${x.length} / ${y.length}, first difference at 0x${i.toString(16)})`);
}

// ------------------------------------------------------------------------------------------------- tools ---
export function which(tool) {
  for (const dir of (process.env.PATH || "").split(path.delimiter)) {
    const p = path.join(dir, tool);
    try { fs.accessSync(p, fs.constants.X_OK); return p; } catch (e) { /* next */ }
  }
  return null;
}

export function run(cmd, args, opts = {}) {
  const r = spawnSync(cmd, args, { encoding: opts.binary ? undefined : "utf8", maxBuffer: 1 << 30, ...opts });
  if (r.error) throw r.error;
  return r;
}

// The CLI with the runtime the tests run on (node or bun)
export function cli(args, opts = {}) {
  return run(process.execPath, [CLI, ...args], opts);
}

// --------------------------------------------------------------------------------------------- zip files ---
const DATE_TIME = [2025, 5, 6, 7, 8, 10];

function dosTime([y, mo, d, h, mi, s]) {
  return [(h << 11) | (mi << 5) | (s >> 1), ((y - 1980) << 9) | (mo << 5) | d];
}

/**
 * A zip as zipfile.ZipFile(...).writestr(ZipInfo(name, date_time=(2025, 5, 6, 7, 8, 10)), data) writes it, with
 * external_attr = mode << 16 (| 0x10 for folders) and create_system 3. entries: [name, data, mode, "stored"|"deflate",
 * {rawName}?] (rawName: the name's bytes as written, without the UTF-8 flag). dataDescriptors: what an unseekable
 * output gives (flag bit 3, sizes after the data).
 */
export function writeZip(file, entries, { dataDescriptors = false } = {}) {
  const chunks = [], central = [];
  let pos = 0;
  const push = (b) => { chunks.push(b); pos += b.length; };
  for (const [name, data0, mode, method, extra = {}] of entries) {
    const data = typeof data0 === "string" ? utf8.encode(data0) : data0;
    const ascii = /^[\x00-\x7f]*$/.test(name);
    const nameB = extra.rawName || utf8.encode(name);
    let flags = extra.rawName || ascii ? 0 : 0x800;
    if (dataDescriptors) flags |= 0x08;
    const comp = method === "deflate" ? new Uint8Array(zlib.deflateRawSync(data, { level: 6 })) : data;
    const crc = crc32(data);
    const [t, d] = dosTime(DATE_TIME);
    const lh = Buffer.alloc(30);
    lh.writeUInt32LE(0x04034b50, 0); lh.writeUInt16LE(20, 4); lh.writeUInt16LE(flags, 6);
    lh.writeUInt16LE(method === "deflate" ? 8 : 0, 8); lh.writeUInt16LE(t, 10); lh.writeUInt16LE(d, 12);
    if (!dataDescriptors) { lh.writeUInt32LE(crc, 14); lh.writeUInt32LE(comp.length, 18); lh.writeUInt32LE(data.length, 22); }
    lh.writeUInt16LE(nameB.length, 26); lh.writeUInt16LE(0, 28);
    const off = pos;
    push(lh); push(nameB); push(comp);
    if (dataDescriptors) {
      const dd = Buffer.alloc(16);
      dd.writeUInt32LE(0x08074b50, 0); dd.writeUInt32LE(crc, 4); dd.writeUInt32LE(comp.length, 8); dd.writeUInt32LE(data.length, 12);
      push(dd);
    }
    const cd = Buffer.alloc(46);
    cd.writeUInt32LE(0x02014b50, 0); cd.writeUInt16LE((3 << 8) | 20, 4); cd.writeUInt16LE(20, 6); cd.writeUInt16LE(flags, 8);
    cd.writeUInt16LE(method === "deflate" ? 8 : 0, 10); cd.writeUInt16LE(t, 12); cd.writeUInt16LE(d, 14);
    cd.writeUInt32LE(crc, 16); cd.writeUInt32LE(comp.length, 20); cd.writeUInt32LE(data.length, 24);
    cd.writeUInt16LE(nameB.length, 28);
    cd.writeUInt32LE((((mode & 0xffff) << 16) | (name.endsWith("/") ? 0x10 : 0)) >>> 0, 38);
    cd.writeUInt32LE(off, 42);
    central.push(Buffer.concat([cd, nameB]));
  }
  const cdStart = pos;
  for (const c of central) push(c);
  const eocd = Buffer.alloc(22);
  eocd.writeUInt32LE(0x06054b50, 0); eocd.writeUInt16LE(central.length, 8); eocd.writeUInt16LE(central.length, 10);
  eocd.writeUInt32LE(pos - cdStart, 12); eocd.writeUInt32LE(cdStart, 16);
  push(eocd);
  fs.writeFileSync(file, Buffer.concat(chunks));
  return file;
}

// An archive opened for checks (lazily: a 300 MB IPA is fine): names, entries' info, contents (CRC-checked), each
// entry's raw bytes (local header to the next entry), raw central records. close() when done.
export async function openArchive(file) {
  const src = await FileSource.open(file);
  const zip = await openZip(src);
  const rawCd = await readCentral(src, zip.startDir, zip.infos.length, src.size - zip.startDir);
  const spans = spansOf(zip);
  return {
    zip, names: zip.names, infos: zip.infos, rawCd, info: (n) => zip.nameToInfo.get(n),
    read: (n) => readEntry(src, zip, n),
    raw: (i) => src.read(spans[i][0], spans[i][1] - spans[i][0]),
    close: () => src.close(),
  };
}

export async function withArchive(file, fn) {
  const a = await openArchive(file);
  try { return await fn(a); } finally { await a.close(); }
}

// Every entry read and CRC-checked (zipfile's testzip): {name: contents}
export async function readAll(file) {
  return withArchive(file, async (a) => {
    const out = new Map();
    for (const n of a.names) out.set(n, await a.read(n));
    return out;
  });
}

// Each entry's bytes in the file: its local header to the next entry (or the central directory)
function spansOf(zip) {
  const starts = [...new Set(zip.infos.map((zi) => zi.headerOffset))].sort((a, b) => a - b);
  const next = new Map(starts.map((s, i) => [s, i + 1 < starts.length ? starts[i + 1] : zip.startDir]));
  return zip.infos.map((zi) => [zi.headerOffset, next.get(zi.headerOffset)]);
}

// A central record without its offset (the 32-bit field and a zip64 offset in the extra field)
export function cdWithoutOffset(rec) {
  const b = Buffer.from(rec);
  const n = b.readUInt16LE(28), m = b.readUInt16LE(30);
  const csize = b.readUInt32LE(20), usize = b.readUInt32LE(24), off = b.readUInt32LE(42);
  const extra = Buffer.from(b.subarray(46 + n, 46 + n + m));
  for (let i = 0; i + 4 <= extra.length;) {
    const tag = extra.readUInt16LE(i), ln = extra.readUInt16LE(i + 2);
    if (tag === 1 && off === 0xffffffff) {
      const k = 8 * ((usize === 0xffffffff) + (csize === 0xffffffff));
      extra.fill(0, i + 4 + k, i + 4 + k + 8);
    }
    i += 4 + ln;
  }
  b.writeUInt32LE(0, 42);
  return Buffer.concat([b.subarray(0, 46 + n), extra, b.subarray(46 + n + m)]).toString("hex");
}

// ----------------------------------------------------------------------------------------------- images ---
// A plain square RGB PNG (stands in for a game icon)
export function makePng(side, rgb = [40, 120, 200]) {
  const row = Buffer.concat([Buffer.from([0]), Buffer.from(Array(side).fill(rgb).flat())]);
  const raw = Buffer.concat(Array(side).fill(row));
  const chunk = (t, d) => {
    const head = Buffer.alloc(8); head.writeUInt32BE(d.length, 0); head.write(t, 4, "latin1");
    const crc = Buffer.alloc(4); crc.writeUInt32BE(crc32(Buffer.concat([Buffer.from(t, "latin1"), d])), 0);
    return Buffer.concat([head, d, crc]);
  };
  const ihdr = Buffer.alloc(13); ihdr.writeUInt32BE(side, 0); ihdr.writeUInt32BE(side, 4); ihdr[8] = 8; ihdr[9] = 2;
  return new Uint8Array(Buffer.concat([Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]), chunk("IHDR", ihdr),
    chunk("IDAT", zlib.deflateSync(raw)), chunk("IEND", Buffer.alloc(0))]));
}

export function pngSize(data) {
  const b = Buffer.from(data);
  if (b.subarray(0, 8).toString("hex") !== "89504e470d0a1a0a") throw new Error("not a PNG");
  return [b.readUInt32BE(16), b.readUInt32BE(20)];
}

// ---------------------------------------------------------------------------------------------- Mach-O ---
/**
 * A minimal arm64 Mach-O (former test_machosign.build_macho): __TEXT with a __text section, __LINKEDIT, LC_UUID,
 * LC_BUILD_VERSION, and with `encryption` an LC_ENCRYPTION_INFO_64 (cryptid as given, 0 = decrypted). Plenty of room
 * after the load commands, as a game executable has.
 */
export function buildMacho({ platform = 2, minos = 0x000f0000, filetype = 2, uuid = Buffer.alloc(16, 0x11), cpusubtype = 0,
  textPages = 2, encryption = null } = {}) {
  const seg = (name, vmaddr, vmsize, fileoff, filesize, sects = []) => {
    const body = Buffer.alloc(64);
    body.write(name, 0, "latin1");
    body.writeBigUInt64LE(BigInt(vmaddr), 16); body.writeBigUInt64LE(BigInt(vmsize), 24);
    body.writeBigUInt64LE(BigInt(fileoff), 32); body.writeBigUInt64LE(BigInt(filesize), 40);
    body.writeInt32LE(5, 48); body.writeInt32LE(5, 52); body.writeUInt32LE(sects.length, 56);
    const head = Buffer.alloc(8); head.writeUInt32LE(0x19, 0); head.writeUInt32LE(8 + 64 + 80 * sects.length, 4);
    return Buffer.concat([head, body, ...sects]);
  };
  const textSize = 0x4000 * textPages;
  const sect = Buffer.alloc(80);
  sect.write("__text", 0, "latin1"); sect.write("__TEXT", 16, "latin1");
  sect.writeBigUInt64LE(0x100001000n, 32); sect.writeBigUInt64LE(0x100n, 40); sect.writeUInt32LE(0x1000, 48);
  sect.writeUInt32LE(2, 52); sect.writeUInt32LE(0x80000400, 64);
  const uuidCmd = Buffer.alloc(24); uuidCmd.writeUInt32LE(0x1b, 0); uuidCmd.writeUInt32LE(24, 4); Buffer.from(uuid).copy(uuidCmd, 8);
  const build = Buffer.alloc(24); build.writeUInt32LE(0x32, 0); build.writeUInt32LE(24, 4);
  build.writeUInt32LE(platform, 8); build.writeUInt32LE(minos, 12); build.writeUInt32LE(minos, 16);
  const cmds = [seg("__TEXT", 0x100000000, textSize, 0, textSize, [sect]), seg("__LINKEDIT", 0x100000000 + textSize, 0x4000, textSize, 0x48),
    uuidCmd, build];
  if (encryption !== null) {
    const enc = Buffer.alloc(24); enc.writeUInt32LE(0x2c, 0); enc.writeUInt32LE(24, 4);
    enc.writeUInt32LE(0x4000, 8); enc.writeUInt32LE(0x4000, 12); enc.writeUInt32LE(encryption, 16);
    cmds.push(enc);
  }
  const lc = Buffer.concat(cmds);
  const out = Buffer.alloc(textSize + 0x48);
  out.writeUInt32LE(0xfeedfacf, 0); out.writeUInt32LE(0x0100000c, 4); out.writeUInt32LE(cpusubtype >>> 0, 8);
  out.writeUInt32LE(filetype, 12); out.writeUInt32LE(cmds.length, 16); out.writeUInt32LE(lc.length, 20);
  out.writeUInt32LE(0x200085, 24);
  lc.copy(out, 32);
  for (let i = 0x1000; i < 0x1100; i++) out[i] = i & 0xff;               // "code"
  out.fill(0x5a, textSize);                                               // "linkedit"
  return new Uint8Array(out);
}

export function buildFat(images, align = 14) {
  const parts = [Buffer.alloc(8 + 20 * images.length)];
  const head = parts[0];
  head.writeUInt32BE(0xcafebabe, 0); head.writeUInt32BE(images.length, 4);
  let len = head.length;
  images.forEach((img, i) => {
    const off = Math.ceil(len / 2 ** align) * 2 ** align;
    parts.push(Buffer.alloc(off - len), Buffer.from(img));
    const b = Buffer.from(img);
    head.writeUInt32BE(b.readUInt32LE(4), 8 + 20 * i); head.writeUInt32BE(b.readUInt32LE(8), 12 + 20 * i);
    head.writeUInt32BE(off, 16 + 20 * i); head.writeUInt32BE(img.length, 20 + 20 * i); head.writeUInt32BE(align, 24 + 20 * i);
    len = off + img.length;
  });
  return new Uint8Array(Buffer.concat(parts));
}

// How many times each slice of an executable loads the loader
export function loaderCounts(exe) {
  return slices(exe).map(([o, n]) => machoInfo(exe.subarray(o, o + n)).dylibs.filter((d) => d === LOAD_PATH).length);
}

// A thin image with the loader's LC_LOAD_DYLIB appended to its load commands, written out here from the Mach-O layout
// (not with lib/macho.js): cmdsize rounded to 8, the name at offset 24, timestamp 2, versions 0, as insert_dylib does
export function withLoader(img) {
  const b = Buffer.from(img);
  const ncmds = b.readUInt32LE(16), sizeofcmds = b.readUInt32LE(20);
  const name = Buffer.from(LOAD_PATH + "\0");
  const size = (24 + name.length + 7) & ~7;
  const lc = Buffer.alloc(size);
  lc.writeUInt32LE(0xc, 0); lc.writeUInt32LE(size, 4); lc.writeUInt32LE(24, 8); lc.writeUInt32LE(2, 12);
  name.copy(lc, 24);
  assert.ok(b.subarray(32 + sizeofcmds, 32 + sizeofcmds + size).every((x) => x === 0), "room after the load commands");
  lc.copy(b, 32 + sizeofcmds);
  b.writeUInt32LE(ncmds + 1, 16); b.writeUInt32LE(sizeofcmds + size, 20);
  return new Uint8Array(b);
}

// The load commands of a thin image: [[offset, cmd, size]]
export function loadCommands(img) {
  const b = Buffer.from(img.buffer, img.byteOffset, img.byteLength);
  const out = [];
  for (let i = 0, off = 32; i < b.readUInt32LE(16); i++) { const size = b.readUInt32LE(off + 4); out.push([off, b.readUInt32LE(off), size]); off += size; }
  return out;
}

// --------------------------------------------------------------------------------------- the game fixtures ---
export const ICON_PLIST = () => new Map([
  ["CFBundleIcons", new Map([["CFBundlePrimaryIcon", new Map([["CFBundleIconFiles", ["AppIcon60x60"]], ["CFBundleIconName", "AppIcon"]])]])],
  ["CFBundleIcons~ipad", new Map([["CFBundlePrimaryIcon", new Map([["CFBundleIconFiles", ["AppIcon60x60", "AppIcon76x76"]], ["CFBundleIconName", "AppIcon"]])]])],
]);

export function gamePlist({ binary = true, extra = [] } = {}) {
  const pl = new Map([["CFBundleExecutable", "BrownDustII"], ["CFBundleIdentifier", "com.neowizgames.game.browndust2ios"],
    ["CFBundleShortVersionString", "1.0.0"], ["CFBundleName", "BrownDust II"], ["MinimumOSVersion", "14.0"]]);
  for (const [k, v] of ICON_PLIST()) pl.set(k, v);
  for (const [k, v] of extra) pl.set(k, v);
  return dumps(pl, { binary, sortKeys: false });
}

const random = (n) => new Uint8Array(Buffer.from(Array.from({ length: n }, () => (Math.random() * 256) | 0)));

// The entries of a decrypted game IPA (former Bd2IpaTest.entries), in archive order
export function gameEntries(exe, { plist = gamePlist(), icon = true } = {}) {
  return [
    ["Payload/", new Uint8Array(0), 0o40755, "stored"],
    [APP, new Uint8Array(0), 0o40755, "stored"],
    [APP + "Info.plist", plist, 0o100644, "deflate"],
    [EXE_NAME, exe, 0o100755, "deflate"],
    ...(icon ? [[APP + "AppIcon60x60@2x.png", makePng(120), 0o100644, "deflate"]] : []),
    [APP + "_CodeSignature/", new Uint8Array(0), 0o40755, "stored"],
    [APP + "_CodeSignature/CodeResources", "<plist>old seal</plist>".repeat(50), 0o100644, "deflate"],
    [APP + "embedded.mobileprovision", "\x30\x82provision".repeat(40), 0o100644, "deflate"],
    [APP + "SC_Info/", new Uint8Array(0), 0o40755, "stored"],
    [APP + "SC_Info/BrownDustII.sinf", random(1024), 0o100644, "deflate"],
    [APP + "Frameworks/", new Uint8Array(0), 0o40755, "stored"],
    [APP + "Frameworks/UnityFramework.framework/UnityFramework", Buffer.concat([Buffer.from([0xcf, 0xfa, 0xed, 0xfe]), Buffer.from("unity".repeat(20000))]), 0o100755, "deflate"],
    [APP + "Frameworks/UnityFramework.framework/_CodeSignature/CodeResources", "framework seal".repeat(30), 0o100644, "deflate"],
    [APP + "Data/data.unity3d", random(300000), 0o100644, "stored"],
    [APP + "Data/Raw/ünïcødé ✓.txt", "non-ascii name".repeat(10), 0o100644, "deflate"],
    ["iTunesMetadata.plist", gamePlist({ binary: false }), 0o100644, "deflate"],
  ];
}

// The fixtures' main executable: BD2IPA_TEST_EXE, else the one in BD2IPA_TEST_IPA, else a generated one
export async function gameExecutable() {
  if (process.env.BD2IPA_TEST_EXE) return { exe: new Uint8Array(fs.readFileSync(process.env.BD2IPA_TEST_EXE)), real: true };
  if (process.env.BD2IPA_TEST_IPA) {
    const a = await openArchiveEntries(process.env.BD2IPA_TEST_IPA, (n) => /^Payload\/[^/]+\.app\/BrownDustII$/.test(n));
    const [exe] = a.values();
    if (exe) return { exe, real: true };
  }
  return { exe: buildMacho({ encryption: 0, textPages: 4 }), real: false };
}

// Only some entries of a (big) archive, read without loading the rest
export async function openArchiveEntries(file, want) {
  const src = await FileSource.open(file);
  try {
    const zip = await openZip(src);
    const out = new Map();
    for (const n of zip.names) if (want(n)) out.set(n, await readEntry(src, zip, n));
    return out;
  } finally {
    await src.close();
  }
}

// The loader to embed: the checkout's iOS build when there is one, else a generated iOS dylib
export function testDylib() {
  const built = path.join(WEB, "..", "out", "ios", "libbd2modloader.dylib");
  if (fs.existsSync(built)) return { path: built, data: new Uint8Array(fs.readFileSync(built)), real: true };
  return { path: null, data: buildMacho({ filetype: 6, encryption: null }), real: false };
}
