// The patcher (lib/bd2ipa.js through the command line's patchFile, and bd2ipa.mjs itself) on IPAs built here, the
// former tools/test_bd2ipa.py. On macOS, unzip, ditto, otool, lipo, codesign and compression_tool check the results
// when they are there. Environment variables: helpers.mjs.
//
//   node --test web/test/        or        bun test web/test/

import { describe, test, before, after } from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import zlib from "node:zlib";
import {
  APP, EXE_NAME, ICON_PLIST, cli, gameEntries, gameExecutable, gamePlist, loadCommands,
  loaderCounts, makePng, note, openArchiveEntries, pngSize, readAll, run, sameBytes, testDylib, testUnless, tmpdir,
  which, withArchive, withLoader, writeZip,
} from "./helpers.mjs";
import { FileSource, loadFont, patchFile } from "../bd2ipa.mjs";
import * as lib from "../lib/bd2ipa.js";
import { IpaError } from "../lib/errors.js";
import { FAT_MAGIC, LC_BUILD_VERSION, LC_ENCRYPTION_INFO, LC_ENCRYPTION_INFO_64, PLATFORM_MACCATALYST, insertDylib,
  patchExecutable } from "../lib/macho.js";
import { readEntitlements } from "../lib/machosign.js";
import { dumps, isBinary, loads } from "../lib/plist.js";
import { openZip } from "../lib/zip.js";
import { readPng, writePng, taggedIcons } from "../lib/icon.js";
import { CarError, largest } from "../lib/assetcar.js";
import { LzfseError, decompress } from "../lib/lzfse.js";
import { crc32, utf8 } from "../lib/bytes.js";

const { DYLIB_NAME, ICON_BASES, ICON_FILES, LOAD_PATH, MEMORY_ENTITLEMENT, PLIST_KEYS } = lib;
const GAME = await gameExecutable();
const DYLIB = testDylib();
const MAC = process.platform === "darwin";

// The game's asset catalog: BD2IPA_TEST_CAR, else the one in BD2IPA_TEST_IPA
async function gameCar() {
  if (process.env.BD2IPA_TEST_CAR) return new Uint8Array(fs.readFileSync(process.env.BD2IPA_TEST_CAR));
  if (process.env.BD2IPA_TEST_IPA) {
    const [car] = (await openArchiveEntries(process.env.BD2IPA_TEST_IPA, (n) => /^Payload\/[^/]+\.app\/Assets\.car$/.test(n))).values();
    return car || null;
  }
  return null;
}
const CAR = await gameCar();

