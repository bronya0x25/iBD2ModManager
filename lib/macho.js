// Mach-O: the loader's load command (insertDylib, what tools/insert_dylib.py's patch_bytes does, with its checks and
// messages) and the checks of the executable and the dylib (slices, machoInfo, patchExecutable, checkDylib).

import { be32, decodeUtf8, le32, lei32, le64, pyHex, put32, utf8 } from "./bytes.js";
import { IpaError } from "./errors.js";

export const LC_LOAD_DYLIB = 0xc, LC_SEGMENT_64 = 0x19;
export const FAT_MAGIC = 0xcafebabe, FAT_MAGIC_64 = 0xcafebabf;
export const MH_MAGIC_64 = 0xfeedfacf, MH_DYLIB = 6;
export const CPU_TYPE_ARM64 = 0x0100000c;
export const LC_ENCRYPTION_INFO = 0x21, LC_ENCRYPTION_INFO_64 = 0x2c;
export const LC_BUILD_VERSION = 0x32, LC_VERSION_MIN_IPHONEOS = 0x25;
export const PLATFORM_IOS = 2, PLATFORM_MACCATALYST = 6;
export const PLATFORM_NAMES = { 1: "macOS", 2: "iOS", 3: "tvOS", 4: "watchOS", 6: "Mac Catalyst", 7: "iOS simulator" };
const FAT_MAGICS = [0xcafebabe, 0xbebafeca, 0xcafebabf, 0xbfbafeca];

export class PatchError extends Error {
  constructor(m) { super(m); this.name = "PatchError"; }
}

class StructError extends Error {}

// struct.error stand-in: out-of-range reads raise it, as struct.unpack_from does
function guard(fn) {
  try { return fn(); } catch (e) {
    if (e instanceof RangeError) throw new StructError("unpack_from requires a buffer of more bytes");
    throw e;
  }
}

export function platformName(p) {
  if (p === null || p === undefined) return "None";
  return PLATFORM_NAMES[p] ?? String(p);
}

// ------------------------------------------------------------------------------------------- insert_dylib ---
export function parseLoadCommands(data) {
  if (data.length < 32) throw new PatchError("file too small to be a Mach-O");
  const magic = le32(data, 0);
  const ncmds = le32(data, 16), sizeofcmds = le32(data, 20);
  if (FAT_MAGICS.includes(magic)) throw new PatchError("fat binary unsupported, thin it first (lipo -thin arm64)");
  if (magic !== MH_MAGIC_64) throw new PatchError(`not a 64-bit little-endian Mach-O (magic ${pyHex(magic)})`);
  const end = 32 + sizeofcmds;
  if (end > data.length) throw new PatchError("sizeofcmds exceeds file size");
  let off = 32, minSectOff = null;
  const cmds = [];
  for (let i = 0; i < ncmds; i++) {
    if (off + 8 > end) throw new PatchError("load command runs past sizeofcmds");
    const cmd = le32(data, off), size = le32(data, off + 4);
    if (size < 8 || off + size > end) throw new PatchError(`bad load command size at ${pyHex(off)}`);
    cmds.push([off, cmd, size]);
    if (cmd === LC_SEGMENT_64) {
      const nsects = le32(data, off + 64);
      for (let k = 0; k < nsects; k++) {
        const so = off + 72 + k * 80;
        const sectOff = le32(data, so + 48);
        const sectSize = le64(data, so + 40);
        if (sectSize && sectOff && (minSectOff === null || sectOff < minSectOff)) minSectOff = sectOff;
      }
    }
    off += size;
  }
  if (minSectOff === null) throw new PatchError("no file-backed section found, so the header slack is unknown");
  return { ncmds, sizeofcmds, cmds, end, minSectOff };
}

function findDylib(data, cmds, dylib) {
  for (const [o, cmd, size] of cmds) {
    if (cmd === LC_LOAD_DYLIB) {
      const nameOff = le32(data, o + 8);
      const raw = data.subarray(o + nameOff, o + size);
      const z = raw.indexOf(0);
      if (decodeUtf8(z >= 0 ? raw.subarray(0, z) : raw) === dylib) return [o, size];
    }
  }
  return null;
}

// insertDylib(data, dylib): [new bytes, "inserted" | "already present"]
export function insertDylib(data, dylib) {
  data = data.slice();
  const { ncmds, sizeofcmds, cmds, end, minSectOff } = guard(() => parseLoadCommands(data));
  if (guard(() => findDylib(data, cmds, dylib))) return [data, "already present"];
  const nameB = utf8.encode(dylib + "\0");
  const cmdsize = (24 + nameB.length + 7) & ~7;
  if (end + cmdsize > minSectOff) throw new PatchError(`no header slack: need ${cmdsize} bytes, have ${minSectOff - end}`);
  for (let i = end; i < end + cmdsize; i++) {
    if (data[i]) throw new PatchError("header slack is not zero-filled, refusing to overwrite");
  }
  const lc = new Uint8Array(cmdsize);
  put32(lc, 0, LC_LOAD_DYLIB); put32(lc, 4, cmdsize); put32(lc, 8, 24); put32(lc, 12, 2); put32(lc, 16, 0); put32(lc, 20, 0);
  lc.set(nameB, 24);
  data.set(lc, end);
  put32(data, 16, ncmds + 1);
  put32(data, 20, sizeofcmds + cmdsize);
  return [data, "inserted"];
}

