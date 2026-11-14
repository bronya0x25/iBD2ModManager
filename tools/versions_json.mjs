#!/usr/bin/env node
// versions_json.mjs — writes versions.json for the patcher site: every release up to the loader the site serves,
// newest first, with its notes split into blocks. The manager reads it to tell the player about a newer version and
// what changed since theirs. The patcher page reads it for the version it patches in.
//
//   node tools/versions_json.mjs --loader-tag v0.7.0 --loader-sha256 HEX --out out/site/versions.json
//   node tools/versions_json.mjs --out versions.json     (no loader: every release)
//
// A release is an annotated tag vX.Y.Z of this repository (docs/RELEASING.md), and the tag's message is its notes:
// the first line is the title, "- " lines are items, a short line ending in ":" is a heading, anything else is a
// paragraph. A line that says only "Beta" marks the release as a beta and is not part of the notes. The date is the
// day the tag was made. Everything comes from Git, so the list does not depend on where the project is hosted.
import { execFileSync } from "node:child_process";
import { writeFileSync } from "node:fs";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const SCHEMA = 1;
const PAGE = "https://bronya0x25.gitlab.io/iBD2ModManager/";
const ROOT = resolve(dirname(fileURLToPath(import.meta.url)), "..");

function args() {
  const a = { loaderTag: "", loaderSha256: "", out: "" };
  const v = process.argv.slice(2);
  for (let i = 0; i < v.length; i++) {
    const k = v[i], next = () => { if (i + 1 >= v.length) die(`${k} needs a value`); return v[++i]; };
    if (k === "--loader-tag") a.loaderTag = next();
    else if (k === "--loader-sha256") a.loaderSha256 = next();
    else if (k === "--out") a.out = next();
    else die(`unknown argument ${k}`);
  }
  if (!a.out) die("--out FILE is required");
  return a;
}

function die(msg) { process.stderr.write(`versions_json: ${msg}\n`); process.exit(2); }

function git(...argv) { return execFileSync("git", ["-C", ROOT, ...argv], { encoding: "utf8", maxBuffer: 64 << 20 }); }

/// The annotated tags of the repository: {tag, date: "2026-11-08", message}. A lightweight tag carries no notes and
/// is not a release.
function annotatedTags() {
  const FIELD = "\x1f", RECORD = "\x1e";
  const out = git("for-each-ref", "refs/tags",
    "--format=%(refname:short)%1f%(objecttype)%1f%(taggerdate:short)%1f%(contents)%1e");
  return out.split(RECORD).map((r) => r.replace(/^\n/, "").split(FIELD))
    .filter((f) => f.length === 4 && f[1] === "tag")
    .map(([tag, , date, message]) => ({ tag, date, message }));
}

/// The message without its "Beta" line, and whether it had one.
export function betaMark(message) {
  const lines = (message || "").replace(/\r\n?/g, "\n").split("\n");
  const rest = lines.filter((l) => !/^beta$/i.test(l.trim()));
  return { beta: rest.length !== lines.length, text: rest.join("\n") };
}

/// "v0.7.0" -> [0, 7, 0]; anything else -> null (only plain version tags become versions).
function parseTag(tag) {
  const m = /^v(\d+)\.(\d+)\.(\d+)$/.exec(tag || "");
  return m ? [Number(m[1]), Number(m[2]), Number(m[3])] : null;
}

function compare(a, b) { for (let i = 0; i < 3; i++) if (a[i] !== b[i]) return a[i] - b[i]; return 0; }

/// The release body as a title and blocks: {kind: "heading" | "item" | "text", text}.
export function parseNotes(body) {
  const lines = (body || "").replace(/\r\n?/g, "\n").split("\n");
  let i = 0;
  while (i < lines.length && !lines[i].trim()) i++;
  const title = i < lines.length ? lines[i++].trim() : "";
  const blocks = [];
  let cur = null;                    // the block that wrapped lines continue
  const flush = () => { if (cur) { cur.text = cur.text.trim(); if (cur.text) blocks.push(cur); cur = null; } };
  for (; i < lines.length; i++) {
    const raw = lines[i], t = raw.trim();
    if (!t) { flush(); continue; }
    const item = /^[-*•]\s+(.*)$/.exec(t);
    if (item) { flush(); cur = { kind: "item", text: item[1] }; continue; }
    if (/^#{1,6}\s+/.test(t)) { flush(); blocks.push({ kind: "heading", text: t.replace(/^#{1,6}\s+/, "").replace(/:$/, "") }); continue; }
    if (!cur && t.endsWith(":") && t.length <= 60 && !/[.!?]\s/.test(t)) { blocks.push({ kind: "heading", text: t.slice(0, -1) }); continue; }
    if (cur && (cur.kind === "text" || /^\s/.test(raw))) { cur.text += " " + t; continue; }
    flush();
    cur = { kind: "text", text: t };
  }
  flush();
  return { title, blocks };
}

function main() {
  const a = args();
  const cap = a.loaderTag ? parseTag(a.loaderTag) : null;
  if (a.loaderTag && !cap) die(`--loader-tag ${a.loaderTag} is not a version tag (vX.Y.Z)`);
  const picked = annotatedTags()
    .map((r) => ({ ...r, v: parseTag(r.tag) }))
    .filter((r) => r.v && (!cap || compare(r.v, cap) <= 0))
    .sort((x, y) => compare(y.v, x.v));
  if (cap && !picked.some((r) => compare(r.v, cap) === 0)) die(`there is no annotated tag ${a.loaderTag}`);
  const versions = picked.map((r) => {
    const { beta, text } = betaMark(r.message);
    const { title, blocks } = parseNotes(text);
    return { version: r.v.join("."), tag: r.tag, date: r.date, prerelease: beta, title, blocks };
  });
  const out = {
    schema: SCHEMA,
    page: PAGE,
    latest: versions.length ? versions[0].version : null,
    loader: a.loaderTag ? { version: cap.join("."), tag: a.loaderTag, file: "libbd2modloader.dylib",
                            sha256: a.loaderSha256 || null } : null,
    versions,
  };
  writeFileSync(a.out, JSON.stringify(out, null, 1) + "\n");
  process.stdout.write(`versions.json: ${versions.length} version(s), latest ${out.latest ?? "none"}` +
                       `${out.loader ? `, loader ${out.loader.version}` : ""}\n`);
}

if (import.meta.url === `file://${process.argv[1]}`) main();
