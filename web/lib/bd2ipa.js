// The IPA patcher: makes a decrypted Brown Dust 2 .ipa load iBD2ModManager's loader on iPhone and iPad. The page
// (app.js) and the command line (bd2ipa.mjs, Node or Bun) both run it. What it does to the IPA:
//   1. copies the dylib to Payload/<App>.app/Frameworks/libbd2modloader.dylib (replacing an older copy)
//   2. adds LC_LOAD_DYLIB "@executable_path/Frameworks/libbd2modloader.dylib" to every arm64 slice of the main
//      executable (macho.js)
//   3. Info.plist: UIFileSharingEnabled and LSSupportsOpeningDocumentsInPlace (the Documents folder with mods/ shows in
//      the Files app and in Finder), a "Mod archive" document type for zip, 7z and rar (Alternate rank) and imported
//      type declarations for 7z and rar (updatePlist; the plist keeps its format, written as Python's plistlib does)
//   4. tags the app icon: the game's own icon (the largest image of its app icon in Assets.car, else its icon PNGs)
//      with an "iBD2ModManager" capsule, in the iPhone and iPad sizes (BD2MLIcon*.png), made the app's icon in
//      Info.plist (CFBundleIconFiles, no CFBundleIconName). No icon, no patch (icon.js, assetcar.js, lzfse.js)
//   5. drops the app's stale signature files: _CodeSignature/, embedded.mobileprovision, CodeResources, SC_Info/
//   6. ad-hoc signs the main executable with its own entitlements plus com.apple.developer.kernel.increased-memory-limit
//      (machosign.js: the bytes of codesign --force --sign - -i <bundle id> --entitlements ... --generate-entitlement-der)
//   7. writes the new zip: untouched entries are copied raw (slices of the input, never read into memory), changed
//      ones are rewritten in place, zip64 when needed, and the result is checked (zip.js)
// Running it again on its own output changes nothing. FairPlay-encrypted executables (cryptid != 0) are refused.
//
//   patchIpa(ipa, dylib: Uint8Array, options) -> Promise<{ parts, size, blob, outName, report, warnings, log }>
//     ipa                   a Blob/File, or a source { size, read(offset, length), slice(start, end) } (zip.js)
//     parts                 the output: Blob slices of the input and new bytes, in order (blob: them as one Blob)
//     options.inputName     the IPA's file name (for the output name: <name>-ibd2mm.ipa)
//     options.outPath       the name the "wrote:" line of the log shows (default: the output name)
//     options.loadFont      async () => a font for the icon's text (icon.js: TrueTypeFont or CanvasFont)
//     options.onStep(key, fraction)   progress
//     options.now           [y, mo, d, h, mi, s] for new entries' timestamps (default: local time now)
//     memoryEntitlement (true), allowPlatformMismatch (false, for testing only), zip64Limit (tests)
//   inspectIpa(ipa) -> what --info shows (executable slices, encryption, loader, icon, Info.plist keys)

import { IpaError } from "./errors.js";
import { InvalidFileException, dumps, isBinary, loads, pyEq, pyIn, pyIter, truthy } from "./plist.js";
import { BadZipFile, BlobSource, ZipUnsupported, openZip, readEntry, rewriteZip } from "./zip.js";
import { PLATFORM_IOS, checkDylib, machoInfo, patchExecutable, slices as sliceRanges } from "./macho.js";
import * as machosign from "./machosign.js";
import { IconError, taggedIcons } from "./icon.js";
import { CarError } from "./assetcar.js";
import { LzfseError } from "./lzfse.js";
import { ZlibError } from "./bytes.js";

export const DYLIB_NAME = "libbd2modloader.dylib";
export const LOAD_PATH = "@executable_path/Frameworks/" + DYLIB_NAME;
export const PLIST_KEYS = ["UIFileSharingEnabled", "LSSupportsOpeningDocumentsInPlace"];
const SIGNATURE_PATHS = ["_CodeSignature/", "embedded.mobileprovision", "CodeResources", "SC_Info/"];
export const ICON_PREFIX = "BD2MLIcon";
export const ICON_FILES = [[ICON_PREFIX + "60x60@2x.png", 120], [ICON_PREFIX + "60x60@3x.png", 180],
  [ICON_PREFIX + "76x76@2x~ipad.png", 152], [ICON_PREFIX + "83.5x83.5@2x~ipad.png", 167]];
