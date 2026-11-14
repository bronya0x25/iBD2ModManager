#!/bin/bash
# tools/site.sh: build the patcher site, the folder that GitLab Pages serves at
# https://bronya0x25.gitlab.io/iBD2ModManager/
#
#   tools/site.sh [<tag>] [--out <dir>]    with the loader of the published release <tag>
#   tools/site.sh [<tag>] --local          with the loader from release/iBD2ModManager-<version> (for a look before
#                                          the release is published)
#   tools/site.sh --no-loader              the page alone, without a loader and without versions.json: it then asks
#                                          for the dylib
#
# default tag: the newest published release of the project on GitLab. Without any release the page is built alone.
# default folder: out/site
#
# The site is web/ without web/test/ and the command-line wrapper web/bd2ipa.mjs, with two files added beside the page:
#   libbd2modloader.dylib   the iOS loader of the release, so people only choose their IPA. It is downloaded from the
#                           release on GitLab and checked against that release's SHA256SUMS, so the page serves the
#                           published file and nothing else.
#   versions.json           the releases up to that one with their notes (tools/versions_json.mjs, from the Git tags),
#                           for the manager's update check and the page's version line.
# web/_redirects (the paths the manager opens) and web/404.html are part of web/ and go along.
#
# Publishing is the pipeline's job (.gitlab-ci.yml): it runs this script and hands the folder to GitLab Pages, on a
# push to main that changes the page and when it is started by hand after a release (docs/RELEASING.md).
# Needs bash, curl, unzip, git and Node.js. To look at a built site: python3 -m http.server -d out/site 8000 (the
# redirect paths work only on GitLab Pages).
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
API="${CI_API_V4_URL:-https://gitlab.com/api/v4}/projects/${CI_PROJECT_ID:-bronya0x25%2FiBD2ModManager}"   # the public project
SITE="$ROOT/out/site"
usage() { echo "usage: tools/site.sh [<tag>] [--local] [--out <dir>]   or   tools/site.sh --no-loader [--out <dir>]" >&2; exit 2; }
die() { echo "site.sh: $*" >&2; exit 1; }
sha256() { if command -v sha256sum >/dev/null; then sha256sum "$1"; else shasum -a 256 "$1"; fi | cut -d' ' -f1; }

TAG="" LOCAL=0 LOADER=1
while [ $# -gt 0 ]; do
  case "$1" in
    --local) LOCAL=1 ;;
    --no-loader) LOADER=0 ;;
    --out) [ -n "${2:-}" ] || usage; mkdir -p "$(dirname "$2")"; SITE="$(cd "$(dirname "$2")" && pwd)/$(basename "$2")"; shift ;;
    -h|--help) sed -n '2,25p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    -*) usage ;;
    *) [ -z "$TAG" ] || usage; TAG="$1" ;;
  esac
  shift
done
[ $LOADER = 0 ] && { [ -n "$TAG" ] || [ $LOCAL = 1 ]; } && usage
for t in node curl unzip git; do command -v $t >/dev/null || die "needs $t"; done

WORK="$(mktemp -d "${TMPDIR:-/tmp}/ibd2mm-site.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT

# a field of the release's JSON: its tag, or the address of the attached file of that name ("" when there is none)
release_field() { # <json file> tag | <file name>
  node -e '
    const r = JSON.parse(require("fs").readFileSync(process.argv[1], "utf8"));
    const want = process.argv[2];
    if (want === "tag") { console.log(r.tag_name || ""); process.exit(0); }
    const l = ((r.assets || {}).links || []).find((x) => x.name === want);
    console.log(l ? (l.direct_asset_url || l.url) : "");' "$1" "$2"
}

