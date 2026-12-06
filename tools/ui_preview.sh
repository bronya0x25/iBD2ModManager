#!/bin/bash
# Preview the in-game mod manager WITHOUT the game: builds a bare Mac Catalyst host app (one plain window standing in
# for Unity's), dlopens out/macabi/libbd2modloader.dylib, opens the panel and writes a PNG per tab (drawHierarchy, so
# no screen-recording permission is needed). Uses a throw-away HOME, so the real game container is never touched.
#
# Needs ./build.sh macabi first, and the Xcode command line tools (swiftc, vtool).
#
#   tools/ui_preview.sh [--mods DIR] [--tabs LIST] [--cache FILE] [--icons DIR] [--progress P] [--memory sample]
#                       [--log FILE] [--agreement pending] [--size WxH] [--import sample] [--language CODE]
#                       [--update sample] [--appearance light|dark] [--charpage ID] [--storage sample]
#     --mods DIR       copy mod folders from DIR into the preview's mods folder (default: a few generated stub mods)
#     --tabs LIST      comma-separated panel routes, one snapshot each (default mods,characters,settings,settings.log); a route
#                      is <tab>[.<page>][#<section>] as in ui/Sources/UI/PanelViewController.swift, e.g. mods.detail,
#                      settings#about, settings.log#mods (the Logs page filtered to an area; settings.log#all clears it)
#     --cache FILE     character rows (the legacy characters.json shape, see tools/characters_seed.py) seeded into the
#                      preview's manager.db (the host has no engine, so this is the only way to preview the Characters
#                      tab with data)
#     --icons DIR      PNGs copied into Documents/cache/icons/ under their file names (the core's asset-name cache, e.g.
#                      illust_inven_char004201_191.png), so the Characters tab shows portraits without the game
#     --progress P     the floating button's progress ring as if work ran (BD2UI_PREVIEW_PROGRESS): "spin" = a bake
#                      pass still listing, 0.4 = a bake pass that far along, import:0.3 = an import that far along;
#                      seen in 9-closed.png (the button hides while the panel is open)
#     --memory sample  Settings › Memory shows fixed figures of a phone (BD2UI_PREVIEW_MEMORY) instead of the host's
#                      own, which has no engine and so no Unity / managed-heap split for the footprint chart;
#                      "lowered" shows that phone with the raised limit after memory pressure lowered its memory limit
#                      (the timeline then shows 20 minutes with the warning, the cut, the return to normal and the
#                      growth back)
#     --import sample  the Import page (route mods.import) shows an import in progress and two results
#                      (BD2UI_PREVIEW_IMPORT)
#     --log FILE       FILE becomes the preview's Documents/bd2modloader.log before the dylib loads (its session
#                      header and lines follow), e.g. regtest/log3gen.txt (the three line generations)
#     --agreement pending  leave the user agreement unaccepted in the preview's manager.db: every snapshot then shows
#                      the first-launch sheet instead of the panel (by default the script seeds it as accepted)
#     --size WxH       the host window's size in points (default 1280x800), e.g. 430x932 for an iPhone held upright
#     --language CODE  the manager's language (ui.language in manager.db): en, kr, jp, cn or tw (default: Automatic)
#     --update sample  a built-in versions.json with two releases newer than this build stands in for the fetched one
#                      (BD2UI_PREVIEW_UPDATE; nothing is requested or stored): Settings shows Update Available, the
#                      check button of Settings › Version spins 1.5 s and answers with the sample, and the route
#                      settings.update shows the update sheet. Without it the preview checks the real site like the
#                      game, about 3 s after the panel first opens
#     --appearance A   light or dark: the host runs in that appearance (UIUserInterfaceStyle in its Info.plist;
#                      default: the Mac's)
#     --charpage ID    the overlay behaves as if the game showed the character page of costume ID, e.g. 000708
#                      (BD2UI_PREVIEW_CHARPAGE): the character button shows beside the floating button when ID is in
#                      the character data (--cache), with its head icon when --icons has the costume's icon file, else
#                      the silhouette; seen in 9-closed.png (both buttons hide while the panel is open)
#     --storage sample Settings › Manage Mods Storage (route settings.storage, settings.storage#edit) gets made-up cache
#                      files from the scan (BD2UI_PREVIEW_STORAGE): the host has no game, so the loader makes none, and
#                      the storage bar, the mods' sizes and Clear Unused Cache would show no cache
#   -> out/ui_preview/snaps/: 0-before.png, <n>-<route>.png per --tabs entry, 9-closed.png
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="$ROOT/out/ui_preview"; APP="$OUT/BD2TestHost.app"; HOMEDIR="$OUT/home"; SNAPS="$OUT/snaps"
MODS=""; TABS="mods,characters,settings,settings.log"; CACHE=""; ICONS=""; PROGRESS=""; MEMORY=""; LOGFILE=""; AGREEMENT="accepted"; SIZE=""; IMPORT=""; LANGUAGE=""; UPDATE=""; APPEARANCE=""; CHARPAGE=""; STORAGE=""
while [ $# -gt 0 ]; do
  case "$1" in --mods|--tabs|--cache|--icons|--progress|--memory|--log|--agreement|--size|--import|--language|--update|--appearance|--charpage|--storage)
    [ $# -ge 2 ] || { echo "ui_preview.sh: $1 needs a value (see the header of tools/ui_preview.sh)" >&2; exit 2; } ;; esac
  case "$1" in --mods) MODS="$2"; shift 2 ;; --tabs) TABS="$2"; shift 2 ;; --cache) CACHE="$2"; shift 2 ;; --icons) ICONS="$2"; shift 2 ;; --progress) PROGRESS="$2"; shift 2 ;; --memory) MEMORY="$2"; shift 2 ;; --log) LOGFILE="$2"; shift 2 ;; --agreement) AGREEMENT="$2"; shift 2 ;; --size) SIZE="$2"; shift 2 ;; --import) IMPORT="$2"; shift 2 ;; --language) LANGUAGE="$2"; shift 2 ;; --update) UPDATE="$2"; shift 2 ;; --appearance) APPEARANCE="$2"; shift 2 ;; --charpage) CHARPAGE="$2"; shift 2 ;; --storage) STORAGE="$2"; shift 2 ;; *) echo "ui_preview.sh: unknown argument $1 (see the header of tools/ui_preview.sh)" >&2; exit 2 ;; esac