export const ICON_BASES = [["CFBundleIcons", [ICON_PREFIX + "60x60"]],
  ["CFBundleIcons~ipad", [ICON_PREFIX + "60x60", ICON_PREFIX + "76x76", ICON_PREFIX + "83.5x83.5"]]];
export const MEMORY_ENTITLEMENT = "com.apple.developer.kernel.increased-memory-limit";
const PLATFORM_NAMES = { 1: "macOS", 2: "iOS", 3: "tvOS", 4: "watchOS", 6: "Mac Catalyst", 7: "iOS simulator" };

// ---------------------------------------------------------------------------------------------- IPA layout ---
export function findApp(names) {
  const apps = new Set();
  for (const n of names) {
    const parts = n.split("/");
    if (n.startsWith("Payload/") && parts.length >= 3 && parts[1].endsWith(".app")) apps.add(parts[1]);
  }
  const sorted = [...apps].sort();
  if (sorted.length !== 1) {
    const found = sorted.length ? "[" + sorted.map((a) => `'${a}'`).join(", ") + "]" : "none";
    throw new IpaError(`expected exactly one Payload/<App>.app, found ${found}`, sorted.length ? "many-apps" : "no-app");
  }
  return "Payload/" + sorted[0] + "/";
}

export function isSignatureFile(name, app) {
  if (!name.startsWith(app)) return false;
  const rel = name.slice(app.length);
  return SIGNATURE_PATHS.some((p) => rel === p || (p.endsWith("/") && (rel.startsWith(p) || rel === p.slice(0, -1))));
}

export function isIconFile(name, app) {
  if (!name.startsWith(app)) return false;
  const rel = name.slice(app.length);
  return !rel.includes("/") && rel.startsWith(ICON_PREFIX) && rel.endsWith(".png");
}

const get = (m, k) => (m instanceof Map && m.has(k) ? m.get(k) : undefined);

// updatePlist: [new bytes, the parsed plist, the keys that changed]
export function updatePlist(raw, icon = false) {
  const binary = isBinary(raw);
  const pl = loads(raw);
  if (!(pl instanceof Map)) throw new IpaError("Info.plist is not a dictionary", "bad-plist");
  const changed = PLIST_KEYS.filter((k) => get(pl, k) !== true);
  for (const k of PLIST_KEYS) pl.set(k, true);
  if (icon) {
    for (const [key, bases] of ICON_BASES) {
      let icons = get(pl, key);
      if (!(icons instanceof Map)) {
        if (key !== "CFBundleIcons") continue;
        icons = new Map();
      }
      const primary = get(icons, "CFBundlePrimaryIcon");
      const want = new Map();
      if (primary instanceof Map) for (const [k, v] of primary) if (k !== "CFBundleIconName") want.set(k, v);
      want.set("CFBundleIconFiles", [...bases]);
      if (!pyEq(primary === undefined ? null : primary, want)) {
        const copy = new Map(icons);
        copy.set("CFBundlePrimaryIcon", want);
        pl.set(key, copy);
        changed.push(key);
      }
    }
    if (pl.has("CFBundleIconName")) {
      pl.delete("CFBundleIconName");
      changed.push("CFBundleIconName");
    }
  }
  const listOf = (v) => (truthy(v) ? pyIter(v) : []);
  let docTypes = listOf(get(pl, "CFBundleDocumentTypes")).filter((d) => d instanceof Map);
  const wanted = new Map([["CFBundleTypeName", "Mod archive"], ["CFBundleTypeRole", "Viewer"], ["LSHandlerRank", "Alternate"],
    ["LSItemContentTypes", ["public.zip-archive", "com.pkware.zip-archive", "org.7-zip.7z-archive", "com.rarlab.rar-archive"]]]);
  const mine = docTypes.filter((d) => { const v = get(d, "LSItemContentTypes"); return pyIn("public.zip-archive", truthy(v) ? v : []); });
  if (!mine.length || !pyEq(mine[0], wanted)) {
    docTypes = docTypes.filter((d) => !mine.some((m) => m === d || pyEq(d, m))).concat([wanted]);
    pl.set("CFBundleDocumentTypes", docTypes);
    changed.push("CFBundleDocumentTypes");
  }
  const imported = listOf(get(pl, "UTImportedTypeDeclarations")).filter((d) => d instanceof Map);
  if (!imported.some((d) => pyEq(get(d, "UTTypeIdentifier") ?? null, "org.7-zip.7z-archive"))) {
    imported.push(new Map([["UTTypeIdentifier", "org.7-zip.7z-archive"], ["UTTypeDescription", "7-Zip archive"],
      ["UTTypeConformsTo", ["public.data", "public.archive"]],
      ["UTTypeTagSpecification", new Map([["public.filename-extension", ["7z"]], ["public.mime-type", ["application/x-7z-compressed"]]])]]));
    changed.push("UTImportedTypeDeclarations");
  }
  if (!imported.some((d) => pyEq(get(d, "UTTypeIdentifier") ?? null, "com.rarlab.rar-archive"))) {
    imported.push(new Map([["UTTypeIdentifier", "com.rarlab.rar-archive"], ["UTTypeDescription", "RAR archive"],
      ["UTTypeConformsTo", ["public.data", "public.archive"]],
      ["UTTypeTagSpecification", new Map([["public.filename-extension", ["rar"]],
        ["public.mime-type", ["application/vnd.rar", "application/x-rar-compressed"]]])]]));
    if (!changed.includes("UTImportedTypeDeclarations")) changed.push("UTImportedTypeDeclarations");
  }
  if (imported.length) pl.set("UTImportedTypeDeclarations", imported);
  return [dumps(pl, { binary, sortKeys: false }), pl, changed];
}

