#!/usr/bin/env node
// bd2ipa.mjs: patch a decrypted Brown Dust 2 .ipa so it loads iBD2ModManager's loader on iPhone and iPad, from the
// command line. The patching is lib/bd2ipa.js, the same code the web page runs (what it does to the IPA is listed
// there). Plain JavaScript: Node.js 20.12 or newer, or Bun, on macOS, Windows or Linux. Nothing to install.
//
//   node bd2ipa.mjs IN.ipa [-o OUT.ipa] [--dylib PATH] [--no-memory-entitlement]
//   node bd2ipa.mjs IN.ipa --info          show what is in the IPA (executable slices, encryption, loader), write nothing
//   bun bd2ipa.mjs ...                     the same with Bun
//
// --dylib defaults to libbd2modloader-ios.dylib next to this script (the unpacked release) and, when there is none, to
// a checkout's out/ios/libbd2modloader.dylib (./build.sh ios). -o defaults to <input name>-ibd2mm.ipa in the current
// folder. The IPA is read lazily through a file handle (only its directory, Info.plist, executable and icon sources)
// and the output is written piece by piece, the untouched entries copied straight from the input file: a 300 MB IPA
// is never held in memory. (Not through fs.openAsBlob: Bun 1.3 hangs streaming small slices of a file Blob and drops
// file slices from a Blob made of parts.) The icon's text is drawn from the system's Arial Bold (DejaVu Sans Bold or
// Liberation Sans Bold elsewhere). The output is checked, then replaces OUT.ipa. Exit status: 0 done, 1 cannot patch
// (the reason is printed), 2 bad arguments. Tests: node --test web/test/ (or bun test web/test/).
//
// Written for old runtimes too: the version check below runs before anything newer is loaded.
import fs from "node:fs";
import path from "node:path";
import * as util from "node:util";
import { fileURLToPath } from "node:url";

const HERE = path.dirname(fileURLToPath(import.meta.url));
const PROG = "bd2ipa.mjs";
const RELEASE_DYLIB = path.join(HERE, "libbd2modloader-ios.dylib");   // the release: the loader beside the script
const BUILD_DYLIB = path.join(HERE, "..", "out", "ios", "libbd2modloader.dylib");   // a checkout: ./build.sh ios
const DEFAULT_DYLIB = fs.existsSync(RELEASE_DYLIB) ? RELEASE_DYLIB : BUILD_DYLIB;
const MEMORY_ENTITLEMENT = "com.apple.developer.kernel.increased-memory-limit";

// Node.js 20.12 (21.2 on the 21 line) is the first with CompressionStream("deflate-raw") (Node's API docs), the newest
// thing used here: the global crypto (19.0) and util.parseArgs (18.3) are older. Bun reports a Node version too: the
// features themselves are checked for it.
const MIN_NODE = "20.12";

function runtimeProblem() {
  if (!process.versions.bun) {
    const [major, minor] = process.versions.node.split(".").map(Number);
    if (major < 20 || (major === 20 && minor < 12) || (major === 21 && minor < 2)) {
      return `this needs Node.js ${MIN_NODE} or newer, and this is Node.js ${process.versions.node}. ` +
        "Install a current Node.js from nodejs.org (or use Bun), then run it again.";
    }
  }
  const missing = [];
  if (!globalThis.crypto || !globalThis.crypto.subtle) missing.push("crypto.subtle");
  try { new CompressionStream("deflate-raw"); new DecompressionStream("deflate-raw"); } catch (e) { missing.push("CompressionStream(deflate-raw)"); }
  if (missing.length) {
    const runtime = process.versions.bun ? `Bun ${process.versions.bun}` : `Node.js ${process.versions.node}`;
    return `${runtime} lacks ${missing.join(", ")}. Use Node.js ${MIN_NODE} or newer, or a current Bun.`;
  }
  return null;
}

const USAGE = `usage: ${PROG} [-h] [-o OUTPUT] [--dylib DYLIB] [--info] [--allow-platform-mismatch] [--no-memory-entitlement] ipa`;
const HELP = `${USAGE}

Patch a decrypted Brown Dust 2 .ipa so it loads iBD2ModManager's loader on iPhone and iPad.

  ipa                        the decrypted Brown Dust 2 .ipa
  -o, --output OUTPUT        the new .ipa (default: <input name>-ibd2mm.ipa in the current folder)
  --dylib DYLIB              the iOS loader to embed (default: libbd2modloader-ios.dylib next to this script, else
                             ../out/ios/libbd2modloader.dylib, here: ${DEFAULT_DYLIB})
  --info                     only show what is in the IPA, write nothing
  --allow-platform-mismatch  accept a dylib that is not built for iOS (for testing only)
  --no-memory-entitlement    do not add ${MEMORY_ENTITLEMENT} (skips the signing step)
  -h, --help                 show this help

The new IPA is unsigned: sign and install it with your sideloading tool (AltStore, SideStore, Sideloadly, TrollStore
or zsign). Running it again on its own output is safe. Needs Node.js ${MIN_NODE} or newer, or Bun.`;