done
[ -z "$SIZE" ] || [[ "$SIZE" =~ ^[0-9]+x[0-9]+$ ]] || { echo "ui_preview.sh: --size takes WxH in points, e.g. 430x932" >&2; exit 2; }
case "$AGREEMENT" in accepted|pending) ;; *) echo "ui_preview.sh: --agreement takes 'pending' (default: accepted)" >&2; exit 2 ;; esac
case "$LANGUAGE" in ""|en|kr|jp|cn|tw) ;; *) echo "ui_preview.sh: --language takes en, kr, jp, cn or tw" >&2; exit 2 ;; esac
case "$UPDATE" in ""|sample) ;; *) echo "ui_preview.sh: --update takes 'sample'" >&2; exit 2 ;; esac
case "$APPEARANCE" in ""|light|dark) ;; *) echo "ui_preview.sh: --appearance takes light or dark" >&2; exit 2 ;; esac
case "$STORAGE" in ""|sample) ;; *) echo "ui_preview.sh: --storage takes 'sample'" >&2; exit 2 ;; esac
[ -z "$CHARPAGE" ] || [[ "$CHARPAGE" =~ ^[0-9]{6}$ ]] || { echo "ui_preview.sh: --charpage takes a 6-digit costume id, e.g. 000708" >&2; exit 2; }
DYLIB="$ROOT/out/macabi/libbd2modloader.dylib"
[ -f "$DYLIB" ] || { echo "build first: ./build.sh macabi" >&2; exit 1; }
MACSDK="$(xcrun --sdk macosx --show-sdk-path)"
rm -rf "$APP" "$HOMEDIR" "$SNAPS"; mkdir -p "$APP/Contents/MacOS" "$SNAPS"
cp "$ROOT/tools/ui_preview/Info.plist" "$APP/Contents/Info.plist"
case "$APPEARANCE" in light) plutil -replace UIUserInterfaceStyle -string Light "$APP/Contents/Info.plist" ;;
  dark) plutil -replace UIUserInterfaceStyle -string Dark "$APP/Contents/Info.plist" ;; esac
xcrun --sdk macosx swiftc -target arm64-apple-ios15.0-macabi -sdk "$MACSDK" \
  -Fsystem "$MACSDK/System/iOSSupport/System/Library/Frameworks" -I "$MACSDK/System/iOSSupport/usr/include" \
  -I "$MACSDK/System/iOSSupport/usr/lib/swift" -L "$MACSDK/System/iOSSupport/usr/lib" -framework UIKit \
  "$ROOT/tools/ui_preview/main.swift" -o "$APP/Contents/MacOS/BD2TestHost"