// ------------------------------------------------------------------------------------------- tagged icon ---
export function primaryIcon(pl) {
  let asset = null;
  let bases = [];
  for (const [key] of ICON_BASES) {
    const v = get(pl, key);
    const primary = v instanceof Map ? get(v, "CFBundlePrimaryIcon") : undefined;
    if (primary instanceof Map) {
      if (!truthy(asset)) asset = get(primary, "CFBundleIconName") ?? null;
      const files = get(primary, "CFBundleIconFiles");
      bases.push(...(truthy(files) ? pyIter(files) : []).filter((b) => typeof b === "string"));
    }
  }
  const top = get(pl, "CFBundleIconFiles");
  bases.push(...(truthy(top) ? pyIter(top) : []).filter((b) => typeof b === "string"));
  bases = [...new Set(bases)].filter((b) => !b.startsWith(ICON_PREFIX));
  return [truthy(asset) ? asset : "AppIcon", bases.length ? bases : ["AppIcon"]];
}

export async function renderIcons(src, zip, names, app, pl, loadFont) {
  const [asset, bases] = primaryIcon(pl);
  let car = null;
  const pngs = [];
  for (const n of names) {
    const rel = n.startsWith(app) ? n.slice(app.length) : "";
    if (!rel || rel.includes("/") || isIconFile(n, app)) continue;
    if (rel === "Assets.car") car = await readEntry(src, zip, n);
    else if (rel.endsWith(".png") && bases.some((b) => rel.startsWith(b))) pngs.push([rel, await readEntry(src, zip, n)]);
  }
  if (car === null && !pngs.length) throw new IpaError("the app has no icon to tag (no Assets.car and no icon PNGs)", "no-icon");
  try {
    return await taggedIcons(car, pngs, ICON_FILES, { asset: typeof asset === "string" ? asset : String(asset), loadFont });
  } catch (e) {
    if (e instanceof IconError) throw new IpaError(`could not tag the app icon: ${e.message}`, "icon");
    throw e;
  }
}

// ---------------------------------------------------------------------------------------------- entitlements ---
function readEntitlements(exe) {
  try {
    return machosign.readEntitlements(exe) || new Map();
  } catch (e) {
    if (e instanceof machosign.SignError) return new Map();
    throw e;
  }
}

async function addEntitlements(exe, extra, identifier) {
  const before = readEntitlements(exe);
  const merged = new Map(before);
  for (const [k, v] of extra) merged.set(k, v);
  let signed;
  try {
    signed = await machosign.signAdhoc(exe, merged, { identifier });
  } catch (e) {
    if (e instanceof machosign.SignError) throw new IpaError(`could not sign the executable with the entitlements: ${e.message}`, "sign");
    throw e;
  }
  const after = readEntitlements(signed);
  for (const [k, v] of extra) {
    if (!pyEq(after.has(k) ? after.get(k) : null, v)) throw new IpaError(`entitlement ${k} did not end up in the signature`, "sign");
  }
  return [signed, merged, before];
}

