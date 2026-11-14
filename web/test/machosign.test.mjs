// The ad-hoc signer (lib/machosign.js), the former tools/test_machosign.py.
//
// "pure": DER encodings captured from codesign, round trips and errors on Mach-O files built in memory (everywhere).
// "against codesign" (macOS with codesign and xcrun): every input is signed by codesign with the patcher's command
//   codesign --force --sign - [-i <id>] --entitlements ent.plist --generate-entitlement-der
// and by signAdhoc, and the two files must be byte-identical (codesign --verify also runs on ours). Inputs: small iOS
// programs compiled here with xcrun clang (arm64, the same already signed, arm64 for iOS 10 (SHA-1 + SHA-256), a fat
// arm64 + arm64e, a dylib), and with BD2IPA_TEST_IPA (a decrypted game IPA) the game's executable as is and with the
// loader's load command, plus its 150 MB UnityFramework. BD2IPA_TEST_VERBOSE=1 prints the timings.

import { describe, test, before, after } from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import {
  buildFat, buildMacho, describeUnless, note, openArchiveEntries, run, sameBytes, testUnless, tmpdir, which,
} from "./helpers.mjs";
import * as ms from "../lib/machosign.js";
import { PDate, dumps, loads } from "../lib/plist.js";
import { insertDylib } from "../lib/macho.js";
import { LOAD_PATH, MEMORY_ENTITLEMENT } from "../lib/bd2ipa.js";

const IPA = process.env.BD2IPA_TEST_IPA || "";
const GAME_APP = /^Payload\/[^/]+\.app\//;
const map = (o) => new Map(Object.entries(o));
const ENTS = map({ "application-identifier": "ABC.com.x", [MEMORY_ENTITLEMENT]: true, "get-task-allow": false,
  "keychain-access-groups": ["ABC.*", "x"], n: 5n });
// the DER codesign --generate-entitlement-der wrote for ENTS
const ENTS_DER = Buffer.from(
  "7081a6020101b081a030230c166170706c69636174696f6e2d6964656e7469666965720c094142432e636f6d2e7830360c31636f" +
  "6d2e6170706c652e646576656c6f7065722e6b65726e656c2e696e637265617365642d6d656d6f72792d6c696d69740101ff3013" +
  "0c0e6765742d7461736b2d616c6c6f7701010030240c166b6579636861696e2d6163636573732d67726f757073300a0c05414243" +
  "2e2a0c017830060c016e020105", "hex");
const hex = (b) => Buffer.from(b).toString("hex");

// ----------------------------------------------------------------------------------- reading a signature ---
function slicesOf(data) {
  const b = Buffer.from(data.buffer, data.byteOffset, data.byteLength);
  if (b.readUInt32BE(0) !== 0xcafebabe) return [[0, b.length, null]];
  return Array.from({ length: b.readUInt32BE(4) }, (_, i) => [b.readUInt32BE(16 + 20 * i), b.readUInt32BE(20 + 20 * i), b.readUInt32BE(24 + 20 * i)]);
}

// {slot: blob} and [dataoff, datasize, superblob length] of the signature of the slice at `base`
function superblob(data, base = 0) {
  const b = Buffer.from(data.buffer, data.byteOffset, data.byteLength);
  let off = base + 32;
  for (let i = 0; i < b.readUInt32LE(base + 16); i++) {
    const cmd = b.readUInt32LE(off), size = b.readUInt32LE(off + 4);
    if (cmd === 0x1d) {
      const dataoff = b.readUInt32LE(off + 8), datasize = b.readUInt32LE(off + 12);
      const sb = base + dataoff;
      const length = b.readUInt32BE(sb + 4), count = b.readUInt32BE(sb + 8);
      const blobs = new Map();
      for (let k = 0; k < count; k++) {
        const slot = b.readUInt32BE(sb + 12 + 8 * k), boff = b.readUInt32BE(sb + 16 + 8 * k);
        blobs.set(slot, b.subarray(sb + boff, sb + boff + b.readUInt32BE(sb + boff + 4)));
      }
      return [blobs, [dataoff, datasize, length]];
    }
    off += size;
  }
  return [null, null];
}

