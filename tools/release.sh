#!/bin/bash
# tools/release.sh: build the files of a release from a tagged commit and write their SHA256SUMS.
#
#   tools/release.sh [<tag>] [--out <dir>]      default tag: v<version> (BD2ML_LOADER_VERSION in core/internal.h)
#   tools/release.sh --working-tree [--out <dir>]
#
# A release is built from the commit its tag names, never from the working folder: the tag's files are exported with
# git archive into a temporary folder and both targets are built there (./build.sh all). The tag must exist, must be
# annotated (its message is the release notes, for the release page and versions.json) and must name a commit whose
# core/internal.h (BD2ML_LOADER_VERSION) and ui/Sources/Entry.swift (BD2UIInfo.version) both carry its version.
# Ignored and unpublished files are never part of a commit, so the result is what a public checkout of that tag builds.
# --working-tree builds the working folder instead (without the .gitignore entries), for trying a public build before
# tagging. Its folder is named ...-untagged and is not for publishing.
#
# The output folder (default release/iBD2ModManager-<version>) gets libbd2modloader-ios.dylib,
# libbd2modloader-macabi.dylib, the install tools (bd2ipa.mjs with its lib/ folder from web/, plain JavaScript for Node.js
# or Bun, and bd2inject.py with insert_dylib.py, plain Python), LICENSE, NOTICE.md, SHA256SUMS and BUILD_IDS.txt, and
# a zip of the folder is written beside it. The tools default to the files next to them (a release is used from the
# unpacked zip, not from a checkout); the script checks that before zipping. The build id of a dylib is its Mach-O
# UUID, which the manager shows in the log's session header and under Settings › Status; unlike the SHA-256 it does
# not change when a sideloading tool re-signs the dylib.
#
# The release steps (version, tag, build, test, publish) are in docs/RELEASING.md.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
usage() { echo "usage: tools/release.sh [<tag> | --working-tree] [--out <dir>]" >&2; exit 2; }
die() { echo "release.sh: $*" >&2; exit 1; }
version_of() { sed -n 's/^#define BD2ML_LOADER_VERSION "\(.*\)"/\1/p'; }
ui_version_of() { sed -n 's/^ *static let version = "\(.*\)"/\1/p'; }   # BD2UIInfo.version, the manager's own number

TAG="" WT=0 OUT=""
while [ $# -gt 0 ]; do
  case "$1" in
    --working-tree) WT=1 ;;
    --out) [ -n "${2:-}" ] || usage; OUT="$(cd "$(dirname "$2")" && pwd)/$(basename "$2")"; shift ;;
    -h|--help) sed -n '2,22p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    -*) usage ;;
    *) [ -z "$TAG" ] || usage; TAG="$1" ;;
  esac
  shift
done
[ $WT = 1 ] && [ -n "$TAG" ] && usage

WORK="$(mktemp -d "${TMPDIR:-/tmp}/ibd2mm-release.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT
mkdir -p "$WORK/src"
if [ $WT = 1 ]; then
  VER="$(version_of < "$ROOT/core/internal.h")"
  [ -n "$VER" ] || die "no BD2ML_LOADER_VERSION in core/internal.h"
  NAME="iBD2ModManager-$VER-untagged"; SOURCE="the working folder (untagged, not for publishing)"
  echo "copy  -> $WORK/src (the working folder without the .gitignore entries)"
  rsync -a --exclude-from="$ROOT/.gitignore" --exclude '.git' --exclude 'release' "$ROOT/" "$WORK/src/"
else
  git -C "$ROOT" rev-parse --git-dir >/dev/null 2>&1 || die "$ROOT is not a Git repository (use --working-tree for an untagged build)"
  if [ -z "$TAG" ]; then
    V="$(version_of < "$ROOT/core/internal.h")"; [ -n "$V" ] || die "no BD2ML_LOADER_VERSION in core/internal.h"
    TAG="v$V"
  fi
  COMMIT="$(git -C "$ROOT" rev-parse -q --verify "refs/tags/$TAG^{commit}")" \
    || die "there is no tag $TAG. Commit the release, then tag it: git tag -a $TAG"
  [ "$(git -C "$ROOT" cat-file -t "refs/tags/$TAG")" = tag ] \
    || die "$TAG is a lightweight tag. Release tags are annotated and carry the release notes: git tag -d $TAG && git tag -a $TAG $COMMIT"
  VER="$(git -C "$ROOT" show "$COMMIT:core/internal.h" | version_of)"
  [ "v$VER" = "$TAG" ] || die "$TAG names a commit whose core/internal.h says version '${VER:-?}'. Tag the commit that sets ${TAG#v}"
  NAME="iBD2ModManager-$VER"; SOURCE="tag $TAG, commit $COMMIT"
  echo "export $TAG ($(git -C "$ROOT" rev-parse --short "$COMMIT")) -> $WORK/src"
  git -C "$ROOT" archive --format=tar "$COMMIT" | tar -xf - -C "$WORK/src"
fi
[ -n "$OUT" ] || OUT="$ROOT/release/$NAME"
for p in core/private ui/Sources/Private private; do
  [ -e "$WORK/src/$p" ] && die "$p is in the source; refusing to build a release from it"
done
UIV="$(ui_version_of < "$WORK/src/ui/Sources/Entry.swift")"
[ "$UIV" = "$VER" ] || die "the manager's version (BD2UIInfo.version in ui/Sources/Entry.swift) is '${UIV:-?}', the loader's $VER. Set both"