// --------------------------------------------------------------------------------------------------- main ---
// the output name: the input name without its extension, plus "-ibd2mm.ipa" (an earlier suffix is kept: x-ibd2mm.ipa
// gives x-ibd2mm-ibd2mm.ipa)
export function outputName(inputName) {
  const base = inputName.replace(/\\/g, "/").split("/").pop();
  const i = base.lastIndexOf(".");
  let lead = 0;
  while (lead < base.length && base[lead] === ".") lead++;
  const stem = i >= 0 && i > lead ? base.slice(0, i) : base;   // a name of leading dots only keeps them
  return stem + "-ibd2mm.ipa";
}

function localNow() {
  const d = new Date();
  return [d.getFullYear(), d.getMonth() + 1, d.getDate(), d.getHours(), d.getMinutes(), d.getSeconds()];
}

// Errors from the layers below become IpaError
function wrap(e) {
  if (e instanceof IpaError) return e;
  if (e instanceof BadZipFile) return new IpaError(e.message, "bad-zip");
  if (e instanceof ZipUnsupported) return new IpaError(e.message, "zip-unsupported");
  if (e instanceof InvalidFileException) return new IpaError(e.message, "bad-plist");
  if (e instanceof ZlibError) return new IpaError(e.message, "bad-zip");
  if (e instanceof CarError || e instanceof LzfseError) return new IpaError(`could not tag the app icon: ${e.message}`, "icon");
  if (e && e.name === "XmlError") return new IpaError(`Info.plist: ${e.message}`, "bad-plist");
  return e;
}

export async function patchIpa(ipa, dylib, options = {}) {
  try {
    return await patch(ipa, dylib, options);
  } catch (e) {
    throw wrap(e);
  }
}

const sourceOf = (ipa) => (typeof ipa.read === "function" && typeof ipa.slice === "function" && !(ipa instanceof Blob) ? ipa : new BlobSource(ipa));

// What --info shows: [{app, plist, exeName, slices: [machoInfo], signatureFiles, hasDylib, hasIcon}]
export async function inspectIpa(ipa) {
  try {
    const src = sourceOf(ipa);
    const zip = await openZip(src);
    const names = zip.names;
    const app = findApp(names);
    const pl = loads(await readEntry(src, zip, app + "Info.plist"));
    if (!(pl instanceof Map)) throw new IpaError("Info.plist is not a dictionary", "bad-plist");
    const exeBase = get(pl, "CFBundleExecutable");
    if (exeBase === undefined) throw new IpaError("'CFBundleExecutable'", "no-executable-key");
    const exeName = app + exeBase;
    const exe = await readEntry(src, zip, exeName);
    const slices = sliceRanges(exe).map(([o, s]) => machoInfo(exe.subarray(o, o + s)));
    const icons = get(pl, "CFBundleIcons");
    const primary = icons instanceof Map ? get(icons, "CFBundlePrimaryIcon") : undefined;
    return {
      app, plist: pl, exeName, slices,
      signatureFiles: names.filter((n) => isSignatureFile(n, app)),
      hasDylib: names.includes(app + "Frameworks/" + DYLIB_NAME),
      hasIcon: primary instanceof Map && pyEq(get(primary, "CFBundleIconFiles") ?? null, ICON_BASES[0][1]) &&
        ICON_FILES.every(([f]) => names.includes(app + f)),
    };
  } catch (e) {
    throw wrap(e);
  }
}