const slots = (blobs) => [...blobs.keys()].sort((x, y) => x - y);
const rejectsSign = (p) => assert.rejects(p, (e) => e instanceof ms.SignError);

describe("pure", () => {
  test("DER as codesign writes it", () => {
    sameBytes(ms.derEntitlements(ENTS), ENTS_DER, "DER");
  });

  test("DER values", () => {
    // all captured from codesign --generate-entitlement-der
    const cases = [[0n, "020100"], [127n, "02017f"], [128n, "02020080"], [255n, "020200ff"], [32768n, "0203008000"],
      [-1n, "0201ff"], [-128n, "020180"], [-129n, "0202ff7f"], [2n ** 63n - 1n, "02087fffffffffffffff"],
      [-(2n ** 63n), "02088000000000000000"], [2n ** 63n, "02088000000000000000"], [2n ** 64n - 1n, "0201ff"],
      [true, "0101ff"], [false, "010100"], ["", "0c00"], ["日\u{1f600}", "0c07e697a5f09f9880"],
      [[], "3000"], [new Map(), "b000"], [[[]], "30023000"],
      [map({ b: map({ q: "r" }), a: [1n, "two", map({ k: true })] }),
        "b02830170c016130120201010c0374776fb00830060c016b0101ff300d0c0162b00830060c01710c0172"]];
    for (const [v, want] of cases) assert.equal(hex(ms.derValue(v, "k")), want, String(v));
    assert.equal(hex(ms.derValue("x".repeat(200), "k").subarray(0, 3)), "0c81c8");
    // keys in byte order
    const keys = ["B", "a", "A", "_", "Z1", "a-b", "a.b", "ab", "a0"];
    assert.equal(hex(ms.derEntitlements(new Map(keys.map((k) => [k, 1n])))),
      "7054020101b04f30060c014102010130060c014202010130070c025a3102010130060c015f020101" +
      "30060c016102010130080c03612d6202010130080c03612e6202010130070c02613002010130070c026162020101");
  });

  test("DER refuses what codesign cannot sign", () => {
    for (const bad of [map({ k: 1.5 }), map({ k: new Uint8Array([120]) }), map({ k: PDate.fromParts(2020, 1, 1) }),
      map({ k: null }), map({ k: 2n ** 64n }), map({ k: [map({ x: 1.0 })] }), map({ "é": true }), new Map([[1, true]])]) {
      assert.throws(() => ms.derEntitlements(bad), ms.SignError);
    }
  });

  test("round trip", async () => {
    const exe = buildMacho();
    assert.equal(ms.readEntitlements(exe), null);
    assert.equal(ms.readIdentifier(exe), null);
    const signed = await ms.signAdhoc(exe, ENTS);
    assert.deepEqual(ms.readEntitlements(signed), ENTS);
    assert.equal(ms.readIdentifier(signed), "exe-55554944" + "11".repeat(16));
    const [blobs, [dataoff, datasize, length]] = superblob(signed);
    assert.deepEqual(slots(blobs), [0, 2, 5, 7, 0x10000]);
    sameBytes(blobs.get(5).subarray(8), dumps(ENTS), "XML entitlements");
    sameBytes(blobs.get(7).subarray(8), ENTS_DER, "DER entitlements");
    assert.equal(hex(blobs.get(0x10000)), "fade0b0100000008");
    assert.equal(dataoff, 0x8050);                       // the end of __LINKEDIT (0x8048) rounded up to 16
    assert.equal(datasize, Math.ceil((length + 8) / 16) * 16);
    assert.equal(signed.length, dataoff + datasize);
    const cd = blobs.get(0);
    assert.deepEqual([cd.readUInt32BE(8), cd.readUInt32BE(12), cd.readUInt32BE(24), cd.readUInt32BE(28), cd.readUInt32BE(32),
      cd[36], cd[37], cd[39]], [0x20400, 2, 7, 9, dataoff, 32, 2, 12]);   // version, flags, special/code slots, limit, hash, page
    assert.deepEqual([cd.readBigUInt64BE(64), cd.readBigUInt64BE(72), cd.readBigUInt64BE(80)], [0n, 0x8000n, 1n]);   // exec segment
    // signing again replaces the signature in place and gives the same bytes
    sameBytes(await ms.signAdhoc(signed, ENTS), signed, "re-signed");
    const resigned = await ms.signAdhoc(signed, map({ a: true }), { identifier: "com.example.x" });
    assert.deepEqual(ms.readEntitlements(resigned), map({ a: true }));
    assert.equal(ms.readIdentifier(resigned), "com.example.x");
    assert.equal(superblob(resigned)[1][0], dataoff);
    const noEnts = await ms.signAdhoc(exe, null);
    assert.equal(ms.readEntitlements(noEnts), null);
    assert.deepEqual(slots(superblob(noEnts)[0]), [0, 2, 0x10000]);
  });

  test("hash types, page size, dylibs, flags, identifiers", async () => {
    const old = superblob(await ms.signAdhoc(buildMacho({ minos: 0x000a0000 }), ENTS))[0];   // iOS 10: SHA-1 + SHA-256
    assert.deepEqual(slots(old), [0, 2, 5, 7, 0x1000, 0x10000]);
    assert.deepEqual([old.get(0)[37], old.get(0x1000)[37]], [1, 2]);
    const recent = superblob(await ms.signAdhoc(buildMacho({ minos: 0x00110000 }), ENTS))[0];   // iOS 17: 16 KiB pages
    assert.equal(recent.get(0)[39], 14);
    const dylib = superblob(await ms.signAdhoc(buildMacho({ filetype: 6 }), ENTS))[0];         // no entitlements on a dylib
    assert.deepEqual(slots(dylib), [0, 2, 0x10000]);
    assert.equal(dylib.get(0).readBigUInt64BE(80), 0n);
    const flags = superblob(await ms.signAdhoc(buildMacho(), map({ "get-task-allow": true, "dynamic-codesigning": true })))[0];
    assert.equal(flags.get(0).readBigUInt64BE(80), 0x51n);
    assert.equal(ms.readIdentifier(await ms.signAdhoc(buildMacho(), new Map(), { fileName: "tool.bin" })), "tool-55554944" + "11".repeat(16));
    assert.equal(ms.readIdentifier(await ms.signAdhoc(buildMacho(), new Map(), { fileName: "com.x.y.z" })), "com.x.y");
  });

  test("fat", async () => {
    const a = buildMacho({ uuid: Buffer.alloc(16, 1) });
    const e = buildMacho({ cpusubtype: 0x80000002, uuid: Buffer.alloc(16, 2), textPages: 3 });
    const signed = await ms.signAdhoc(buildFat([a, e], 12), ENTS);
    const parts = slicesOf(signed);
    assert.deepEqual(parts.map(([off, , al]) => [off % 0x4000, al]), [[0, 14], [0, 14]]);
    assert.equal(parts[0][0], 0x4000);
    assert.equal(signed.length, parts[1][0] + parts[1][1]);
    for (const [off, size] of parts) {
      const s = signed.subarray(off, off + size);
      assert.deepEqual(ms.readEntitlements(s), ENTS);
      assert.equal(ms.readIdentifier(s), "exe-55554944" + "02".repeat(16));   // arm64e's
    }
    assert.deepEqual(ms.readEntitlements(signed), ENTS);
  });

  test("errors", async () => {
    const exe = buildMacho();
    const junk = new Uint8Array([...exe, ...Buffer.from("junk")]);
    for (const bad of [new Uint8Array(0), new Uint8Array(64), new Uint8Array([0xce, 0xfa, 0xed, 0xfe, ...new Uint8Array(60)]),
      exe.subarray(0, 100), buildFat([exe, exe]), junk]) {
      await rejectsSign(ms.signAdhoc(bad, ENTS));
    }
    const fat64 = Buffer.from(buildFat([exe]));
    fat64.writeUInt32BE(0xcafebabf, 0);
    await rejectsSign(ms.signAdhoc(new Uint8Array(fat64), ENTS));
    await rejectsSign(ms.signAdhoc(exe, map({ k: 1.5 })));
    const full = Buffer.from(exe);                          // load commands right up to the first section
    full.writeUInt32LE(0x1000 - 32, 20);
    await rejectsSign(ms.signAdhoc(new Uint8Array(full), ENTS));
    const x86 = Buffer.from(exe);
    x86.writeUInt32LE(0x01000007, 4);
    assert.throws(() => ms.readEntitlements(new Uint8Array(x86)), ms.SignError);   // no arm64 slice
  });
});