# PlayCover rewrites the game's LC_BUILD_VERSION to "maccatalyst 11.0, sdk 14.0"; UIKit keys its linked-on-or-after
# behaviours (legacy vs. iOS 26 chrome, toolbar layout, search placement) to that SDK value, so stamp the host alike.
xcrun vtool -set-build-version 6 11.0 14.0 -replace -output "$APP/Contents/MacOS/BD2TestHost.tmp" "$APP/Contents/MacOS/BD2TestHost" \
  && mv "$APP/Contents/MacOS/BD2TestHost.tmp" "$APP/Contents/MacOS/BD2TestHost"
codesign -f -s - "$APP" 2>/dev/null
B="$HOMEDIR/Documents"; mkdir -p "$B/mods" "$B/cache"
# the user agreement: accepted in the fresh manager.db (unless --agreement pending), or every snapshot shows the sheet
[ "$AGREEMENT" = pending ] || sqlite3 "$B/manager.db" "CREATE TABLE IF NOT EXISTS settings(key TEXT PRIMARY KEY, value TEXT NOT NULL) WITHOUT ROWID; INSERT OR REPLACE INTO settings(key, value) VALUES('agreement', '1');"
[ -n "$CACHE" ] && python3 "$ROOT/tools/characters_seed.py" "$CACHE" "$B/manager.db"
[ -n "$LANGUAGE" ] && sqlite3 "$B/manager.db" "CREATE TABLE IF NOT EXISTS settings(key TEXT PRIMARY KEY, value TEXT NOT NULL) WITHOUT ROWID; INSERT OR REPLACE INTO settings(key, value) VALUES('ui.language', '$LANGUAGE');"
[ -n "$LOGFILE" ] && cp "$LOGFILE" "$B/bd2modloader.log"
[ -n "$ICONS" ] && mkdir -p "$B/cache/icons" && find "$ICONS" -maxdepth 1 -name '*.png' -exec cp {} "$B/cache/icons/" \;
if [ -n "$MODS" ]; then
  cp -R "$MODS"/. "$B/mods/"
else
  for m in mods/char000101 mods/Pack/cutscene_char000101 mods/Pack/illust_dating3 mods/Other/char000101; do
    mkdir -p "$B/$m"; echo '{}' > "$B/$m/$(basename "$m").modfile"
  done
  # one stub with Spine files, so a detail page has the live preview's cell (the host has no engine: its placeholder)
  printf 'char000101.png\nsize: 4,4\n' > "$B/mods/char000101/char000101.atlas"; : > "$B/mods/char000101/char000101.skel"
  # one stub switched off (manager.db's disabled_mods, the table the core reads; nothing reads a manager.json any more)
  sqlite3 "$B/manager.db" "CREATE TABLE IF NOT EXISTS disabled_mods(rel TEXT PRIMARY KEY) WITHOUT ROWID; INSERT OR IGNORE INTO disabled_mods(rel) VALUES('Pack/illust_dating3');"
fi
HOME="$HOMEDIR" BD2_PREVIEW_SIZE="$SIZE" BD2_DYLIB="$DYLIB" BD2_SNAP_DIR="$SNAPS" BD2_TABS="$TABS" BD2UI_PREVIEW_PROGRESS="$PROGRESS" BD2UI_PREVIEW_MEMORY="$MEMORY" BD2UI_PREVIEW_IMPORT="$IMPORT" BD2UI_PREVIEW_UPDATE="$UPDATE" BD2UI_PREVIEW_CHARPAGE="$CHARPAGE" BD2UI_PREVIEW_STORAGE="$STORAGE" "$APP/Contents/MacOS/BD2TestHost" -ApplePersistenceIgnoreState YES 2>&1 | grep -E 'snapshot|done|fail' || true
# the host's own preferences and window state live in the real ~/Library; drop them (and the host starts with
# window restoration off: after a crash AppKit would otherwise wait on its "reopen windows?" alert)
defaults delete local.bd2ml.testhost >/dev/null 2>&1 || true
rm -rf "$HOME/Library/Saved Application State/local.bd2ml.testhost~iosmac.savedState"
ls "$SNAPS"