describe("patching", () => {
  let tmp, exe, dylibPath;

  before(() => {
    tmp = tmpdir();
    exe = GAME.exe;
    dylibPath = DYLIB.path || path.join(tmp, "stub.dylib");
    if (!DYLIB.path) fs.writeFileSync(dylibPath, DYLIB.data);
    note(`executable: ${GAME.real ? "the game's" : "generated"} (${exe.length} bytes), dylib: ${DYLIB.path || "generated"}`);
  });
  after(() => fs.rmSync(tmp, { recursive: true, force: true }));

  const at = (name) => path.join(tmp, name);
  const makeIpa = (name, entries = gameEntries(exe), opts = {}) => writeZip(at(name), entries, opts);

  // patchFile without the signing step by default, so the executable can be compared byte for byte with the load
  // command written out (the command line test covers the signing step)
  async function patch(ipa, outName, options = {}) {
    const out = at(outName);
    await patchFile(ipa, out, DYLIB.data, { memoryEntitlement: false, ...options });
    return out;
  }

  async function unzipTest(ipa) {
    if (!which("unzip")) return;
    const r = run("unzip", ["-tq", ipa]);
    assert.equal(r.status, 0, r.stdout + r.stderr);
  }

  // The output against its input: every entry reads back (CRC), no duplicates, the executable loads the loader once and
  // is otherwise unchanged, the dylib, Info.plist and tagged icon are in, the signature files are gone, and every other
  // entry is the input's, byte for byte (local header and data) with the same metadata.
  async function checkOutput(srcIpa, outIpa, { binaryPlist = true, srcExe = exe } = {}) {
    const contents = await readAll(outIpa);
    return withArchive(outIpa, async (z) => {
      const names = z.names;
      assert.equal(new Set(names).size, names.length, "no duplicate entries");
      const newExe = contents.get(EXE_NAME);
      assert.deepEqual(loaderCounts(newExe), [1]);
      sameBytes(newExe, withLoader(srcExe), "executable");
      assert.equal(z.info(EXE_NAME).externalAttr >>> 16, 0o100755);
      const dn = APP + "Frameworks/" + DYLIB_NAME;
      sameBytes(contents.get(dn), DYLIB.data, "dylib");
      assert.equal(z.info(dn).externalAttr >>> 16, 0o100755);
      const raw = contents.get(APP + "Info.plist");
      assert.equal(isBinary(raw), binaryPlist);
      const pl = loads(raw);
      for (const k of PLIST_KEYS) assert.equal(pl.get(k), true, k);
      assert.equal(pl.get("CFBundleIdentifier"), "com.neowizgames.game.browndust2ios");
      // the tagged icon is the app's icon: its files, and no asset-catalog name left
      for (const [f, px] of ICON_FILES) assert.deepEqual(pngSize(contents.get(APP + f)), [px, px], f);
      for (const [key, bases] of ICON_BASES) {
        assert.deepEqual(pl.get(key).get("CFBundlePrimaryIcon"), new Map([["CFBundleIconFiles", bases]]), key);
      }
      assert.ok(!pl.has("CFBundleIconName"));
      // signature files gone, the framework's own seal kept
      for (const gone of ["_CodeSignature/", "_CodeSignature/CodeResources", "embedded.mobileprovision", "SC_Info/",
        "SC_Info/BrownDustII.sinf"]) assert.ok(!names.includes(APP + gone), gone);
      assert.ok(names.includes(APP + "Frameworks/UnityFramework.framework/_CodeSignature/CodeResources"));
      // every other entry: the same bytes and metadata
      await withArchive(srcIpa, async (s) => {
        for (let i = 0; i < s.infos.length; i++) {
          const zi = s.infos[i], n = zi.filename;
          if (n === EXE_NAME || n === APP + "Info.plist" || n === dn || lib.isSignatureFile(n, APP)) continue;
          const o = z.info(n);
          assert.ok(o, n);
          sameBytes(contents.get(n), await s.read(n), n);
          for (const attr of ["externalAttr", "dateTime", "compressType", "CRC", "compressSize", "flagBits"]) {
            assert.deepEqual(o[attr], zi[attr], `${n}.${attr}`);
          }
          sameBytes(await z.raw(z.infos.indexOf(o)), await s.raw(i), `${n} (raw)`);
        }
      });
      return names;
    });
  }

  test("thin executable", async () => {
    const src = makeIpa("thin.ipa");
    const out = await patch(src, "thin-out.ipa");
    const names = await checkOutput(src, out);
    await unzipTest(out);
    // the untouched entries keep their order
    const kept = (await withArchive(src, async (s) => s.names)).filter((n) => !lib.isSignatureFile(n, APP));
    assert.deepEqual(names.filter((n) => kept.includes(n)), kept);
  });

  testUnless(which("ditto") && which("otool") ? null : "no ditto and otool", "extracted with ditto, read with otool", async () => {
    const out = await patch(makeIpa("x.ipa"), "x-out.ipa");
    const d = at("x-extracted");
    assert.equal(run("ditto", ["-x", "-k", out, d]).status, 0);
    const exePath = path.join(d, EXE_NAME);
    fs.accessSync(exePath, fs.constants.X_OK);
    const libs = run("otool", ["-L", exePath]);
    assert.equal(libs.status, 0, libs.stderr);
    assert.ok(libs.stdout.includes(LOAD_PATH), libs.stdout);
    assert.ok(fs.statSync(path.join(d, APP, "Frameworks", DYLIB_NAME)).isFile());
    assert.ok(!fs.existsSync(path.join(d, APP, "_CodeSignature")));
  });

  test("a second run changes nothing", async () => {
    const once = await patch(makeIpa("idem.ipa"), "idem-1.ipa");
    const r = await patchFile(once, at("idem-2.ipa"), DYLIB.data, { memoryEntitlement: false });
    assert.deepEqual(r.report.statuses, ["already present"]);
    assert.deepEqual(r.report.changedKeys, []);
    const a = await readAll(once), b = await readAll(at("idem-2.ipa"));
    assert.deepEqual([...b.keys()], [...a.keys()]);
    for (const [n, data] of a) sameBytes(b.get(n), data, n);
    await unzipTest(at("idem-2.ipa"));
  });

  test("data descriptors and an XML Info.plist", async () => {
    const src = makeIpa("dd.ipa", gameEntries(exe, { plist: gamePlist({ binary: false }) }), { dataDescriptors: true });
    await withArchive(src, async (z) => assert.ok(z.infos.every((zi) => zi.flagBits & 0x08), "the fixture uses data descriptors"));
    const out = await patch(src, "dd-out.ipa");
    await checkOutput(src, out, { binaryPlist: false });
    await unzipTest(out);
  });

  test("zip64 records, written and read back", async () => {
    // zip64 offsets and end records forced on a small archive, then that output patched again (zip64 input records)
    const src = makeIpa("z64.ipa");
    const out = await patch(src, "z64-out.ipa", { zip64Limit: 4096 });
    await checkOutput(src, out);
    await unzipTest(out);
    const sig = Buffer.alloc(4); sig.writeUInt32LE(0x06064b50);
    assert.ok(fs.readFileSync(out).includes(sig), "a zip64 end record");
    const again = await patch(out, "z64-again.ipa");
    const contents = await readAll(again);
    assert.deepEqual(loaderCounts(contents.get(EXE_NAME)), [1]);
    await unzipTest(again);
  });

  test("fat executable", async () => {
    // the thin executable in a one-slice fat file, at 2^14 as lipo puts it
    const off = 1 << 14;
    const fat = Buffer.alloc(off + exe.length);
    fat.writeUInt32BE(FAT_MAGIC, 0); fat.writeUInt32BE(1, 4);
    fat.writeUInt32BE(0x0100000c, 8); fat.writeUInt32BE(0, 12); fat.writeUInt32BE(off, 16); fat.writeUInt32BE(exe.length, 20);
    fat.writeUInt32BE(14, 24);
    Buffer.from(exe).copy(fat, off);
    const out = await patch(makeIpa("fat.ipa", gameEntries(new Uint8Array(fat))), "fat-out.ipa");
    const [newExe] = (await openArchiveEntries(out, (n) => n === EXE_NAME)).values();
    sameBytes(newExe.subarray(0, off), fat.subarray(0, off), "fat header");
    sameBytes(newExe.subarray(off), withLoader(exe), "slice");
    if (which("lipo")) {
      fs.writeFileSync(at("fat-exe"), newExe);
      assert.match(run("lipo", ["-info", at("fat-exe")]).stdout, /arm64/);
    }
  });

  test("an encrypted executable is refused, and nothing is written", async () => {
    const img = Buffer.from(exe);
    const enc = loadCommands(img).find(([, cmd]) => cmd === LC_ENCRYPTION_INFO || cmd === LC_ENCRYPTION_INFO_64);
    assert.ok(enc, "the executable has an LC_ENCRYPTION_INFO");
    img.writeUInt32LE(1, enc[0] + 16);
    const out = at("enc-out.ipa");
    await assert.rejects(patchFile(makeIpa("enc.ipa", gameEntries(new Uint8Array(img))), out, DYLIB.data),
      (e) => e instanceof IpaError && /FairPlay/.test(e.message));
    assert.ok(!fs.existsSync(out));
    assert.ok(!fs.existsSync(out + ".bd2ipa.tmp"));
  });

  test("a dylib for another platform is refused", async () => {
    const img = Buffer.from(DYLIB.data);
    for (const [off, cmd] of loadCommands(img)) if (cmd === LC_BUILD_VERSION) img.writeUInt32LE(PLATFORM_MACCATALYST, off + 8);
    await assert.rejects(patchFile(makeIpa("plat.ipa"), at("plat-out.ipa"), new Uint8Array(img)),
      (e) => e instanceof IpaError && /Mac Catalyst/.test(e.message));
  });

  test("an IPA without an app is refused", async () => {
    const src = makeIpa("noapp.ipa", [["Payload/", new Uint8Array(0), 0o40755, "stored"], ["readme.txt", "x", 0o100644, "stored"]]);
    await assert.rejects(patchFile(src, at("noapp-out.ipa"), DYLIB.data),
      (e) => e instanceof IpaError && e.message.includes("Payload/<App>.app"));
  });

  test("the tagged icon", async () => {
    // the game's icon stays in the bundle, a second run draws the tag from the game's icon again and replaces the
    // files (no duplicates), and an app without an icon is not patched
    const src = makeIpa("icon.ipa");
    const out = await patch(src, "icon-out.ipa");
    const names = await checkOutput(src, out);
    assert.ok(names.includes(APP + "AppIcon60x60@2x.png"), "the game's own icon file stays");
    const inspect = async (f) => { const s = await FileSource.open(f); try { return await lib.inspectIpa(s); } finally { await s.close(); } };
    assert.equal((await inspect(out)).hasIcon, true);
    assert.equal((await inspect(src)).hasIcon, false);
    const r = await patchFile(out, at("icon-again.ipa"), DYLIB.data, { memoryEntitlement: false });
    assert.ok(r.report.iconSource.includes("AppIcon60x60@2x.png"), "drawn from the game's icon, not the tagged one");
    const names2 = await withArchive(at("icon-again.ipa"), async (z) => z.names);
    assert.equal(new Set(names2).size, names2.length);
    assert.deepEqual(names2.filter((n) => lib.isIconFile(n, APP)).sort(), ICON_FILES.map(([f]) => APP + f).sort());
    const bare = makeIpa("noicon.ipa", gameEntries(exe, { icon: false }));
    await assert.rejects(patch(bare, "noicon-out.ipa"), IpaError);
    assert.ok(!fs.existsSync(at("noicon-out.ipa")), "nothing written without the icon");
  });

  describe("non-ASCII app folder", () => {
    // Payload/브라운.app/. Without the UTF-8 flag the names carry the raw UTF-8 bytes but not flag 0x800 (Info-ZIP,
    // 7-Zip, dumpers), so a reader decodes them as cp437. One encoding for the whole archive, like the tools that write
    // it (the fixture's non-ASCII file is left out).
    const appU = "브라운";
    const prefix = Buffer.from(`Payload/${appU}.app/`);

    function nonAsciiIpa(name, utf8Flag) {
      const entries = gameEntries(exe).filter(([n]) => /^[\x00-\x7f]*$/.test(n)).map(([n, d, m, c]) => {
        const renamed = n.replace(APP, `Payload/${appU}.app/`);
        return [renamed, d, m, c, utf8Flag || renamed === n ? {} : { rawName: utf8.encode(renamed) }];
      });
      return makeIpa(name, entries);
    }

    async function checkSingleApp(src, out, utf8Flag) {
      await withArchive(src, async (z) => {
        const flags = new Set(z.infos.filter((zi) => zi.filename.startsWith("Payload/") && zi.filename !== "Payload/").map((zi) => zi.flagBits & 0x800));
        assert.deepEqual([...flags], [utf8Flag ? 0x800 : 0]);
      });
      await readAll(out);
      const names = await withArchive(out, async (z) => z.rawCd.map((r) => Buffer.from(r.subarray(46, 46 + Buffer.from(r).readUInt16LE(28)))));
      const payload = names.filter((n) => n.subarray(0, 8).toString() === "Payload/" && n.length > 8);
      assert.ok(payload.length);
      for (const n of payload) assert.ok(n.subarray(0, prefix.length).equals(prefix), `${n} is outside ${prefix}`);
      assert.ok(names.some((n) => n.equals(Buffer.concat([prefix, Buffer.from("Frameworks/" + DYLIB_NAME)]))));
      if (which("ditto")) {
        const d = out + "-x";
        assert.equal(run("ditto", ["-x", "-k", out, d]).status, 0);
        const apps = fs.readdirSync(path.join(d, "Payload")).filter((a) => a.endsWith(".app"));
        assert.equal(apps.length, 1, apps.join(", "));
        const app = path.join(d, "Payload", apps[0]);
        assert.ok(fs.statSync(path.join(app, "Frameworks", DYLIB_NAME)).isFile());
        assert.ok(fs.statSync(path.join(app, "Info.plist")).isFile());
        assert.deepEqual(loaderCounts(new Uint8Array(fs.readFileSync(path.join(app, "BrownDustII")))), [1]);
      }
    }

    test("names without the UTF-8 flag", async () => {
      const src = nonAsciiIpa("cp437.ipa", false);
      await checkSingleApp(src, await patch(src, "cp437-out.ipa"), false);
    });

    test("names with the UTF-8 flag", async () => {
      const src = nonAsciiIpa("utf8.ipa", true);
      await checkSingleApp(src, await patch(src, "utf8-out.ipa"), true);
    });
  });

  test("a bad fat header is an error", () => {
    const fat = Buffer.alloc(72);
    fat.writeUInt32BE(FAT_MAGIC, 0); fat.writeUInt32BE(1000, 4);
    assert.throws(() => patchExecutable(new Uint8Array(fat), LOAD_PATH), (e) => e instanceof IpaError && /fat header/.test(e.message));
  });

  test("a dylib that needs non-OS libraries is refused", async () => {
    const [bad, status] = insertDylib(DYLIB.data, "@rpath/libnotshipped.dylib");
    assert.equal(status, "inserted");
    await assert.rejects(patchFile(makeIpa("dep.ipa"), at("dep-out.ipa"), bad), (e) => e instanceof IpaError && /non-OS/.test(e.message));
  });

  describe("command line", () => {
    test("help, and bad arguments", () => {
      const h = cli(["--help"]);
      assert.equal(h.status, 0);
      assert.match(h.stdout, /^usage: bd2ipa\.mjs /);
      assert.match(h.stdout, /-ibd2mm\.ipa/);
      for (const args of [[], ["--bogus", "x.ipa"], ["a.ipa", "b.ipa"], ["-o"]]) {
        const r = cli(args);
        assert.equal(r.status, 2, args.join(" "));
        assert.match(r.stderr, /^usage: bd2ipa\.mjs .*\nbd2ipa\.mjs: error: /s, r.stderr);
        assert.equal(r.stdout, "");
      }
    });

    test("--info, a patch into the current folder, the entitlement, and a missing dylib", async () => {
      const src = makeIpa("cli.ipa");
      fs.writeFileSync(at("cli.dylib"), DYLIB.data);
      const info = cli([src, "--info"]);
      assert.equal(info.status, 0, info.stderr);
      assert.match(info.stdout, /^app: {9}Payload\/BrownDustII\.app\/$/m);
      assert.match(info.stdout, /slice 0: iOS, cryptid=0, loader LC=no/);
      assert.match(info.stdout, /^tagged app icon: no$/m);
      assert.match(info.stdout, /^UIFileSharingEnabled: None$/m);
      // without -o the output goes into the current folder: a separate one inside the temporary folder
      const runDir = at("cli-cwd");
      fs.mkdirSync(runDir);
      const r = cli([src, "--dylib", at("cli.dylib")], { cwd: runDir });
      assert.equal(r.status, 0, r.stderr);
      const out = path.join(runDir, "cli-ibd2mm.ipa");
      assert.ok(fs.existsSync(out));
      assert.ok(!fs.existsSync(at("cli-ibd2mm.ipa")), "never written next to the input");
      assert.match(r.stdout, /^wrote: {6}\S*[\\/]cli-cwd[\\/]cli-ibd2mm\.ipa {2}/m);
      assert.match(r.stdout, /^entitlements: com\.apple\.developer\.kernel\.increased-memory-limit = true added\./m);
      assert.ok(!r.stdout.includes(";") && !r.stderr.includes(";"), "no semicolons in what it prints");
      const [newExe] = (await openArchiveEntries(out, (n) => n === EXE_NAME)).values();
      assert.deepEqual(loaderCounts(newExe), [1]);
      assert.equal(readEntitlements(newExe).get(MEMORY_ENTITLEMENT), true);
      if (which("codesign") && GAME.real) {
        // Apple's tool accepts the signature and reads the entitlement back (the generated executable is not a
        // program codesign accepts: the real one, from BD2IPA_TEST_EXE or BD2IPA_TEST_IPA, is checked)
        fs.writeFileSync(at("cli-exe"), newExe);
        const v = run("codesign", ["-v", at("cli-exe")]);
        assert.equal(v.status, 0, v.stderr);
        const d = run("codesign", ["-d", "--entitlements", "-", "--xml", at("cli-exe")], { binary: true });
        const i = d.stdout.indexOf("<?xml");
        assert.ok(i >= 0, String(d.stderr));
        assert.equal(loads(new Uint8Array(d.stdout.subarray(i))).get(MEMORY_ENTITLEMENT), true);
      }
      const after = cli([out, "--info"]);
      assert.match(after.stdout, /loader LC=yes/);
      assert.match(after.stdout, /^dylib in Frameworks: yes$/m);
      assert.match(after.stdout, /^tagged app icon: yes$/m);
      assert.match(after.stdout, /^UIFileSharingEnabled: True$/m);
      assert.match(after.stdout, /^signature files: 0$/m);
      const missing = cli([src, "-o", at("cli-x.ipa"), "--dylib", at("missing.dylib")]);
      assert.equal(missing.status, 1);
      assert.match(missing.stderr, /^bd2ipa: error: dylib not found: /);
      assert.ok(!fs.existsSync(at("cli-x.ipa")));
      const same = cli([src, "-o", src, "--dylib", at("cli.dylib")]);
      assert.equal(same.status, 1);
      assert.match(same.stderr, /^bd2ipa: error: output must differ from the input/);
    });

    test("a truncated executable is a clean error", () => {
      const src = makeIpa("trunc.ipa", gameEntries(exe.subarray(0, 200)));
      fs.writeFileSync(at("trunc.dylib"), DYLIB.data);
      const r = cli([src, "-o", at("trunc-out.ipa"), "--dylib", at("trunc.dylib")]);
      assert.equal(r.status, 1);
      assert.match(r.stderr, /^bd2ipa: error: /);
      assert.ok(!r.stderr.includes("    at "), "no stack trace");
      assert.ok(!fs.existsSync(at("trunc-out.ipa")));
      assert.ok(!fs.existsSync(at("trunc-out.ipa.bd2ipa.tmp")));
    });

    test("not a zip, and no such file", () => {
      fs.writeFileSync(at("plain.txt"), "not a zip");
      const r = cli([at("plain.txt"), "--info"]);
      assert.equal(r.status, 1);
      assert.equal(r.stderr, "bd2ipa: error: File is not a zip file\n");
      const n = cli([at("nothing.ipa"), "--info"]);
      assert.equal(n.status, 1);
      assert.match(n.stderr, /^bd2ipa: error: .*nothing\.ipa/);
    });
  });
});

