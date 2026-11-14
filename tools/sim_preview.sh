#!/bin/bash
# Try the loader in an iOS simulator WITHOUT the game (the game does not run in a simulator): builds a stand-in iPhone
# and iPad app (tools/ui_preview/main.swift: one plain window in place of Unity's), patches it with web/bd2ipa.mjs as
# a game IPA is patched (load command, tagged app icon, Info.plist), signs it ad hoc, installs it on a booted
# simulator and launches it. The home screen shows the tagged icon, and the loader starts as in the game: the user
# agreement on a fresh install, then the floating button and the panel. The app keeps its files in the simulator's own
# container: nothing in the Mac's home folder is used.
#
# Needs ./build.sh sim first, Xcode with an iOS simulator runtime, Node.js 20.12 or newer (the patcher), and a booted
# simulator (xcrun simctl boot <device>).
#
#   tools/sim_preview.sh [--ipa GAME.ipa] [--device UDID] [--fresh] [--update sample] [--charpage ID]
#     --ipa GAME.ipa  the stand-in gets the game's own icon (the Assets.car and icon PNGs of the IPA, which stay in
#                     out/sim_preview/ and never enter the repository), so the home screen shows what a patched game
#                     shows. Default: a plain generated icon
#     --device UDID   the simulator (default: the booted one)
#     --fresh         uninstall the stand-in first: its Documents (manager.db with the agreement) go, so the agreement
#                     sheet shows again
#     --update sample a built-in versions.json with two releases newer than this build stands in for the fetched one
#                     (BD2UI_PREVIEW_UPDATE; nothing is requested or stored): the update sheet shows when the panel
#                     opens, once per launch, and the check button of Settings › Version spins 1.5 s and answers with
#                     the sample. Without it the stand-in checks the real site like the game
#     --charpage ID   the overlay behaves as if the game showed the character page of costume ID, e.g. 000708
#                     (BD2UI_PREVIEW_CHARPAGE): the character button shows beside the floating button and a tap opens
#                     that costume's page. The stand-in has no character data of its own: ID must be in its manager.db
#                     (<data container>/Documents/manager.db, e.g. seeded with tools/characters_seed.py while the app
#                     is not running), and its head icon in Documents/cache/icons/ (else the silhouette shows)
#   -> out/sim_preview/: BD2SimHost.ipa (before the patcher), BD2SimHost-ibd2mm.ipa (after), BD2SimHost.app (installed).
#      The loader's log: <data container>/Documents/bd2modloader.log (the script prints the path)
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="$ROOT/out/sim_preview"; NAME=BD2SimHost; BUNDLE_ID=local.bd2ml.simhost
IPA=""; DEV=booted; FRESH=0; UPDATE=""; CHARPAGE=""
while [ $# -gt 0 ]; do
  case "$1" in
    --ipa|--device|--update|--charpage) [ $# -ge 2 ] || { echo "sim_preview.sh: $1 needs a value" >&2; exit 2; } ;;
  esac
  case "$1" in
    --ipa) IPA="$2"; shift 2 ;; --device) DEV="$2"; shift 2 ;; --fresh) FRESH=1; shift ;; --update) UPDATE="$2"; shift 2 ;;
    --charpage) CHARPAGE="$2"; shift 2 ;;
    *) echo "sim_preview.sh: unknown argument $1 (see the header of tools/sim_preview.sh)" >&2; exit 2 ;;
  esac
done
DYLIB="$ROOT/out/sim/libbd2modloader.dylib"
[ -f "$DYLIB" ] || { echo "build first: ./build.sh sim" >&2; exit 1; }
[ -z "$IPA" ] || [ -f "$IPA" ] || { echo "sim_preview.sh: no such IPA: $IPA" >&2; exit 1; }
case "$UPDATE" in ""|sample) ;; *) echo "sim_preview.sh: --update takes 'sample'" >&2; exit 2 ;; esac
[ -z "$CHARPAGE" ] || [[ "$CHARPAGE" =~ ^[0-9]{6}$ ]] || { echo "sim_preview.sh: --charpage takes a 6-digit costume id, e.g. 000708" >&2; exit 2; }
xcrun simctl list devices booted | grep -q Booted || { echo "boot a simulator first: xcrun simctl boot <device>" >&2; exit 1; }
command -v node >/dev/null || { echo "sim_preview.sh: the patcher needs Node.js 20.12 or newer (nodejs.org)" >&2; exit 1; }
SDK="$(xcrun --sdk iphonesimulator --show-sdk-path)"
rm -rf "$OUT"; APP="$OUT/stage/Payload/$NAME.app"; mkdir -p "$APP"
xcrun --sdk iphonesimulator swiftc -target arm64-apple-ios15.0-simulator -sdk "$SDK" -O \
  "$ROOT/tools/ui_preview/main.swift" -o "$APP/$NAME" -Xlinker -headerpad_max_install_names
