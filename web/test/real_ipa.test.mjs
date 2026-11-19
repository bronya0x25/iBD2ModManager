// The patcher on a real, decrypted game IPA (BD2IPA_TEST_IPA=/path/to/game.ipa, skipped without it), through the
// command line's patchFile: codesign accepts the executable and finds the memory entitlement, every entry the patch
// does not change is the input's byte for byte, the load command is there once, Info.plist and the tagged icon are
// in, and patching the output again gives the same file. Two outputs of the IPA's size go to $TMPDIR (removed after).

import { describe, test, before, after } from "node:test";
import assert from "node:assert/strict";
import crypto from "node:crypto";
import fs from "node:fs";
import path from "node:path";
import {
  cdWithoutOffset, cli, describeUnless, loaderCounts, note, pngSize, readAll, run, sameBytes, testDylib, testUnless, tmpdir, which,
  withArchive,
} from "./helpers.mjs";
import { patchFile } from "../bd2ipa.mjs";
import * as lib from "../lib/bd2ipa.js";
import { readEntitlements, readIdentifier } from "../lib/machosign.js";
import { loads } from "../lib/plist.js";

const IPA = process.env.BD2IPA_TEST_IPA || "";
const NO_IPA = !IPA ? "set BD2IPA_TEST_IPA to a decrypted game IPA" : fs.existsSync(IPA) ? null : `not found: ${IPA}`;
const NOW = [2025, 5, 6, 7, 8, 10];

function sha256(file) {
  return new Promise((resolve, reject) => {
    const h = crypto.createHash("sha256");
    fs.createReadStream(file).on("data", (d) => h.update(d)).on("end", () => resolve(h.digest("hex"))).on("error", reject);
  });
}

describeUnless(NO_IPA, "the game's IPA", () => {
  let tmp, out, result, app, exeName, contents;
  const dylib = testDylib();

  before(async () => {
    tmp = tmpdir();
    out = path.join(tmp, "game-ibd2mm.ipa");
    const t = performance.now();
    result = await patchFile(IPA, out, dylib.data, { now: NOW });
    note(`patched ${(fs.statSync(IPA).size / 1e6).toFixed(0)} MB in ${((performance.now() - t) / 1000).toFixed(2)} s`);
    app = await withArchive(out, async (z) => lib.findApp(z.names));
    exeName = app + loads(await withArchive(out, (z) => z.read(app + "Info.plist"))).get("CFBundleExecutable");
    contents = await withArchive(out, async (z) => {
      const want = [app + "Info.plist", exeName, app + "Frameworks/" + lib.DYLIB_NAME, ...lib.ICON_FILES.map(([f]) => app + f)];
      return new Map(await Promise.all(want.map(async (n) => [n, await z.read(n)])));
    });
  });
  after(() => fs.rmSync(tmp, { recursive: true, force: true }));

  test("the executable: the load command once, signed with the memory entitlement", () => {
    const exe = contents.get(exeName);
    assert.ok(loaderCounts(exe).length >= 1);
    assert.ok(loaderCounts(exe).every((n) => n === 1), String(loaderCounts(exe)));
    assert.equal(readEntitlements(exe).get(lib.MEMORY_ENTITLEMENT), true);
    assert.equal(readIdentifier(exe), loads(contents.get(app + "Info.plist")).get("CFBundleIdentifier"));
    assert.deepEqual(result.report.statuses, loaderCounts(exe).map(() => "inserted"));
  });

  testUnless(which("codesign") ? null : "no codesign", "codesign accepts it and reads the entitlement back", () => {
    const file = path.join(tmp, "exe");
    fs.writeFileSync(file, contents.get(exeName));
    const v = run("codesign", ["-v", file]);
    assert.equal(v.status, 0, v.stderr);
    const d = run("codesign", ["-d", "--entitlements", "-", "--xml", file], { binary: true });
    const i = d.stdout.indexOf("<?xml");
    assert.ok(i >= 0, String(d.stderr));
    assert.equal(loads(new Uint8Array(d.stdout.subarray(i))).get(lib.MEMORY_ENTITLEMENT), true);
  });

  test("Info.plist and the tagged icon", () => {
    const pl = loads(contents.get(app + "Info.plist"));
    for (const k of lib.PLIST_KEYS) assert.equal(pl.get(k), true, k);
    for (const [key, bases] of lib.ICON_BASES) {
      if (key !== "CFBundleIcons" && !pl.has(key)) continue;
      assert.deepEqual(pl.get(key).get("CFBundlePrimaryIcon"), new Map([["CFBundleIconFiles", bases]]), key);
    }
    assert.ok(!pl.has("CFBundleIconName"));
    const docTypes = pl.get("CFBundleDocumentTypes").filter((d) => d.get("CFBundleTypeName") === "Mod archive");
    assert.equal(docTypes.length, 1);
    const imported = pl.get("UTImportedTypeDeclarations").map((d) => d.get("UTTypeIdentifier"));
    for (const t of ["org.7-zip.7z-archive", "com.rarlab.rar-archive"]) assert.ok(imported.includes(t), t);
    for (const [f, px] of lib.ICON_FILES) assert.deepEqual(pngSize(contents.get(app + f)), [px, px], f);
    sameBytes(contents.get(app + "Frameworks/" + lib.DYLIB_NAME), dylib.data, "dylib");
  });

  test("every entry the patch leaves alone is the input's, byte for byte", async () => {
    let same = 0, total = 0;
    await withArchive(IPA, (s) => withArchive(out, async (z) => {
      total = s.infos.length;
      const outCd = new Map(z.infos.map((zi, i) => [zi.filename, i]));
      const changed = new Set([exeName, app + "Info.plist", app + "Frameworks/" + lib.DYLIB_NAME]);
      for (let i = 0; i < s.infos.length; i++) {
        const n = s.infos[i].filename;
        if (changed.has(n) || lib.isSignatureFile(n, app) || lib.isIconFile(n, app)) {
          if (lib.isSignatureFile(n, app)) assert.ok(!outCd.has(n), `${n} is dropped`);
          continue;
        }
        const j = outCd.get(n);
        assert.ok(j !== undefined, `${n} is in the output`);
        sameBytes(await z.raw(j), await s.raw(i), n);   // local header, data and data descriptor
        assert.equal(cdWithoutOffset(z.rawCd[j]), cdWithoutOffset(s.rawCd[i]), `${n}: central record`);
        same++;
      }
    }));
    note(`${same} of the input's ${total} entries identical`);
    assert.ok(same > 100 && same > total / 2);   // most of the package, whatever its size (2.39.10 has 223 entries, 2.38.11 had 2080)
  });

  test("every entry reads back (CRC), and --info sees the patch", async () => {
    const all = await readAll(out);
    assert.equal(all.size, new Set(all.keys()).size);
    const info = cli([out, "--info"]);
    assert.equal(info.status, 0, info.stderr);
    assert.match(info.stdout, /loader LC=yes/);
    assert.doesNotMatch(info.stdout, /loader LC=no/);
    assert.match(info.stdout, /^tagged app icon: yes$/m);
    assert.match(info.stdout, /^signature files: 0$/m);
  });

  test("patching the output again gives the same file", async () => {
    const again = path.join(tmp, "game-again.ipa");
    const r = await patchFile(out, again, dylib.data, { now: NOW });
    assert.ok(r.report.statuses.every((s) => s === "already present"), String(r.report.statuses));
    assert.deepEqual(r.report.changedKeys, []);
    assert.deepEqual(r.report.stripped, []);
    assert.equal(await sha256(again), await sha256(out));
    fs.rmSync(again);
  });
});