// ------------------------------------------------------------------------------- the tagged icon on its own ---
describe("icon", () => {
  test("Info.plist makes the tagged icon the app's icon", () => {
    const pl = ICON_PLIST();
    pl.set("CFBundleExecutable", "X").set("CFBundleIconName", "AppIcon");
    pl.get("CFBundleIcons").set("CFBundleAlternateIcons", new Map([["Gold", new Map([["CFBundleIconFiles", ["Gold"]]])]]));
    const [raw, out, changed] = lib.updatePlist(dumps(pl, { binary: true }), true);
    assert.ok(isBinary(raw));
    for (const [key, bases] of ICON_BASES) {
      assert.ok(changed.includes(key), key);
      assert.deepEqual(out.get(key).get("CFBundlePrimaryIcon"), new Map([["CFBundleIconFiles", bases]]));
    }
    assert.ok(!out.has("CFBundleIconName"));
    assert.ok(out.get("CFBundleIcons").get("CFBundleAlternateIcons").has("Gold"), "the app's alternate icons stay");
    const [, , changed2] = lib.updatePlist(raw, true);
    assert.deepEqual(changed2.filter((k) => ICON_BASES.some(([b]) => b === k) || k === "CFBundleIconName"), [], "a second run changes nothing");
    const [, plain, changed3] = lib.updatePlist(dumps(pl), false);
    assert.deepEqual(plain.get("CFBundleIcons").get("CFBundlePrimaryIcon"), ICON_PLIST().get("CFBundleIcons").get("CFBundlePrimaryIcon"));
    assert.deepEqual(changed3.filter((k) => ICON_BASES.some(([b]) => b === k)), []);
  });

  test("Info.plist without icon keys", () => {
    const [, out] = lib.updatePlist(dumps(new Map([["CFBundleExecutable", "X"]])), true);
    assert.deepEqual(out.get("CFBundleIcons").get("CFBundlePrimaryIcon"), new Map([["CFBundleIconFiles", ICON_BASES[0][1]]]));
    assert.ok(!out.has("CFBundleIcons~ipad"), "an iPhone-only app gets no iPad key");
  });

  test("icon file names", () => {
    const app = "Payload/X.app/";
    assert.equal(lib.isIconFile(app + "BD2MLIcon60x60@3x.png", app), true);
    assert.equal(lib.isIconFile(app + "AppIcon60x60@2x.png", app), false);
    assert.equal(lib.isIconFile(app + "Data/BD2MLIcon60x60@3x.png", app), false);
    assert.equal(lib.isIconFile("Payload/Y.app/BD2MLIcon60x60@3x.png", app), false);
    assert.deepEqual(lib.primaryIcon(ICON_PLIST()), ["AppIcon", ["AppIcon60x60", "AppIcon76x76"]]);
    assert.deepEqual(lib.primaryIcon(new Map()), ["AppIcon", ["AppIcon"]]);
    const [, patched] = lib.updatePlist(dumps(ICON_PLIST()), true);
    assert.deepEqual(lib.primaryIcon(patched), ["AppIcon", ["AppIcon"]], "an already patched IPA: Xcode's name");
  });

  test("drawn from the largest PNG of the app's icon", async () => {
    const tmp = tmpdir();
    try {
      const app = "Payload/X.app/";
      const pl = ICON_PLIST(); pl.set("CFBundleExecutable", "X");
      const ipa = writeZip(path.join(tmp, "t.ipa"), [
        [app + "Info.plist", dumps(pl), 0o100644, "stored"],
        [app + "AppIcon60x60@2x.png", makePng(120), 0o100644, "stored"],
        [app + "AppIcon76x76@2x~ipad.png", makePng(152, [200, 60, 40]), 0o100644, "stored"],
        [app + "BD2MLIcon60x60@3x.png", makePng(400), 0o100644, "stored"],   // an earlier run's: never a source
        [app + "Unrelated.png", makePng(512), 0o100644, "stored"],           // not the app's icon
      ]);
      const render = async (file, plist) => {
        const src = await FileSource.open(file);
        try {
          const zip = await openZip(src);
          return await lib.renderIcons(src, zip, zip.names, app, plist, loadFont);
        } finally {
          await src.close();
        }
      };
      const [files, source] = await render(ipa, ICON_PLIST());
      assert.ok(source.includes("AppIcon76x76@2x~ipad.png"), source);
      assert.ok(source.includes("152x152"), source);
      assert.deepEqual([...files.keys()].sort(), ICON_FILES.map(([f]) => f).sort());
      for (const [f, px] of ICON_FILES) assert.deepEqual(pngSize(files.get(f)), [px, px], f);
      writeZip(ipa, [[app + "Info.plist", dumps(new Map([["CFBundleExecutable", "X"]])), 0o100644, "stored"]]);
      await assert.rejects(render(ipa, new Map()), IpaError);
    } finally {
      fs.rmSync(tmp, { recursive: true, force: true });
    }
  });

  test("PNG round trip, and Apple's CgBI form", async () => {
    // writePng -> readPng, and CgBI (raw deflate, premultiplied BGRA) as the loose icons of an app use it
    const w = 7, h = 5;
    const rgb = new Uint8Array(w * h * 3);
    for (let y = 0, i = 0; y < h; y++) for (let x = 0; x < w; x++) for (let c = 0; c < 3; c++) rgb[i++] = (x * 30 + y) & 255;
    const [rw, rh, rgba] = await readPng(await writePng(w, h, rgb));
    assert.deepEqual([rw, rh], [w, h]);
    sameBytes(Uint8Array.from(rgba.filter((_, i) => i % 4 !== 3)), rgb, "pixels");
    // a 2x1 CgBI PNG: premultiplied BGRA (half-transparent red, opaque blue)
    const idat = zlib.deflateRawSync(Buffer.from([0, 0, 0, 128, 128, 255, 0, 0, 255]), { level: 9 });
    const chunk = (t, d) => {
      const head = Buffer.alloc(8); head.writeUInt32BE(d.length, 0); head.write(t, 4, "latin1");
      const crc = Buffer.alloc(4); crc.writeUInt32BE(crc32(Buffer.concat([Buffer.from(t, "latin1"), d])), 0);
      return Buffer.concat([head, d, crc]);
    };
    const ihdr = Buffer.alloc(13); ihdr.writeUInt32BE(2, 0); ihdr.writeUInt32BE(1, 4); ihdr[8] = 8; ihdr[9] = 6;
    const png = Buffer.concat([Buffer.from("89504e470d0a1a0a", "hex"), chunk("CgBI", Buffer.from("50002006", "hex")),
      chunk("IHDR", ihdr), chunk("IDAT", idat), chunk("IEND", Buffer.alloc(0))]);
    const [pw, ph, px] = await readPng(new Uint8Array(png));
    assert.deepEqual([pw, ph, [...px]], [2, 1, [255, 0, 0, 128, 0, 0, 255, 255]]);
  });

  const COMPRESSION_TOOL = MAC && which("compression_tool");
  testUnless(COMPRESSION_TOOL ? null : "no compression_tool (macOS only)", "LZFSE against the system's encoder", () => {
    // text, random and repetitive data, encoded by compression_tool (libcompression)
    const tmp = tmpdir();
    try {
      let seed = 7;
      const rnd = () => ((seed = (seed * 1103515245 + 12345) >>> 0) >>> 16) & 0xff;
      const words = ["mod", "spine", "atlas", "the"];
      const cases = [new Uint8Array(0), Uint8Array.from({ length: 70000 }, rnd),
        utf8.encode("abcabcabd".repeat(40000).slice(0, 300000)),
        utf8.encode(Array.from({ length: 60000 }, () => words[rnd() & 3]).join(" "))];
      cases.forEach((data, i) => {
        const inp = path.join(tmp, `in${i}`), outp = path.join(tmp, `out${i}`);
        fs.writeFileSync(inp, data);
        const r = run(COMPRESSION_TOOL, ["-encode", "-a", "lzfse", "-i", inp, "-o", outp]);
        assert.equal(r.status, 0, r.stderr);
        let enc = new Uint8Array(fs.readFileSync(outp));
        if (!enc.length) enc = utf8.encode("bvx$");
        sameBytes(decompress(enc), data, `case ${i}`);
      });
      assert.throws(() => decompress(new Uint8Array([...utf8.encode("bvx2"), ...new Uint8Array(40)])), LzfseError);
    } finally {
      fs.rmSync(tmp, { recursive: true, force: true });
    }
  });

  testUnless(CAR ? null : "set BD2IPA_TEST_CAR or BD2IPA_TEST_IPA", "the full-size icon from the game's Assets.car", async () => {
    const [w, h, px, name] = await largest(CAR, "AppIcon");
    assert.deepEqual([w, h], [1024, 1024], name);
    assert.equal(px.length, w * h * 4);
    const [files, source] = await taggedIcons(CAR, [], ICON_FILES, { loadFont });
    assert.ok(source.includes("Assets.car AppIcon 1024x1024"), source);
    for (const [f, side] of ICON_FILES) assert.deepEqual(pngSize(files.get(f)), [side, side], f);
    await assert.rejects(largest(CAR, "NoSuchAsset"), CarError);
  });
});

describe("output name", () => {
  test("the -ibd2mm suffix", () => {
    assert.equal(lib.outputName("BD2.ipa"), "BD2-ibd2mm.ipa");
    assert.equal(lib.outputName("/x/y/game.v2.ipa"), "game.v2-ibd2mm.ipa");
    assert.equal(lib.outputName("C:\\x\\game.ipa"), "game-ibd2mm.ipa");
    assert.equal(lib.outputName("noext"), "noext-ibd2mm.ipa");
    assert.equal(lib.outputName("game-ibd2mm.ipa"), "game-ibd2mm-ibd2mm.ipa");
  });
});