if [ $LOADER = 1 ] && [ -z "$TAG" ] && [ $LOCAL = 0 ]; then
  # the newest published release (GitLab lists them newest first) whose tag is a plain version
  curl -fsS "$API/releases?per_page=100" -o "$WORK/releases.json" || die "could not list the releases of the project"
  TAG="$(node -e '
    const l = JSON.parse(require("fs").readFileSync(process.argv[1], "utf8"));
    const r = l.find((x) => /^v\d+\.\d+\.\d+$/.test(x.tag_name || ""));
    console.log(r ? r.tag_name : "");' "$WORK/releases.json")"
  [ -n "$TAG" ] || { LOADER=0; echo "no release is published yet"; }
fi

rm -rf "$SITE"; mkdir -p "$SITE"
cp -R "$ROOT/web/." "$SITE/"
rm -rf "$SITE/test" "$SITE/bd2ipa.mjs"
find "$SITE" -name .DS_Store -delete

if [ $LOADER = 1 ]; then
  if [ -z "$TAG" ]; then   # --local without a tag: the newest annotated version tag of this repository
    TAG="$(git -C "$ROOT" for-each-ref refs/tags --sort=-v:refname --format='%(objecttype) %(refname:short)' \
           | sed -n -E 's/^tag (v[0-9]+\.[0-9]+\.[0-9]+)$/\1/p' | head -n 1)"
    [ -n "$TAG" ] || die "there is no release tag yet. --no-loader builds the page alone"
  fi
  [[ "$TAG" =~ ^v[0-9]+\.[0-9]+\.[0-9]+$ ]] || die "$TAG is not a version tag (vX.Y.Z)"
  VER="${TAG#v}"
  if [ $LOCAL = 1 ]; then
    REL="$ROOT/release/iBD2ModManager-$VER"
    [ -f "$REL/libbd2modloader-ios.dylib" ] && [ -f "$REL/SHA256SUMS" ] \
      || die "there is no release/iBD2ModManager-$VER. Build it with tools/release.sh $TAG"
    SUMS="$REL/SHA256SUMS"
    echo "loader of $TAG from release/iBD2ModManager-$VER (the local build, for looking only)"
  else
    echo "loader of $TAG from its release on GitLab"
    curl -fsS "$API/releases/$TAG" -o "$WORK/release.json" || die "there is no published release $TAG"
    ZIPURL="$(release_field "$WORK/release.json" "iBD2ModManager-$VER.zip")"
    SUMSURL="$(release_field "$WORK/release.json" SHA256SUMS)"
    [ -n "$ZIPURL" ] && [ -n "$SUMSURL" ] || die "the release $TAG lacks iBD2ModManager-$VER.zip or SHA256SUMS"
    curl -fsSL "$ZIPURL" -o "$WORK/release.zip" || die "could not download iBD2ModManager-$VER.zip"
    curl -fsSL "$SUMSURL" -o "$WORK/SHA256SUMS" || die "could not download SHA256SUMS"
    SUMS="$WORK/SHA256SUMS"
    unzip -q "$WORK/release.zip" -d "$WORK/unzipped"
    DYLIB="$(find "$WORK/unzipped" -type f -name libbd2modloader-ios.dylib | head -n 1)"
    [ -n "$DYLIB" ] || die "iBD2ModManager-$VER.zip has no libbd2modloader-ios.dylib"
    REL="$(dirname "$DYLIB")"
  fi
  WANT="$(awk '$2 == "libbd2modloader-ios.dylib" { print $1 }' "$SUMS")"
  SHA="$(sha256 "$REL/libbd2modloader-ios.dylib")"
  [ -n "$WANT" ] && [ "$WANT" = "$SHA" ] \
    || die "libbd2modloader-ios.dylib ($SHA) is not the file SHA256SUMS lists (${WANT:-no entry})"
  cp "$REL/libbd2modloader-ios.dylib" "$SITE/libbd2modloader.dylib"
  node "$ROOT/tools/versions_json.mjs" --loader-tag "$TAG" --loader-sha256 "$SHA" --out "$SITE/versions.json"
else
  echo "no loader and no versions.json: the page asks for the dylib"
fi

echo "site -> ${SITE#"$PWD"/} ($(find "$SITE" -type f | wc -l | tr -d ' ') files)"
