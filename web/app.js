// The page: choose or drop the IPA, patch, save. The patching is lib/bd2ipa.js (the same code the tests run in Node).
import { patchIpa } from "./lib/bd2ipa.js";
import { CanvasFont } from "./lib/icon.js";

const $ = (id) => document.getElementById(id);
const sections = ["start", "ready", "work", "done", "error"];
const LOADER_URL = "libbd2modloader.dylib";   // beside the page (the site deploy puts the release's iOS loader there)

let ipaFile = null;
let dylib = null;         // Uint8Array, from beside the page or chosen by the user
let saveUrl = null;

function show(name) {
  for (const s of sections) $(s).hidden = s !== name;
}

function formatSize(n) {
  if (n >= 1e9) return (n / 1e9).toFixed(1) + " GB";
  if (n >= 1e7) return Math.round(n / 1e6) + " MB";
  if (n >= 1e6) return (n / 1e6).toFixed(1) + " MB";
  if (n >= 1e3) return Math.round(n / 1e3) + " KB";
  return n + " bytes";
}

const isMachO = (b) => b.length > 4 && b[0] === 0xcf && b[1] === 0xfa && b[2] === 0xed && b[3] === 0xfe;

// The loader beside the page is a few megabytes, so its download is shown: as a line under the heading, and in the
// IPA's card when the IPA was chosen before the loader arrived. `onProgress(received, total)` runs per chunk
// (total 0: the size is not known).
async function fetchLoader(onProgress) {
  try {
    const r = await fetch(LOADER_URL, { cache: "no-cache" });
    if (!r.ok) return null;
    let b;
    if (r.body && r.body.getReader) {
      const total = Number(r.headers.get("content-length")) || 0;
      const reader = r.body.getReader();
      const chunks = [];
      let received = 0;
      for (;;) {
        const { done, value } = await reader.read();
        if (done) break;
        chunks.push(value);
        received += value.length;
        onProgress(received, total);
      }
      b = new Uint8Array(received);
      let at = 0;
      for (const c of chunks) { b.set(c, at); at += c.length; }
    } else {
      b = new Uint8Array(await r.arrayBuffer());
    }
    return isMachO(b) ? b : null;
  } catch (e) {
    return null;   // not hosted here (or offline): the user picks it
  }
}

let ownLoader = false;      // the user chose the loader file
let loaderLoading = true;   // the download of the loader beside the page is still running
let loaderShare = null;     // 0..1 of it, null while the size is not known
function showLoaderWait() {
  const pct = loaderShare === null ? "" : ` ${Math.round(loaderShare * 100)}%`;
  $("loader-wait-text").textContent = `Downloading the mod loader…${pct}`;
  $("loader-wait-step").textContent = `Downloading the mod loader${pct}`;
  const bar = $("loader-bar");
  if (loaderShare === null) bar.removeAttribute("value"); else bar.value = loaderShare * 100;
}
// the line under the heading only when the download is not over at once (no flash on a fast connection, or when the
// page has no loader at all)
const loaderWaitTimer = setTimeout(() => { if (loaderLoading) $("loader-wait").hidden = false; }, 400);
const loaderReady = fetchLoader((received, total) => {
  loaderShare = total ? Math.min(1, received / total) : null;
  showLoaderWait();
}).then((b) => {
  if (b && !ownLoader) dylib = b;
  loaderLoading = false;
  clearTimeout(loaderWaitTimer);
  $("loader-wait").hidden = true;
  showVersion();
  if (!$("ready").hidden) updateReady();
});

// versions.json (written by the site deploy): the version of the loader beside the page. Shown only while that
// loader is the one in use, so a loader the user chose never gets a version it may not have.
let loaderVersion = null;   // e.g. "0.7.0 (beta)"
fetch("versions.json", { cache: "no-cache" })
  .then((r) => (r.ok ? r.json() : null))
  .then(async (j) => {
    const v = j && j.loader && j.loader.version;
    if (!v) return;
    const entry = (j.versions || []).find((e) => e.version === v);
    loaderVersion = v + (entry && entry.prerelease ? " (beta)" : "");
    await loaderReady;
    showVersion();
  })
  .catch(() => {});

function showVersion() {
  const known = loaderVersion && dylib && !ownLoader;
  $("version").hidden = !known;
  $("done-version").hidden = !known;
  if (!known) return;
  $("version").textContent = `Adds iBD2ModManager ${loaderVersion}.`;
  $("done-version").textContent = `It has iBD2ModManager ${loaderVersion}.`;
}