async function patch(ipa, dylib, {
  inputName = "input.ipa", outPath = null, loadFont, onStep = () => {}, now = null, memoryEntitlement = true,
  allowPlatformMismatch = false, zip64Limit = 0xffffffff,
} = {}) {
  const log = [];
  const warnings = [];
  onStep("check-dylib", 0);
  checkDylib(dylib, allowPlatformMismatch);
  onStep("read", 0);
  const src = sourceOf(ipa);
  const zip = await openZip(src);
  const names = zip.names;
  const app = findApp(names);
  const plistName = app + "Info.plist";
  onStep("plist", 0);
  const rawPlist = await readEntry(src, zip, plistName);
  const [newPlist, pl, changedKeys] = updatePlist(rawPlist, true);
  const exeBase = get(pl, "CFBundleExecutable");
  if (exeBase === undefined) throw new IpaError("'CFBundleExecutable'", "no-executable-key");
  if (typeof exeBase !== "string") throw new IpaError("CFBundleExecutable is not a string", "no-executable-key");
  const exeName = app + exeBase;
  if (!names.includes(exeName)) throw new IpaError(`CFBundleExecutable ${exeName} not in the IPA`, "no-executable");
  onStep("loader", 0);
  let [newExe, statuses, infos] = patchExecutable(await readEntry(src, zip, exeName), LOAD_PATH);
  const hasDirs = names.some((n) => n.endsWith("/"));
  onStep("icon", 0);
  const [iconFiles, iconSource] = await renderIcons(src, zip, names, app, loads(rawPlist), loadFont);
  let entMerged = null;
  if (memoryEntitlement) {
    onStep("sign", 0);
    const ident = get(pl, "CFBundleIdentifier");
    let identifier = truthy(ident) ? ident : null;
    if (identifier !== null && typeof identifier !== "string") {
      throw new IpaError("could not sign the executable with the entitlements: identifier must be a non-empty string without NUL", "sign");
    }
    [newExe, entMerged] = await addEntitlements(newExe, new Map([[MEMORY_ENTITLEMENT, true]]), identifier);
  }
  infos.forEach((info, i) => {
    if (info.platform !== PLATFORM_IOS && info.platform !== null) {
      warnings.push({ code: "exe-platform", detail: `warning: executable slice ${i} is built for ${PLATFORM_NAMES[info.platform] ?? info.platform}, ` +
        "not iOS (is this a PlayCover-converted binary?)" });
    }
  });
  const dylibName = app + "Frameworks/" + DYLIB_NAME;
  const replace = new Map([[plistName, { data: newPlist, mode: 0o100644 }], [exeName, { data: newExe, mode: 0o100755 }]]);
  const add = [];
  if (names.includes(dylibName)) replace.set(dylibName, { data: dylib, mode: 0o100755 });
  else {
    if (hasDirs && !names.includes(app + "Frameworks/")) add.push({ name: app + "Frameworks/", data: new Uint8Array(0), mode: 0o40755 });
    add.push({ name: dylibName, data: dylib, mode: 0o100755 });
  }
  for (const [f, data] of iconFiles) add.push({ name: app + f, data, mode: 0o100644 });
  const stripped = names.filter((n) => isSignatureFile(n, app));
  onStep("write", 0);
  const { parts, size } = await rewriteZip(src, zip, {
    drop: (n) => isSignatureFile(n, app) || isIconFile(n, app), replace, add, now: now || localNow(), zip64Limit,
    onEntry: (i, n) => onStep("write", i / n),
  });
  let blob = null;
  const outName = outputName(inputName);
  log.push(`app:        ${app.slice("Payload/".length, -1)}  (${get(pl, "CFBundleIdentifier") ?? "?"} ${get(pl, "CFBundleShortVersionString") ?? ""})`);
  log.push(`executable: ${exeName}: ${statuses.join(", ")} ${LOAD_PATH}`);
  log.push(`dylib:      ${dylibName} (${dylib.length} bytes)`);
  log.push(`Info.plist: ${PLIST_KEYS.join(", ")} = true, mod archive document type (zip, 7z, rar)` + (changedKeys.length ? "" : " (already set)"));
  log.push(`icon:       the app's icon tagged "iBD2ModManager", drawn from ${iconSource} (${iconFiles.size} sizes)`);
  const strippedTop = [...new Set(stripped.map((s) => s.slice(app.length).split("/")[0]))].sort();
  log.push(`stripped:   ${stripped.length} signature file(s)` + (stripped.length ? ` (${strippedTop.join(", ")})` : ""));
  if (entMerged !== null) {
    const kept = [...entMerged.keys()].filter((k) => k !== MEMORY_ENTITLEMENT);
    log.push(`entitlements: ${MEMORY_ENTITLEMENT} = true added. The executable is ad-hoc signed with it` +
      (kept.length ? ` plus ${kept.length} kept from the original signature` : " (the original signature had none readable)") +
      ". The raised memory limit applies when your sideloading tool keeps it (AltStore and TrollStore do, some other tools drop it)");
  }
  log.push(`wrote:      ${outPath ?? outName}  (unsigned: sign it with your sideloading tool)`);
  return {
    parts, size, outName, log, warnings,
    get blob() { return blob || (blob = new Blob(parts, { type: "application/octet-stream" })); },
    report: { statuses, stripped, changedKeys, iconFiles: [...iconFiles.keys()].sort(), iconSource },
  };
}