class UsageError extends Error {}

function parse(argv) {
  let parsed;
  try {
    parsed = util.parseArgs({
      args: argv, allowPositionals: true, strict: true,
      options: {
        output: { type: "string", short: "o" }, dylib: { type: "string" }, info: { type: "boolean" },
        "allow-platform-mismatch": { type: "boolean" }, "no-memory-entitlement": { type: "boolean" },
        help: { type: "boolean", short: "h" },
      },
    });
  } catch (e) {
    throw new UsageError(e.message.replace(/\.\s*$/, "").replace(/\s*To specify a positional argument.*$/s, ""));
  }
  const { values, positionals } = parsed;
  if (values.help) return { help: true };
  if (positionals.length === 0) throw new UsageError("the following arguments are required: ipa");
  if (positionals.length > 1) throw new UsageError(`unrecognized arguments: ${positionals.slice(1).join(" ")}`);
  return {
    ipa: positionals[0], output: values.output, dylib: values.dylib ?? DEFAULT_DYLIB, info: Boolean(values.info),
    allowPlatformMismatch: Boolean(values["allow-platform-mismatch"]), memory: !values["no-memory-entitlement"],
  };
}

// The tag's text: Arial Bold from the system (macOS and Windows ship it), else DejaVu or Liberation Sans Bold.
const FONT_FILES = {
  darwin: ["/System/Library/Fonts/Supplemental/Arial Bold.ttf", "/Library/Fonts/Arial Bold.ttf"],
  win32: [path.join(process.env.WINDIR || "C:\\Windows", "Fonts", "arialbd.ttf")],
};
const FONT_FALLBACK = ["/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf", "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf",
  "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf", "/usr/share/fonts/liberation-sans/LiberationSans-Bold.ttf"];

export function loadFont() {
  return (async () => {
    const icon = await import("./lib/icon.js");
    const paths = (FONT_FILES[process.platform] || []).concat(FONT_FALLBACK);
    const found = paths.find((p) => fs.existsSync(p));
    if (!found) throw new icon.IconError(`no Arial Bold to draw the tag's text with (looked for: ${paths.join(", ")})`);
    let data;
    try {
      data = new Uint8Array(fs.readFileSync(found));
    } catch (e) {
      throw new icon.IconError(`cannot read ${found}: ${e.message}`);
    }
    return new icon.TrueTypeFont(data, found);
  })();
}

// Python's str() of an Info.plist value, as --info prints it
function pyStr(v) {
  if (v === undefined || v === null) return "None";
  if (v === true) return "True";
  if (v === false) return "False";
  return String(v);
}

// A file as the patcher's input source (lib/zip.js): reads at offsets, and slices that are only [start, end) ranges.
export class FileSource {
  static async open(file) {
    const fh = await fs.promises.open(file, "r");
    return new FileSource(fh, (await fh.stat()).size);
  }
  constructor(fh, size) { this.fh = fh; this.size = size; }
  async read(offset, length) {
    const end = Math.min(this.size, offset + length);
    if (!(end > offset)) return new Uint8Array(0);
    const buf = new Uint8Array(end - offset);
    let got = 0;
    while (got < buf.length) {
      const { bytesRead } = await this.fh.read(buf, got, buf.length - got, offset + got);
      if (!bytesRead) break;
      got += bytesRead;
    }
    return got === buf.length ? buf : buf.subarray(0, got);
  }
  slice(start, end) { return { range: [start, end] }; }
  close() { return this.fh.close(); }
}

async function writeAll(out, bytes) {
  for (let done = 0; done < bytes.length;) done += (await out.write(bytes, done, bytes.length - done)).bytesWritten;
}

// The output: new bytes as they are, ranges of the input copied from the input file in 4 MiB pieces
async function writeParts(parts, src, file) {
  const out = await fs.promises.open(file, "w");
  const buf = new Uint8Array(4 << 20);
  try {
    for (const part of parts) {
      if (part instanceof Uint8Array) { await writeAll(out, part); continue; }
      for (let [pos, end] = part.range; pos < end;) {
        const n = Math.min(buf.length, end - pos);
        const { bytesRead } = await src.fh.read(buf, 0, n, pos);
        if (!bytesRead) throw new Error("unexpected end of input zip");
        await writeAll(out, buf.subarray(0, bytesRead));
        pos += bytesRead;
      }
    }
  } finally {
    await out.close();
  }
}