// ------------------------------------------------------------------------------------------------ choosing ---
async function chooseIpa(file) {
  if (!file) return;
  if (saveUrl) { URL.revokeObjectURL(saveUrl); saveUrl = null; }
  ipaFile = file;
  $("ipa-name").textContent = file.name;
  $("ipa-size").textContent = formatSize(file.size);
  updateReady();
  show("ready");
}

// The IPA's card: Patch when there is a loader, the download's progress while the page's loader is still coming, and
// the request for a loader file when the page has none.
function updateReady() {
  const waiting = !dylib && loaderLoading;
  const needLoader = !dylib && !loaderLoading;
  $("loader-wait-card").hidden = !waiting;
  $("loader-ask").hidden = !needLoader;
  $("patch").hidden = !dylib;
  if (waiting) showLoaderWait();
}

async function chooseLoader(file) {
  if (!file) return;
  try {
    dylib = new Uint8Array(await file.arrayBuffer());
    ownLoader = true;
    showVersion();
  } catch (e) {
    showError({ code: "read", detail: String(e && e.message ? e.message : e) });
    return;
  }
  updateReady();
}

$("ipa-input").addEventListener("change", (e) => {
  chooseIpa(e.target.files[0]);
  e.target.value = "";
});
$("dylib-input").addEventListener("change", (e) => {
  chooseLoader(e.target.files[0]);
  e.target.value = "";
});
$("change").addEventListener("click", () => $("ipa-input").click());
$("retry").addEventListener("click", () => $("ipa-input").click());
$("again").addEventListener("click", () => {
  if (saveUrl) { URL.revokeObjectURL(saveUrl); saveUrl = null; }
  ipaFile = null;
  show("start");
});

// Drop anywhere on the page: an .ipa (and, when the page has no loader, a .dylib)
const drop = $("drop");
let dragDepth = 0;
document.addEventListener("dragenter", (e) => { e.preventDefault(); dragDepth++; drop.classList.add("over"); });
document.addEventListener("dragleave", () => { if (--dragDepth <= 0) { dragDepth = 0; drop.classList.remove("over"); } });
document.addEventListener("dragover", (e) => e.preventDefault());
document.addEventListener("drop", async (e) => {
  e.preventDefault();
  dragDepth = 0;
  drop.classList.remove("over");
  if (!$("work").hidden) return;
  const files = [...(e.dataTransfer?.files || [])];
  const lib = files.find((f) => /\.dylib$/i.test(f.name));
  const ipa = files.find((f) => /\.ipa$/i.test(f.name)) || files.find((f) => f !== lib);
  if (lib) await chooseLoader(lib);
  if (ipa) await chooseIpa(ipa);
});

// ------------------------------------------------------------------------------------------------ patching ---
const STEPS = {
  "check-dylib": ["Checking the loader", 0, 2],
  read: ["Reading the IPA", 2, 8],
  plist: ["Reading the app's settings", 8, 12],
  loader: ["Adding the mod loader", 12, 20],
  icon: ["Drawing the app icon", 20, 55],
  sign: ["Signing the game", 55, 65],
  write: ["Building the new IPA", 65, 99],
};

let lastPaint = 0;
function onStep(key, fraction) {
  const [label, from, to] = STEPS[key] || ["Working", 0, 100];
  $("step").textContent = label;
  const now = performance.now();
  if (fraction > 0 && fraction < 1 && now - lastPaint < 50) return;
  lastPaint = now;
  $("bar").value = from + (to - from) * fraction;
}

// let the progress bar paint between steps
const nextFrame = () => new Promise((r) => requestAnimationFrame(() => setTimeout(r, 0)));

$("patch").addEventListener("click", async () => {
  if (!ipaFile || !dylib) return;
  show("work");
  $("bar").value = 0;
  $("step").textContent = STEPS.read[0];
  await nextFrame();
  const t0 = performance.now();
  try {
    const result = await patchIpa(ipaFile, dylib, {
      inputName: ipaFile.name,
      loadFont: async () => new CanvasFont(),
      onStep,
    });
    const secs = (performance.now() - t0) / 1000;
    $("bar").value = 100;
    saveUrl = URL.createObjectURL(result.blob);
    const save = $("save");
    save.href = saveUrl;
    save.download = result.outName;
    save.replaceChildren(document.createTextNode("Save " + result.outName), document.createElement("small"));
    save.lastChild.textContent = formatSize(result.size);
    const warn = result.warnings.find((w) => w.code === "exe-platform");
    $("warning").hidden = !warn;
    if (warn) $("warning").textContent = "The game file in this IPA is not built for iPhone and iPad. It may be a copy converted for a Mac. The patched IPA may not start on an iPhone.";
    $("log").textContent = result.log.concat([`done in ${secs.toFixed(1)} s`]).join("\n").replace(/;\s*/g, ", ");
    show("done");
  } catch (e) {
    showError(e);
  }
});