# Info.plist and the icon: the game's (--ipa) or a generated one, declared as the game declares its icon
python3 -I - "$APP" "$NAME" "$BUNDLE_ID" "$IPA" <<'PY'
import plistlib, struct, sys, zipfile, zlib, os
app, name, bundle_id, ipa = sys.argv[1:5]
pl = {"CFBundleExecutable": name, "CFBundleIdentifier": bundle_id, "CFBundleName": name, "CFBundleDisplayName": "BD2 Stand-in",
      "CFBundlePackageType": "APPL", "CFBundleShortVersionString": "1.0", "CFBundleVersion": "1", "MinimumOSVersion": "15.0",
      "CFBundleSupportedPlatforms": ["iPhoneSimulator"], "LSRequiresIPhoneOS": True, "UIDeviceFamily": [1, 2],
      "UIRequiresFullScreen": True, "UILaunchScreen": {}, "UIApplicationSceneManifest": {"UIApplicationSupportsMultipleScenes": False}}
if ipa:
    with zipfile.ZipFile(ipa) as z:
        game = next(n for n in z.namelist() if n.count("/") == 2 and n.startswith("Payload/") and n.endswith(".app/Info.plist"))
        gapp = game[:-len("Info.plist")]
        gpl = plistlib.loads(z.read(game))
        bases = set()
        for key in ("CFBundleIcons", "CFBundleIcons~ipad"):
            primary = (gpl.get(key) or {}).get("CFBundlePrimaryIcon")
            if primary:
                pl[key] = {"CFBundlePrimaryIcon": primary}
                bases |= set(primary.get("CFBundleIconFiles") or [])
        for n in z.namelist():
            rel = n[len(gapp):] if n.startswith(gapp) else ""
            if rel and "/" not in rel and (rel == "Assets.car" or (rel.endswith(".png") and any(rel.startswith(b) for b in bases))):
                with open(os.path.join(app, rel), "wb") as f:
                    f.write(z.read(n))
    print("icon:  the game's (Assets.car and icon PNGs of %s)" % os.path.basename(ipa))
else:
    def png(side):   # a plain diagonal gradient, teal to deep blue
        rows = []
        for y in range(side):
            row = bytearray(b"\x00")
            for x in range(side):
                t = (x + y) / (2 * side - 2)
                row += bytes((int(20 + 30 * t), int(170 - 110 * t), int(170 + 40 * t)))
            rows.append(bytes(row))
        def chunk(t, d):
            return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)
        return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", side, side, 8, 2, 0, 0, 0))
                + chunk(b"IDAT", zlib.compress(b"".join(rows))) + chunk(b"IEND", b""))
    for f, side in (("AppIcon60x60@2x.png", 120), ("AppIcon60x60@3x.png", 180), ("AppIcon76x76@2x~ipad.png", 152)):
        with open(os.path.join(app, f), "wb") as fh:
            fh.write(png(side))
    pl["CFBundleIcons"] = {"CFBundlePrimaryIcon": {"CFBundleIconFiles": ["AppIcon60x60"]}}
    pl["CFBundleIcons~ipad"] = {"CFBundlePrimaryIcon": {"CFBundleIconFiles": ["AppIcon60x60", "AppIcon76x76"]}}
    print("icon:  a generated gradient")
with open(os.path.join(app, "Info.plist"), "wb") as f:
    plistlib.dump(pl, f, fmt=plistlib.FMT_BINARY)
PY
(cd "$OUT/stage" && zip -qr "$OUT/$NAME.ipa" Payload)
# the real patcher, as for the game (a simulator dylib and executable: --allow-platform-mismatch; no entitlement step)
node "$ROOT/web/bd2ipa.mjs" "$OUT/$NAME.ipa" -o "$OUT/$NAME-ibd2mm.ipa" --dylib "$DYLIB" --allow-platform-mismatch \
  --no-memory-entitlement
mkdir -p "$OUT/patched" && (cd "$OUT/patched" && unzip -q "$OUT/$NAME-ibd2mm.ipa")
mv "$OUT/patched/Payload/$NAME.app" "$OUT/$NAME.app" && rm -rf "$OUT/patched" "$OUT/stage"
codesign -f -s - "$OUT/$NAME.app/Frameworks/libbd2modloader.dylib" 2>/dev/null
codesign -f -s - "$OUT/$NAME.app" 2>/dev/null
[ "$FRESH" = 1 ] && xcrun simctl uninstall "$DEV" "$BUNDLE_ID" 2>/dev/null || true
xcrun simctl terminate "$DEV" "$BUNDLE_ID" >/dev/null 2>&1 || true
xcrun simctl install "$DEV" "$OUT/$NAME.app"
# simctl hands SIMCTL_CHILD_* to the app without the prefix
SIMCTL_CHILD_BD2UI_PREVIEW_UPDATE="$UPDATE" SIMCTL_CHILD_BD2UI_PREVIEW_CHARPAGE="$CHARPAGE" xcrun simctl launch "$DEV" "$BUNDLE_ID"
echo "log:   $(xcrun simctl get_app_container "$DEV" "$BUNDLE_ID" data)/Documents/bd2modloader.log"