// ------------------------------------------------------------------------------------------ bd2ipa helpers ---
export function slices(data) {
  if (data.length < 8) throw new IpaError("executable is too small to be a Mach-O", "bad-macho");
  const magic = be32(data, 0);
  if (magic !== FAT_MAGIC && magic !== FAT_MAGIC_64) return [[0, data.length]];
  const n = be32(data, 4);
  const entry = magic === FAT_MAGIC ? 20 : 32;
  if (8 + n * entry > data.length) throw new IpaError("fat header runs past end of file", "bad-macho");
  const out = [];
  for (let i = 0; i < n; i++) {
    let off, size;
    if (magic === FAT_MAGIC) { off = be32(data, 8 + i * 20 + 8); size = be32(data, 8 + i * 20 + 12); }
    else {
      const b = 8 + i * 32;
      off = be32(data, b + 8) * 0x100000000 + be32(data, b + 12);
      size = be32(data, b + 16) * 0x100000000 + be32(data, b + 20);
    }
    if (off + size > data.length) throw new IpaError(`fat slice ${i} runs past end of file`, "bad-macho");
    out.push([off, size]);
  }
  return out;
}

// dict(cputype, filetype, platform, cryptid, dylibs) for one thin 64-bit image
export function machoInfo(image) {
  if (image.length < 32 || le32(image, 0) !== MH_MAGIC_64) {
    throw new IpaError("not a 64-bit Mach-O image (32-bit slices are not supported)", "bad-macho");
  }
  try {
    const cputype = lei32(image, 4), filetype = le32(image, 12);
    const { cmds } = parseLoadCommands(image);
    const info = { cputype: cputype >>> 0, filetype, platform: null, cryptid: 0, dylibs: [] };
    for (const [off, cmd, size] of cmds) {
      if (cmd === LC_ENCRYPTION_INFO || cmd === LC_ENCRYPTION_INFO_64) info.cryptid = le32(image, off + 16);
      else if (cmd === LC_BUILD_VERSION) info.platform = le32(image, off + 8);
      else if (cmd === LC_VERSION_MIN_IPHONEOS && info.platform === null) info.platform = PLATFORM_IOS;
      else if (cmd === LC_LOAD_DYLIB) {
        const nameOff = le32(image, off + 8);
        const raw = image.subarray(off + nameOff, off + size);
        const z = raw.indexOf(0);
        info.dylibs.push(decodeUtf8(z >= 0 ? raw.subarray(0, z) : raw));
      }
    }
    return info;
  } catch (e) {
    if (e instanceof PatchError) throw new IpaError(`bad Mach-O image: ${e.message}`, "bad-macho");
    if (e instanceof RangeError || e instanceof StructError) throw new IpaError(`truncated Mach-O image: ${e.message}`, "bad-macho");
    throw e;
  }
}

// Insert the load command into every slice: [new bytes, [status per slice], [info per slice]]
export function patchExecutable(data, loadPath) {
  data = data.slice();
  const statuses = [], infos = [];
  for (const [off, size] of slices(data)) {
    const image = data.slice(off, off + size);
    const info = machoInfo(image);
    if (info.cputype !== CPU_TYPE_ARM64) throw new IpaError(`slice at ${pyHex(off)} is not arm64 (cputype ${pyHex(info.cputype)})`, "not-arm64");
    if (info.cryptid) {
      throw new IpaError(`executable is FairPlay-encrypted (cryptid=${info.cryptid}). Decrypt the IPA first ` +
        "(e.g. with a decrypting dumper on a jailbroken/TrollStore device)", "encrypted");
    }
    let res;
    try {
      res = insertDylib(image, loadPath);
    } catch (e) {
      if (e instanceof PatchError) throw new IpaError(`cannot add load command: ${e.message}`, "no-room");
      if (e instanceof StructError) throw new IpaError(`truncated Mach-O image: ${e.message}`, "bad-macho");
      throw e;
    }
    const [img, status] = res;
    if (img.length !== size) throw new Error("internal: slice size changed");
    data.set(img, off);
    statuses.push(status);
    infos.push(info);
  }
  return [data, statuses, infos];
}

export function checkDylib(data, allowPlatformMismatch = false) {
  const sl = slices(data);
  if (sl.length !== 1 || sl[0][0] !== 0 || sl[0][1] !== data.length) {
    throw new IpaError("the dylib must be a thin arm64 Mach-O (the release's libbd2modloader-ios.dylib, or ./build.sh ios)", "dylib-not-thin");
  }
  const info = machoInfo(data);
  if (info.filetype !== MH_DYLIB || info.cputype !== CPU_TYPE_ARM64) throw new IpaError("the dylib is not an arm64 MH_DYLIB", "dylib-not-dylib");
  if (info.platform !== PLATFORM_IOS && !allowPlatformMismatch) {
    throw new IpaError(`the dylib is built for ${platformName(info.platform)}. An IPA needs ` +
      "the iOS build (libbd2modloader-ios.dylib from the release, or ./build.sh ios -> out/ios/)", "dylib-platform");
  }
  const bad = info.dylibs.filter((d) => !(d.startsWith("/usr/lib/") || d.startsWith("/System/")));
  if (bad.length) throw new IpaError(`the dylib depends on non-OS libraries that the IPA does not ship: ${bad.join(", ")}`, "dylib-deps");
  return info;
}