// ------------------------------------------------------------------------------------------------- errors ---
// The patcher's errors in plain words, with what to do next
const MESSAGES = {
  encrypted: ["This IPA is still encrypted.", "Use a decrypted IPA of Brown Dust 2. A decrypting tool on a jailbroken or TrollStore device makes one."],
  "no-app": ["This file is not an iPhone app.", "Choose the Brown Dust 2 .ipa file. An IPA holds one app in its Payload folder."],
  "many-apps": ["This IPA holds more than one app.", "Choose an IPA with only Brown Dust 2 in it."],
  "bad-zip": ["This file is not an IPA, or it is damaged.", "Choose the .ipa file again. If you downloaded it, download it again."],
  "zip-unsupported": ["This IPA is packed in a way this page cannot read.", "Make the decrypted IPA again with your usual tool, then try again."],
  "bad-plist": ["The app inside this IPA is damaged.", "Its settings file (Info.plist) cannot be read. Make a new decrypted IPA and try again."],
  "missing-entry": ["The app inside this IPA is incomplete.", "A file the game needs is missing. Make a new decrypted IPA and try again."],
  "no-executable-key": ["The app inside this IPA is incomplete.", "Its settings do not name the game file. Make a new decrypted IPA and try again."],
  "no-executable": ["The app inside this IPA is incomplete.", "The game file is missing. Make a new decrypted IPA and try again."],
  "bad-macho": ["The game file inside this IPA cannot be read.", "Make a new decrypted IPA of the iPhone version of Brown Dust 2."],
  "not-arm64": ["The game file inside this IPA is not for iPhone.", "Use the IPA of the iPhone version of Brown Dust 2."],
  "no-room": ["The mod loader does not fit into this version of the game.", "Check for a newer iBD2ModManager release that supports it."],
  "no-icon": ["The app icon is missing from this IPA.", "The patched game gets a tagged copy of its own icon, so it needs the original. Make a new decrypted IPA and try again."],
  icon: ["The app icon could not be read.", "The patched game gets a tagged copy of its own icon. Make a new decrypted IPA and try again."],
  sign: ["The game file could not be signed.", "Check for a newer iBD2ModManager release that supports this version of the game."],
  "dylib-platform": ["The loader file is not the iPhone version.", "Use libbd2modloader-ios.dylib from the iBD2ModManager release."],
  "dylib-not-thin": ["The loader file is not the right one.", "Use libbd2modloader-ios.dylib from the iBD2ModManager release."],
  "dylib-not-dylib": ["The loader file is not the right one.", "Use libbd2modloader-ios.dylib from the iBD2ModManager release."],
  "dylib-deps": ["The loader file is not a release build.", "Use libbd2modloader-ios.dylib from the iBD2ModManager release."],
  "too-big": ["A file inside this IPA is too large.", "Files of 4 GB or more are not supported."],
  read: ["The file could not be read.", "Choose it again. If it is in a cloud folder, download it to the device first."],
  browser: ["This browser cannot run the patcher.", "Update it, or open this page in a current Chrome, Safari or Firefox."],
  secure: ["This page has to be opened over a secure connection.", "Open it from an https:// address."],
};
const FALLBACK = ["Something went wrong while patching.", "Try again. If it keeps failing, report it with the technical details below."];

function showError(e) {
  let code = e && e.code;
  let detail = e && (e.detail || e.message) ? String(e.detail || e.message) : String(e);
  if (e && (e.name === "NotReadableError" || e.name === "NotFoundError")) code = "read";
  const [title, next] = MESSAGES[code] || FALLBACK;
  $("err-title").textContent = title;
  $("err-next").textContent = next;
  $("err-detail").textContent = detail.replace(/;\s*/g, ". ");
  $("retry").hidden = code === "secure" || code === "browser";
  show("error");
}

// --------------------------------------------------------------------------------------------- start-up ---
if (!globalThis.crypto || !globalThis.crypto.subtle) showError({ code: "secure", detail: "crypto.subtle is not available (not a secure context)" });
else if (typeof CompressionStream === "undefined" || typeof DecompressionStream === "undefined") {
  showError({ code: "browser", detail: "CompressionStream / DecompressionStream are not available" });
} else show("start");