# the Mac dylib's own install name would otherwise be the builder's home folder (bd2inject.py loads it by the path it
# copies it to, so the name itself does not matter)
(cd "$WORK/src" && BD2ML_MACABI_INSTALL_NAME="@rpath/libbd2modloader.dylib" ./build.sh all)

rm -rf "$OUT"; mkdir -p "$OUT"
cp "$WORK/src/out/ios/libbd2modloader.dylib"    "$OUT/libbd2modloader-ios.dylib"
cp "$WORK/src/out/macabi/libbd2modloader.dylib" "$OUT/libbd2modloader-macabi.dylib"
TOOLS="bd2ipa.mjs bd2inject.py insert_dylib.py"
cp "$WORK/src/web/bd2ipa.mjs" "$OUT/" && mkdir "$OUT/lib" && cp "$WORK/src/web/lib/"*.js "$OUT/lib/"
(cd "$WORK/src/tools" && cp bd2inject.py insert_dylib.py "$OUT/") && (cd "$WORK/src" && cp LICENSE NOTICE.md "$OUT/")
# An optional local list (one extended regular expression per line, not in this repository) of strings that must not
# appear in a released dylib. Without it the check is skipped.
CHECK="$ROOT/private/release_check.txt"
if [ -s "$CHECK" ]; then
  for f in libbd2modloader-ios.dylib libbd2modloader-macabi.dylib; do
    strings "$OUT/$f" | grep -qiEf "$CHECK" && die "$f carries strings listed in private/release_check.txt"
  done
fi
# never a development build (./build.sh --dev): it names itself in its session header and its Status text
for f in libbd2modloader-ios.dylib libbd2modloader-macabi.dylib; do
  strings "$OUT/$f" | grep -q "development build" && die "$f is a development build"
done
# no path of the computer that built it
for f in libbd2modloader-ios.dylib libbd2modloader-macabi.dylib; do
  strings "$OUT/$f" | grep -qE "/Users/[^/]+/" && die "$f carries a home-folder path: $(strings "$OUT/$f" | grep -oE "/Users/[^/]+/" | head -1)"
done
# the install tools must pick the dylib beside them, not a checkout's out/ folder (users run them from the unpacked zip),
# and bd2ipa.mjs must load its lib/ from there
command -v node >/dev/null || die "the check of bd2ipa.mjs needs Node.js 20.12 or newer"
(cd "$OUT" && node --input-type=module -e '
import fs from "node:fs";
import { pathToFileURL } from "node:url";
const cli = await import(pathToFileURL("bd2ipa.mjs").href);
const real = (p) => { try { return fs.realpathSync(p); } catch (e) { return p + " (missing)"; } };
if (real(cli.DEFAULT_DYLIB) !== real("libbd2modloader-ios.dylib")) {
  console.error(`bd2ipa.mjs defaults to ${cli.DEFAULT_DYLIB}, not to the libbd2modloader-ios.dylib beside it`);
  process.exit(1);
}
for (const f of fs.readdirSync("lib")) await import(pathToFileURL("lib/" + f).href);
' && node bd2ipa.mjs --help | grep -q '^usage: bd2ipa.mjs ') || die "bd2ipa.mjs does not run from the release folder"
(cd "$OUT" && PYTHONDONTWRITEBYTECODE=1 python3 -c '
import os, sys, bd2inject
if os.path.realpath(bd2inject.DEFAULT_DYLIB) != os.path.realpath("libbd2modloader-macabi.dylib"):
    sys.exit(f"bd2inject.py defaults to {bd2inject.DEFAULT_DYLIB}, not to the libbd2modloader-macabi.dylib beside it")
if os.path.dirname(os.path.realpath(sys.modules["insert_dylib"].__file__)) != os.path.realpath("."):
    sys.exit(f"bd2inject.py imports insert_dylib from {sys.modules['insert_dylib'].__file__}, not from beside it")
') || die "the install tools do not default to the dylibs next to them"
(cd "$OUT" && shasum -a 256 libbd2modloader-ios.dylib libbd2modloader-macabi.dylib $TOOLS lib/*.js > SHA256SUMS)
# the build id a running manager shows (its Mach-O UUID; unchanged when a sideloading tool re-signs the dylib)
(cd "$OUT" && { echo "# iBD2ModManager $VER, built from $SOURCE"
   for f in libbd2modloader-ios.dylib libbd2modloader-macabi.dylib; do
     printf '%s  %s\n' "$(xcrun dwarfdump --uuid "$f" | awk '{ print $2; exit }')" "$f"; done; } > BUILD_IDS.txt)
(cd "$(dirname "$OUT")" && rm -f "$(basename "$OUT").zip" && zip -qr "$(basename "$OUT").zip" "$(basename "$OUT")")

echo
echo "release $VER from $SOURCE"
echo "  -> $OUT (+ .zip)"
awk '!/^#/ { printf "  build %s  %s\n", $1, $2 }' "$OUT/BUILD_IDS.txt"
if [ $WT = 1 ]; then
  echo "  untagged: for trying the public build only. Tag the release commit and run tools/release.sh to publish."
else
  R="${OUT#"$PWD"/}"
  echo
  echo "next: test the public dylib, push the commit and the tag, then publish (docs/RELEASING.md):"
  echo "  git tag -l --format='%(contents)' $TAG | glab release create $TAG --repo bronya0x25/iBD2ModManager \\"
  echo "    --name \"iBD2ModManager $VER\" --notes-file - \"$R.zip\" \"$R/SHA256SUMS\" \"$R/BUILD_IDS.txt\""
  echo "  glab ci run --branch main --repo bronya0x25/iBD2ModManager"
fi