/**
 * Patch the IPA at ipaPath into outPath (written beside it as OUT.bd2ipa.tmp, checked, then renamed; nothing is left
 * behind on failure). dylib: the loader's bytes. Options as lib/bd2ipa.js patchIpa (memoryEntitlement,
 * allowPlatformMismatch, zip64Limit, now). Returns its result (log lines, warnings, report); throws IpaError.
 */
export async function patchFile(ipaPath, outPath, dylib, options = {}) {
  const lib = await import("./lib/bd2ipa.js");
  const zip = await import("./lib/zip.js");
  const { IpaError } = await import("./lib/errors.js");
  if (path.resolve(ipaPath) === path.resolve(outPath)) throw new IpaError("output must differ from the input", "same-file");
  const input = await FileSource.open(ipaPath);
  const tmp = outPath + ".bd2ipa.tmp";
  let done = false;
  try {
    const r = await lib.patchIpa(input, dylib, { inputName: path.basename(ipaPath), outPath, loadFont, ...options });
    await writeParts(r.parts, input, tmp);
    const size = fs.statSync(tmp).size;
    if (size !== r.size) throw new IpaError(`wrote ${size} bytes, ${r.size} expected`, "internal");
    const check = await FileSource.open(tmp);   // it opens, and every local header is where its central record says
    try { await zip.verifyZip(check); } finally { await check.close(); }   // (closed before the rename: Windows)
    fs.renameSync(tmp, outPath);
    done = true;
    return r;
  } finally {
    await input.close().catch(() => {});
    if (!done) try { fs.unlinkSync(tmp); } catch (e) { /* not written */ }
  }
}

// What --info prints
export async function inspectFile(ipaPath) {
  const lib = await import("./lib/bd2ipa.js");
  const { platformName } = await import("./lib/macho.js");
  const input = await FileSource.open(ipaPath);
  try {
    const r = await lib.inspectIpa(input);
    const lines = ["app:         " + r.app, "executable:  " + r.exeName];
    r.slices.forEach((s, i) => {
      lines.push(`  slice ${i}: ${platformName(s.platform)}, cryptid=${s.cryptid}, loader LC=${s.dylibs.includes(lib.LOAD_PATH) ? "yes" : "no"}`);
    });
    lines.push("dylib in Frameworks: " + (r.hasDylib ? "yes" : "no"), "tagged app icon: " + (r.hasIcon ? "yes" : "no"));
    for (const k of lib.PLIST_KEYS) lines.push(`${k}: ${pyStr(r.plist.get(k))}`);
    lines.push("signature files: " + r.signatureFiles.length);
    return { ...r, lines };
  } finally {
    await input.close().catch(() => {});
  }
}

function fail(message) {
  console.error(`bd2ipa: error: ${message}`);
  return 1;
}

export async function main(argv = process.argv.slice(2)) {
  const problem = runtimeProblem();
  if (problem) return fail(problem);
  let a;
  try {
    a = parse(argv);
  } catch (e) {
    if (!(e instanceof UsageError)) throw e;
    console.error(`${USAGE}\n${PROG}: error: ${e.message}`);
    return 2;
  }
  if (a.help) {
    console.log(HELP);
    return 0;
  }
  const lib = await import("./lib/bd2ipa.js");
  const { IpaError } = await import("./lib/errors.js");
  try {
    if (a.info) {
      for (const line of (await inspectFile(a.ipa)).lines) console.log(line);
      return 0;
    }
    if (!fs.existsSync(a.dylib)) {
      const hint = a.dylib === DEFAULT_DYLIB
        ? "\nput the release's libbd2modloader-ios.dylib next to this script, build it (./build.sh ios), or pass --dylib" : "";
      return fail(`dylib not found: ${a.dylib}${hint}`);
    }
    const out = a.output || path.join(process.cwd(), lib.outputName(path.basename(a.ipa)));
    const r = await patchFile(a.ipa, out, new Uint8Array(fs.readFileSync(a.dylib)), {
      memoryEntitlement: a.memory, allowPlatformMismatch: a.allowPlatformMismatch,
    });
    for (const w of r.warnings) console.log(w.detail);
    for (const line of r.log) console.log(line);
    return 0;
  } catch (e) {
    if (e instanceof IpaError) return fail(e.detail);
    if (e && (e.code === "ENOENT" || e.code === "EACCES" || e.code === "EISDIR" || e.code === "ENOSPC")) return fail(e.message);
    console.error(e && e.stack ? e.stack : e);
    return 1;
  }
}

export { DEFAULT_DYLIB };

const invoked = process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url);
if (invoked) process.exitCode = await main();