// --------------------------------------------------------------------------------------- against codesign ---
// The programs to sign, compiled up front (a group cannot be skipped from inside under Bun): null with the reason
function compile() {
  if (process.platform !== "darwin" || !which("codesign") || !which("xcrun")) return [null, "needs macOS with codesign and xcrun"];
  const dir = tmpdir("machosign-bins-");
  try {
    fs.writeFileSync(path.join(dir, "hello.c"), '#include <stdio.h>\nint main(void) { puts("hello"); return 0; }\n');
    fs.writeFileSync(path.join(dir, "lib.c"), "int f(void) { return 1; }\n");
    const bins = {};
    for (const [name, args] of [["arm64", ["-arch", "arm64", "-miphoneos-version-min=15.0", "hello.c"]],
      ["arm64e", ["-arch", "arm64e", "-miphoneos-version-min=15.0", "hello.c"]],
      ["ios10", ["-arch", "arm64", "-miphoneos-version-min=10.0", "hello.c"]],
      ["dylib", ["-arch", "arm64", "-miphoneos-version-min=15.0", "-dynamiclib", "lib.c"]]]) {
      const r = run("xcrun", ["-sdk", "iphoneos", "clang", "-o", name, ...args], { cwd: dir });
      if (r.status !== 0) return [null, "xcrun clang (iphoneos) failed: " + r.stderr.trim().slice(0, 200)];
      bins[name] = new Uint8Array(fs.readFileSync(path.join(dir, name)));
    }
    const r = run("lipo", ["-create", "arm64", "arm64e", "-output", "fat"], { cwd: dir });
    if (r.status !== 0) return [null, "lipo failed: " + r.stderr.trim()];
    bins.fat = new Uint8Array(fs.readFileSync(path.join(dir, "fat")));
    return [bins, null];
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
}
const [BINS, NO_BINS] = compile();

// The game's main executable, its bundle id and its UnityFramework, from BD2IPA_TEST_IPA
async function gameFiles() {
  if (!IPA || !fs.existsSync(IPA)) return null;
  const files = await openArchiveEntries(IPA, (n) => GAME_APP.test(n) && /\.app\/(Info\.plist|BrownDustII|Frameworks\/UnityFramework\.framework\/UnityFramework)$/.test(n));
  const pick = (re) => [...files].find(([n]) => re.test(n))?.[1];
  return { exe: pick(/\/BrownDustII$/), id: loads(pick(/\/Info\.plist$/)).get("CFBundleIdentifier"), unity: pick(/\/UnityFramework$/) };
}
const GAME = NO_BINS ? null : await gameFiles();
const NO_GAME = IPA ? (GAME?.exe ? null : `no game executable in ${IPA}`) : "set BD2IPA_TEST_IPA to a decrypted game IPA";

describeUnless(NO_BINS, "against codesign", () => {
  let tmp;
  before(() => { tmp = tmpdir("machosign-test-"); });
  after(() => fs.rmSync(tmp, { recursive: true, force: true }));

  function write(name, data) {
    const p = path.join(fs.mkdtempSync(path.join(tmp, "x")), name);
    fs.writeFileSync(p, data);
    return p;
  }

  // codesign's entitlements of a signed file (null when it has none)
  function codesignEntitlements(file) {
    const out = run("codesign", ["-d", "--entitlements", "-", "--xml", file], { binary: true }).stdout;
    const i = out.indexOf("<?xml");
    return i >= 0 ? loads(new Uint8Array(out.subarray(i))) : null;
  }

  // The patcher's codesign command on a copy of `data` named `name`: [path, signed bytes, seconds]
  function codesign(data, ents, name = "exe", identifier = null) {
    const exe = write(name, data);
    const ent = path.join(path.dirname(exe), "ent.plist");
    fs.writeFileSync(ent, dumps(ents));
    const t = performance.now();
    const r = run("codesign", ["--force", "--sign", "-", ...(identifier ? ["-i", identifier] : []), "--entitlements", ent,
      "--generate-entitlement-der", exe]);
    const secs = (performance.now() - t) / 1000;
    assert.equal(r.status, 0, "codesign failed: " + r.stderr);
    return [exe, new Uint8Array(fs.readFileSync(exe)), secs];
  }

  // signAdhoc must give the bytes codesign gives. main: a main executable (it carries the entitlements)
  async function compare(label, data, ents, { name = "exe", main = true, identifier = null } = {}) {
    const [file, ref, tCodesign] = codesign(data, ents, name, identifier);
    const t = performance.now();
    const ours = await ms.signAdhoc(data, ents, { fileName: name, identifier });
    note(`${label.padEnd(24)} ${(data.length / 1e6).toFixed(1).padStart(6)} MB  codesign ${tCodesign.toFixed(2)}s  ` +
      `signAdhoc ${((performance.now() - t) / 1000).toFixed(2)}s`);
    sameBytes(ours, ref, `${label}: signAdhoc and codesign`);
    const oursPath = file + ".ours";
    fs.writeFileSync(oursPath, ours);
    const v = run("codesign", ["--verify", oursPath]);
    assert.equal(v.status, 0, "codesign --verify: " + v.stderr);
    const expected = main ? ents : null;
    assert.deepEqual(ms.readEntitlements(ours), expected);
    assert.deepEqual(codesignEntitlements(oursPath), expected);
    return ours;
  }

  test("thin", async () => {
    await compare("arm64", BINS.arm64, ENTS);
    await compare("arm64 empty", BINS.arm64, new Map());
    await compare("arm64 a.b.c", BINS.arm64, ENTS, { name: "a.b.c" });
    await compare("arm64 -i", BINS.arm64, ENTS, { identifier: "com.example.app" });
  });

  test("already signed", async () => {
    const [, signed] = codesign(BINS.arm64, map({ "get-task-allow": true, x: "y".repeat(3000) }), "exe", "com.example.old");
    assert.equal(ms.readIdentifier(signed), "com.example.old");
    const ours = await compare("arm64 re-sign", signed, ENTS);   // the old signature is larger: the padding keeps old bytes
    assert.notEqual(ms.readIdentifier(ours), "com.example.old");   // codesign --force does not keep it
    await compare("arm64 re-sign -i", signed, ENTS, { identifier: "com.example.new" });
  });

  test("SHA-1, fat, dylib", async () => {
    await compare("arm64 iOS 10", BINS.ios10, ENTS);
    await compare("fat", BINS.fat, ENTS);
    await compare("fat -i", BINS.fat, ENTS, { identifier: "com.example.app" });
    await compare("dylib", BINS.dylib, ENTS, { name: "lib.dylib", main: false });
  });

  testUnless(NO_GAME, "the game's executable, as is and with the loader", async () => {
    const before = codesignEntitlements(write("BrownDustII", GAME.exe));
    assert.deepEqual(ms.readEntitlements(GAME.exe), before);
    assert.ok(before && before.size);
    const merged = new Map(before).set(MEMORY_ENTITLEMENT, true);
    await compare("game", GAME.exe, merged, { name: "BrownDustII" });
    await compare("game -i", GAME.exe, merged, { name: "BrownDustII", identifier: GAME.id });
    const [patched, status] = insertDylib(GAME.exe, LOAD_PATH);
    assert.equal(status, "inserted");
    const ours = await compare("game patched -i", patched, merged, { name: "BrownDustII", identifier: GAME.id });
    assert.deepEqual(ms.readEntitlements(ours), merged);
    assert.equal(ms.readIdentifier(ours), GAME.id);
  });

  testUnless(NO_GAME || (GAME.unity ? null : "no UnityFramework in the IPA"), "UnityFramework", async () => {
    await compare("UnityFramework", GAME.unity, new Map([[MEMORY_ENTITLEMENT, true]]), { name: "UnityFramework", main: false });
  });
});
