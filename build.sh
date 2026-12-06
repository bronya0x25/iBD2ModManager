#!/bin/bash
# Build libbd2modloader.dylib (C core + Swift UI, one file) for PlayCover (Mac Catalyst) and/or iOS.
#
#   ./build.sh [macabi|ios|sim|all] [install] [--dev] [--core-only] [--clean]  (-h / --help prints this header)
#
#   macabi  (default) -> out/macabi/libbd2modloader.dylib   install_name = PlayCover loader path (tools/bd2inject.py),
#                                                            ~/Library/Containers/io.playcover.PlayCover/BD2ModLoader/
#   ios               -> out/ios/libbd2modloader.dylib      install_name = @rpath/libbd2modloader.dylib (web/bd2ipa.mjs)
#   sim               -> out/sim/libbd2modloader.dylib      the iOS simulator, for tools/sim_preview.sh only (never a
#                                                            release; the game itself does not run in a simulator)
#   all               -> macabi and ios
#   install           build, then put each target that was built where the game loads it (see "Install" below).
#                     Without a target it means `all install`
#   --dev             a development build, for trying a change quickly (see "Development builds" below)
#   --core-only       ignore ui/ even if it has sources (C core only)
#   --clean           remove out/<target> first
#
# Needs Xcode (the iOS target needs the iPhoneOS SDK, which the command line tools alone do not have) and python3.
#
# Inputs
#   core/*.c, core/*.m           C / Objective-C core (always)            -> clang -Wall, linked with libc++ (UnRAR)
#   core/lzma/*.c                LZMA SDK (7z import; -DZ7_ST -DZ7_PPMD_SUPPORT, warnings off)
#   core/unrar/SOURCES.txt       UnRAR compile units (RAR import; clang++ -std=c++11 -DRARDLL -DSILENT), core/*.cpp wrappers
#   ui/Sources/**/*.swift        the UIKit manager UI (optional; absent => core-only build)
#   ui/Sources/**/*.c|*.m        C/ObjC glue for the UI (e.g. a constructor), only in UI builds
#   ui/**/*.modulemap            module map(s) exposing core/bd2ml.h to Swift (ui/CBD2ML -> `import CBD2ML`). If ui/
#                                has none, build.sh generates `module BD2ML { header "core/bd2ml.h" }` and also passes
#                                core/bd2ml.h as the bridging header, so the C API is visible either way.
#   ui/**/*Bridging-Header.h     optional custom bridging header
#   ui/Resources/*                optional files embedded as out/<target>/gen/BD2EmbeddedResources.swift (none today)
#
# Output checks (the build fails otherwise): platform 6 (macabi) / 2 (ios) / 7 (sim); exports = the bd2ml_* C API (+ bd2ui_*
# in UI builds) and nothing else; every dependency is an OS path (/usr/lib, /System), no @rpath. The checks run on
# the temporary output; out/<target>/libbd2modloader.dylib is replaced (atomic rename) only after all of them passed,
# so a failed build never overwrites the last good dylib that tools/bd2inject.py installs.
#
# Deployment target 15.0: below iOS 15 / Catalyst 15, swiftc back-deploys Swift Concurrency (MainActor, used by the
# UI) through @rpath/libswift_Concurrency.dylib, which nothing ships; from 15.0 it binds to the OS copy in /usr/lib/swift.
#
# Parallel work: the C / C++ files of a target are compiled BD2ML_JOBS at a time (default: every CPU core), the Swift
# compiler gets the same number of threads for its code generation (still one whole-module build), and with more than
# one target (`all`) the targets are built side by side, each one's output printed in one piece when it is done, in the
# order asked. The objects are linked in the sorted order of their sources whatever order they finished in.
# BD2ML_JOBS=1 gives the old one-at-a-time build.
#
# Development builds (--dev): what an Xcode Debug build does for speed, kept optimized. The Swift files are compiled
# per file instead of as one whole module (swiftc -O -incremental, in batches on every core), so only the files a
# change touches are compiled again, and whole-module optimization is given up. The LZMA SDK and UnRAR objects are
# kept from the last development build while their sources and the compiler flags are unchanged; the loader's own C
# files are compiled every time. The state lives in out/<target>/dev/ (--clean removes it). The result is the same
# out/<target>/libbd2modloader.dylib with the same checks. It names itself a development build in the log's session
# header and under Settings > Status (-DBD2ML_DEV_BUILD=1). A release is never built this way: tools/release.sh does
# not pass --dev and refuses a dylib that says so.
#
# Install (`install`): every target is built first, and nothing is installed when a build failed. Then, in the order
# asked:
#   macabi  tools/bd2inject.py install puts the loader into the PlayCover copy of the game. Refused while the game is
#           running, before anything is built: a new loader only loads at the next launch.
#   ios     putting the loader on a device is a signing job of one's own, so this runs a local script when there is one
#           (BD2ML_DEVICE_INSTALL, default private/tools/device_install.sh, not in this repository), with the path of
#           the built dylib as its argument. Without one it names the usual way: patch the game's IPA with
#           web/bd2ipa.mjs, then sign and install it with AltStore or TrollStore.
#   sim     has nothing to install (tools/sim_preview.sh runs the simulator build).
# One install that fails does not stop the next one, and the script ends with an error naming what failed. The game
# is never started. With --dev the development build is what gets installed.
#
# Environment variables: BD2ML_IOS_MIN (default 15.0), BD2ML_CFLAGS, BD2ML_SWIFTFLAGS, BD2ML_LDFLAGS (word-split),
#                        BD2ML_MACABI_INSTALL_NAME, BD2ML_NO_EMBED=1 (skip resource embedding), BD2ML_JOBS,
#                        BD2ML_DEVICE_INSTALL (the script `ios install` runs).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
CORE="$ROOT/core"
UI="$ROOT/ui"
OUT_ROOT="$ROOT/out"
IOS_MIN="${BD2ML_IOS_MIN:-15.0}"
NAME="libbd2modloader.dylib"
MACABI_INSTALL_NAME="${BD2ML_MACABI_INSTALL_NAME:-$HOME/Library/Containers/io.playcover.PlayCover/BD2ModLoader/$NAME}"
IOS_INSTALL_NAME="@rpath/$NAME"
JOBS="${BD2ML_JOBS:-$(sysctl -n hw.ncpu 2>/dev/null || echo 4)}"
case "$JOBS" in ''|*[!0-9]*|0) echo "build.sh: BD2ML_JOBS must be a positive number, not '$JOBS'" >&2; exit 2 ;; esac

TARGETS=()
CORE_ONLY=0
CLEAN=0
DEV=0
INSTALL=0
for a in "$@"; do
  case "$a" in
    macabi|ios|sim) TARGETS+=("$a") ;;
    all) TARGETS+=(macabi ios) ;;
    install) INSTALL=1 ;;
    --dev) DEV=1 ;;
    --core-only) CORE_ONLY=1 ;;
    --clean) CLEAN=1 ;;
    -h|--help) awk 'NR == 1 { next } /^#/ { sub(/^# ?/, ""); print; next } { exit }' "$0"; exit 0 ;;
    *) echo "build.sh: unknown argument '$a' (expected macabi|ios|sim|all|install|--dev|--core-only|--clean; --help for more)" >&2; exit 2 ;;
  esac
done
if [ ${#TARGETS[@]} -eq 0 ]; then
  if [ "$INSTALL" = 1 ]; then TARGETS=(macabi ios); else TARGETS=(macabi); fi
fi

die() { echo "build.sh: error: $*" >&2; exit 1; }
note() { echo "==> $*"; }

# ---- install: what can be refused is refused before the build ---------------------------------------------------------
DEVICE_INSTALL="${BD2ML_DEVICE_INSTALL:-$ROOT/private/tools/device_install.sh}"
game_running() { pgrep -x BrownDustII >/dev/null 2>&1; }
if [ "$INSTALL" = 1 ]; then
  for t in "${TARGETS[@]}"; do
    case "$t" in
      sim) die "sim has nothing to install (tools/sim_preview.sh runs the simulator build)" ;;
      macabi) if game_running; then die "the game is running: quit it, then install (a new loader only loads at the next launch)"; fi ;;
      ios) if [ ! -x "$DEVICE_INSTALL" ] && [ ${#TARGETS[@]} -eq 1 ]; then
             die "no device install script (${DEVICE_INSTALL#$ROOT/}): build with ./build.sh ios, patch the game's IPA with web/bd2ipa.mjs, then sign and install it with AltStore or TrollStore"
           fi ;;
    esac
  done
fi

command -v xcrun >/dev/null || die "xcrun not found (install the Xcode command line tools)"
MACSDK="$(xcrun --sdk macosx --show-sdk-path)"

# ---- collect sources (bash 3.2 compatible: no mapfile) --------------------------------------------------------
collect() {   # collect <array-name> <find args...>; results sorted for reproducible link order
  local __n="$1"; shift
  local __l
  eval "$__n=()"
  while IFS= read -r __l; do eval "$__n+=(\"\$__l\")"; done < <(find "$@" 2>/dev/null | LC_ALL=C sort)
}
collect CORE_SRCS "$CORE" -maxdepth 1 -type f \( -name '*.c' -o -name '*.m' \)
[ ${#CORE_SRCS[@]} -gt 0 ] || die "no C sources in $CORE"
# core/lzma: the LZMA SDK (public domain, 7-zip.org) for 7z import; compiled with its own flags below
if [ -d "$CORE/lzma" ]; then collect LZMA_SRCS "$CORE/lzma" -maxdepth 1 -type f -name '*.c'; CORE_SRCS+=("${LZMA_SRCS[@]}"); fi
# core/unrar: RARLAB's UnRAR (C++), only the compile units named in SOURCES.txt (the rest are #included)
if [ -f "$CORE/unrar/SOURCES.txt" ]; then
  while IFS= read -r __u; do [ -n "$__u" ] && CORE_SRCS+=("$CORE/unrar/$__u"); done < "$CORE/unrar/SOURCES.txt"
fi
collect CORE_CPP "$CORE" -maxdepth 1 -type f -name '*.cpp'; CORE_SRCS+=("${CORE_CPP[@]}")
SWIFT_SRCS=(); UI_C_SRCS=(); UI_MODULEMAPS=(); UI_BRIDGING=()
if [ "$CORE_ONLY" = 0 ] && [ -d "$UI/Sources" ]; then
  collect SWIFT_SRCS -L "$UI/Sources" -type f -name '*.swift'
  collect UI_C_SRCS -L "$UI/Sources" -type f \( -name '*.c' -o -name '*.m' \)
  collect UI_MODULEMAPS "$UI" -type f -name '*.modulemap'
  collect UI_BRIDGING "$UI" -type f -name '*Bridging-Header.h'
fi
if [ "$CORE_ONLY" = 0 ] && [ ${#SWIFT_SRCS[@]} -eq 0 ]; then
  note "ui/Sources has no .swift files yet -> core-only build"
  CORE_ONLY=1
fi
[ ${#UI_BRIDGING[@]} -le 1 ] || die "more than one *Bridging-Header.h under ui/: ${UI_BRIDGING[*]}"

STAMP="$(date +%Y%m%d-%H%M%S)"

# ---- embedded resources -> Swift source --------------------------------------------------------------------------
gen_resources() {   # gen_resources <out.swift>
  python3 - "$UI/Resources" "$1" <<'PY'
import base64, os, sys
src, out = sys.argv[1], sys.argv[2]
names = sorted(n for n in os.listdir(src) if not n.startswith(".") and os.path.isfile(os.path.join(src, n))) if os.path.isdir(src) else []
lines = ["// GENERATED by build.sh from ui/Resources -- do not edit.", "import Foundation", "",
         "enum BD2EmbeddedResources {",
         "    static let names: [String] = [" + ", ".join('"%s"' % n.replace("\\", "\\\\").replace('"', '\\"') for n in names) + "]",
         "    /// Raw bytes of ui/Resources/<name>, or nil if no such resource was embedded.",
         "    static func data(_ name: String) -> Data? {", "        switch name {"]
bodies = []
for i, n in enumerate(names):
    raw = open(os.path.join(src, n), "rb").read()
    key = n.replace("\\", "\\\\").replace('"', '\\"')
    try:
        text = raw.decode("utf-8")
        if "\r" in text or "\0" in text: raise ValueError
        h = 1
        while ('"""' + "#" * h) in text or ("\\" + "#" * h) in text: h += 1
        lines.append('        case "%s": return Data(r%d.utf8)' % (key, i))
        bodies.append("    private static let r%d: String = %s\"\"\"\n%s\n\"\"\"%s" % (i, "#" * h, text, "#" * h))
    except ValueError:
        lines.append('        case "%s": return Data(base64Encoded: r%d)' % (key, i))
        bodies.append('    private static let r%d: String = "%s"' % (i, base64.b64encode(raw).decode()))
lines += ["        default: return nil", "        }", "    }",
          "    static func string(_ name: String) -> String? { data(name).flatMap { String(data: $0, encoding: .utf8) } }"]
lines += bodies + ["}", ""]
text = "\n".join(lines)
try: same = open(out, encoding="utf-8").read() == text
except OSError: same = False
if not same:
    tmp = out + ".tmp"
    open(tmp, "w", encoding="utf-8").write(text)
    os.replace(tmp, out)
print("    embedded %d resource(s): %s" % (len(names), ", ".join(names) or "-"))
PY
}

# ---- development builds: the Swift driver's output file map --------------------------------------------------------
swift_file_map() {   # swift_file_map <dir> <sources...>: writes <dir>/output-file-map.json, prints the object paths in order
  python3 - "$@" <<'PY'
import json, os, sys
sw, srcs = sys.argv[1], sys.argv[2:]
m = {"": {"swift-dependencies": os.path.join(sw, "module.swiftdeps")}}
for i, s in enumerate(srcs):
    b = os.path.join(sw, "%03d_%s" % (i, os.path.splitext(os.path.basename(s))[0]))
    m[s] = {"object": b + ".o", "swift-dependencies": b + ".swiftdeps", "diagnostics": b + ".dia"}
    print(b + ".o")
text = json.dumps(m, indent=1)
path = os.path.join(sw, "output-file-map.json")
try: same = open(path, encoding="utf-8").read() == text
except OSError: same = False
if not same: open(path, "w", encoding="utf-8").write(text)
PY
}

# ---- one target ----------------------------------------------------------------------------------------------------
build_target() {
  local T="$1" XSDK SDK TRIPLE INSTALL_NAME
  case "$T" in
    macabi)
      XSDK=macosx; SDK="$MACSDK"; TRIPLE="arm64-apple-ios${IOS_MIN}-macabi"; INSTALL_NAME="$MACABI_INSTALL_NAME" ;;
    ios)
      XSDK=iphoneos; SDK="$(xcrun --sdk iphoneos --show-sdk-path 2>/dev/null)" || die "iPhoneOS SDK not found (needs full Xcode)"
      TRIPLE="arm64-apple-ios${IOS_MIN}"; INSTALL_NAME="$IOS_INSTALL_NAME" ;;
    sim)
      XSDK=iphonesimulator; SDK="$(xcrun --sdk iphonesimulator --show-sdk-path 2>/dev/null)" || die "iPhoneSimulator SDK not found (needs full Xcode)"
      TRIPLE="arm64-apple-ios${IOS_MIN}-simulator"; INSTALL_NAME="$IOS_INSTALL_NAME" ;;
  esac
  local OUT="$OUT_ROOT/$T" OBJ="$OUT_ROOT/$T/obj" GEN="$OUT_ROOT/$T/gen"
  [ "$CLEAN" = 1 ] && rm -rf "$OUT"
  if [ "$DEV" = 1 ]; then OBJ="$OUT/dev/obj"; GEN="$OUT/dev/gen"; mkdir -p "$OBJ" "$GEN" "$OUT/dev/swift"   # kept between development builds
  else rm -rf "$OBJ" "$GEN"; mkdir -p "$OBJ" "$GEN"; fi

  local MODE="core + ui (${#SWIFT_SRCS[@]} swift file(s))"; [ "$CORE_ONLY" = 1 ] && MODE="core-only"
  [ "$DEV" = 1 ] && MODE="$MODE, development build"
  note "[$T] $TRIPLE, $MODE"

  # common C flags. Catalyst also needs the iOSSupport headers for UIKit-flavoured ObjC glue.
  local CFLAGS=(-target "$TRIPLE" -isysroot "$SDK" -O2 -Wall -fno-common
                -I "$CORE" "-DBD2ML_BUILD_STAMP=\"$STAMP\"" "-DBD2ML_TARGET_$(echo "$T" | tr a-z A-Z)=1")
  if [ "$T" = macabi ]; then
    CFLAGS+=(-iframework "$SDK/System/iOSSupport/System/Library/Frameworks" -isystem "$SDK/System/iOSSupport/usr/include")
  fi
  [ "$DEV" = 1 ] && CFLAGS+=(-DBD2ML_DEV_BUILD=1)
  # shellcheck disable=SC2206
  [ -n "${BD2ML_CFLAGS:-}" ] && CFLAGS+=($BD2ML_CFLAGS)
  # development builds keep the third-party objects while this line (compiler, target, SDK, extra flags) is the same
  local KEEP=0 KEPT=0 KEY=""
  if [ "$DEV" = 1 ]; then
    KEY="$(xcrun --sdk "$XSDK" clang --version | head -1) | $TRIPLE | $SDK | ${BD2ML_CFLAGS:-}"
    [ "$(cat "$OBJ/.key" 2>/dev/null)" = "$KEY" ] && KEEP=1
  fi

  # JOBS compilers at a time: each one's output goes to a file beside its object and is printed afterwards, in the order
  # of the sources, so warnings read the same from build to build. A compiler that failed fails the build after all
  # were waited for. PIDS runs parallel to C_SRCS (0 = an object kept from the last development build).
  local OBJS=() src o i=0 HAS_OBJC=0 PIDS=() head=0 FAILED=() head_skip=0
  cc_wait() { if [ "${PIDS[$head]}" != 0 ]; then wait "${PIDS[$head]}" || FAILED+=("${C_SRCS[$head]}"); fi; head=$((head + 1)); }
  local C_SRCS=("${CORE_SRCS[@]}")
  [ "$CORE_ONLY" = 0 ] && [ ${#UI_C_SRCS[@]} -gt 0 ] && C_SRCS+=("${UI_C_SRCS[@]}")
  for src in "${C_SRCS[@]}"; do
    i=$((i + 1))
    o="$OBJ/$(printf '%02d' $i)_$(basename "${src%.*}").o"
    local EXTRA=()
    local CC=clang
    case "$src" in
      *.m) EXTRA=(-fobjc-arc -fmodules); HAS_OBJC=1 ;;
      */lzma/*) EXTRA=(-DZ7_ST -DZ7_PPMD_SUPPORT -w) ;;   # LZMA SDK: single-threaded, PPMd on, its warnings are not ours
      */unrar/*.cpp) CC=clang++; EXTRA=(-std=c++11 -DRARDLL -DSILENT -D_FILE_OFFSET_BITS=64 -D_LARGEFILE_SOURCE -fexceptions -w) ;;   # UnRAR as a library
      *.cpp) CC=clang++; EXTRA=(-std=c++11 -DRARDLL -DSILENT -D_FILE_OFFSET_BITS=64 -D_LARGEFILE_SOURCE -fexceptions) ;;   # core/rar.cpp includes unrar/rar.hpp
    esac
    case "$src" in */lzma/*|*/unrar/*)
      if [ "$KEEP" = 1 ] && [ -s "$o" ] && [ "$o" -nt "$src" ]; then OBJS+=("$o"); PIDS+=(0); KEPT=$((KEPT + 1)); head_skip=1; else head_skip=0; fi ;;
      *) head_skip=0 ;;
    esac
    if [ "$head_skip" = 1 ]; then continue; fi
    echo "    cc   ${src#$ROOT/}"
    xcrun --sdk "$XSDK" $CC "${CFLAGS[@]}" ${EXTRA[@]+"${EXTRA[@]}"} -c "$src" -o "$o" > "$o.log" 2>&1 &
    PIDS+=($!); OBJS+=("$o")
    if [ $(( ${#PIDS[@]} - head )) -ge "$JOBS" ]; then cc_wait; fi
  done
  while [ "$head" -lt ${#PIDS[@]} ]; do cc_wait; done
  for o in "${OBJS[@]}"; do [ -s "$o.log" ] && cat "$o.log" >&2; rm -f "$o.log"; done
  [ ${#FAILED[@]} -eq 0 ] || die "${#FAILED[@]} file(s) did not compile: ${FAILED[*]#$ROOT/}"
  [ "$KEPT" -gt 0 ] && echo "    cc   $KEPT third-party file(s) unchanged since the last development build, kept"
  [ "$DEV" = 1 ] && printf '%s' "$KEY" > "$OBJ/.key"

  # Export only the C API (and the UI's C entry points): keeps Swift and internal symbols out of the export table,
  # so nothing of ours can interpose on the game's symbols (and dlsym(RTLD_DEFAULT, "il2cpp_*") finds the engine's).
  local EXPORTS="$OBJ/exports.txt"
  printf '_bd2ml_*\n' > "$EXPORTS"
  [ "$CORE_ONLY" = 0 ] && printf '_bd2ui_*\n' >> "$EXPORTS"
  local LDLIBS=(-lc++ -lz -lsqlite3 -lobjc -framework CoreFoundation -framework Foundation -framework CoreGraphics -framework ImageIO)   # ImageIO/CoreGraphics: PNG decode on the CPU (texture policy)   # -lobjc: Objective-C runtime calls (core/bd2modloader.c)
  [ "$HAS_OBJC" = 1 ] && LDLIBS+=(-lobjc)
  # shellcheck disable=SC2206
  [ -n "${BD2ML_LDFLAGS:-}" ] && LDLIBS+=($BD2ML_LDFLAGS)
  local TMP="$OUT/.$NAME.tmp"
  rm -f "$TMP"
  BD2_TMP_OUT="$TMP"
  trap 'rm -f "$BD2_TMP_OUT"' EXIT   # a failed check (die) never leaves the temp file behind

  if [ "$CORE_ONLY" = 1 ]; then
    echo "    ld   $NAME (clang)"
    xcrun --sdk "$XSDK" clang -target "$TRIPLE" -isysroot "$SDK" -dynamiclib "${OBJS[@]}" "${LDLIBS[@]}" \
      -Wl,-dead_strip_dylibs -Wl,-exported_symbols_list,"$EXPORTS" -install_name "$INSTALL_NAME" -o "$TMP"
  else
    local SWIFTFLAGS=(-target "$TRIPLE" -sdk "$SDK" -O -parse-as-library -module-name BD2ModLoaderUI
                      -I "$CORE" -framework UIKit -framework SwiftUI)
    [ "$DEV" = 0 ] && SWIFTFLAGS+=(-wmo)
    if [ "$T" = macabi ]; then
      SWIFTFLAGS+=(-Fsystem "$SDK/System/iOSSupport/System/Library/Frameworks"
                   -I "$SDK/System/iOSSupport/usr/include" -I "$SDK/System/iOSSupport/usr/lib/swift"
                   -L "$SDK/System/iOSSupport/usr/lib")
    fi
    # Clang module cache per configuration: core/bd2ml.h includes an optional header only when it exists (__has_include),
    # which the cache does not track, so one shared cache would hand a build the other configuration's CBD2ML module.
    local MC="$OUT/ModuleCache.$([ -e "$CORE/private/ext.h" ] && echo ext || echo base)"
    # Each PCM records the cache path it was built under, so a moved checkout makes clang reject the old cache:
    # remember the root the cache was built for and start over when it changes.
    if [ -d "$MC" ] && [ "$(cat "$MC/.root" 2>/dev/null)" != "$ROOT" ]; then rm -rf "$MC"; fi
    mkdir -p "$MC" && printf '%s' "$ROOT" > "$MC/.root"
    SWIFTFLAGS+=(-module-cache-path "$MC")
    # module map: ui's own, else a generated `module BD2ML`
    local mm
    if [ ${#UI_MODULEMAPS[@]} -gt 0 ]; then
      for mm in "${UI_MODULEMAPS[@]}"; do
        if [ "$(basename "$mm")" = module.modulemap ]; then SWIFTFLAGS+=(-I "$(dirname "$mm")")
        else SWIFTFLAGS+=(-Xcc "-fmodule-map-file=$mm"); fi
        echo "    map  ${mm#$ROOT/}"
      done
    else
      mkdir -p "$GEN/modules/BD2ML"
      printf 'module BD2ML {\n    header "%s"\n    export *\n}\n' "$CORE/bd2ml.h" > "$GEN/modules/BD2ML/module.modulemap"
      SWIFTFLAGS+=(-I "$GEN/modules/BD2ML")
      echo "    map  (generated) module BD2ML -> core/bd2ml.h"
    fi
    if [ ${#UI_BRIDGING[@]} -eq 1 ]; then SWIFTFLAGS+=(-import-objc-header "${UI_BRIDGING[0]}")
    elif [ ${#UI_MODULEMAPS[@]} -eq 0 ]; then SWIFTFLAGS+=(-import-objc-header "$CORE/bd2ml.h"); fi
    # one whole-module build as before, its code generation on JOBS threads (a development build is per file instead)
    [ "$DEV" = 0 ] && [ "$JOBS" -gt 1 ] && SWIFTFLAGS+=(-num-threads "$JOBS")
    # shellcheck disable=SC2206
    [ -n "${BD2ML_SWIFTFLAGS:-}" ] && SWIFTFLAGS+=($BD2ML_SWIFTFLAGS)

    local GEN_SWIFT=()
    if [ -f "$UI/Sources/Resources.generated.swift" ]; then
      echo "    res  ui/Sources/Resources.generated.swift (pre-generated, used as is instead of ui/Resources)"
    elif [ "${BD2ML_NO_EMBED:-0}" != 1 ]; then
      gen_resources "$GEN/BD2EmbeddedResources.swift"
      GEN_SWIFT=("$GEN/BD2EmbeddedResources.swift")
    fi
    if [ "$DEV" = 1 ]; then
      # per file, incremental: the driver keeps one object and one dependency record per source in out/<target>/dev/swift
      # (named in the output file map) and compiles only what a change touches, in batches on JOBS cores. Then one link.
      local SW="$OUT/dev/swift" SWIFT_OBJS=() l
      while IFS= read -r l; do SWIFT_OBJS+=("$l"); done < <(swift_file_map "$SW" "${SWIFT_SRCS[@]}" ${GEN_SWIFT[@]+"${GEN_SWIFT[@]}"})
      [ ${#SWIFT_OBJS[@]} -gt 0 ] || die "the Swift output file map was not written"
      echo "    swift ${#SWIFT_OBJS[@]} file(s), per file, only what changed (development build)"
      (cd "$SW" && xcrun --sdk "$XSDK" swiftc "${SWIFTFLAGS[@]}" -incremental -enable-batch-mode -j "$JOBS" \
        -output-file-map "$SW/output-file-map.json" -c "${SWIFT_SRCS[@]}" ${GEN_SWIFT[@]+"${GEN_SWIFT[@]}"})
      echo "    ld   $NAME (swiftc)"
      xcrun --sdk "$XSDK" swiftc "${SWIFTFLAGS[@]}" -emit-library "${SWIFT_OBJS[@]}" "${OBJS[@]}" "${LDLIBS[@]}" \
        -Xlinker -dead_strip_dylibs -Xlinker -exported_symbols_list -Xlinker "$EXPORTS" \
        -Xlinker -install_name -Xlinker "$INSTALL_NAME" -o "$TMP"
    else
      for src in "${SWIFT_SRCS[@]}"; do echo "    swift ${src#$ROOT/}"; done
      echo "    ld   $NAME (swiftc)"
      (cd "$OBJ" && xcrun --sdk "$XSDK" swiftc "${SWIFTFLAGS[@]}" -emit-library \
        "${SWIFT_SRCS[@]}" ${GEN_SWIFT[@]+"${GEN_SWIFT[@]}"} "${OBJS[@]}" "${LDLIBS[@]}" \
        -Xlinker -dead_strip_dylibs -Xlinker -exported_symbols_list -Xlinker "$EXPORTS" \
        -Xlinker -install_name -Xlinker "$INSTALL_NAME" -o "$TMP")
    fi
  fi

  codesign -f -s - -i libbd2modloader "$TMP" 2>/dev/null || die "codesign failed for $TMP"

  # ---- sanity checks, on the temporary file (the previous good build stays in place until they all pass)
  local DYLIB="$TMP"
  local PLAT; PLAT="$(otool -l "$DYLIB" | awk '/LC_BUILD_VERSION/{f=1} f&&/platform/{print $2; exit}')"
  local WANT=6; [ "$T" = ios ] && WANT=2; [ "$T" = sim ] && WANT=7
  [ "$PLAT" = "$WANT" ] || die "$NAME has platform '$PLAT', expected $WANT"
  echo "--- otool -L ($T)"
  otool -L "$DYLIB" | tail -n +3
  local BAD
  BAD="$(otool -L "$DYLIB" | tail -n +3 | awk '{print $1}' | grep -v -E '^(/usr/lib/|/System/)' || true)"
  [ -z "$BAD" ] || die "non-system dependencies (would not be found at runtime): $BAD"
  echo "--- exports ($T)"
  local EXP; EXP="$(nm -gU "$DYLIB" | awk '{print $3}' | sort)"
  echo "$EXP" | tr '\n' ' '; echo
  local API
  for API in bd2ml_base_dir bd2ml_mods_dir bd2ml_log_path bd2ml_get_status bd2ml_rescan bd2ml_list_mods \
             bd2ml_set_enabled bd2ml_restore bd2ml_seen_assets bd2ml_log_tail bd2ml_log bd2ml_free bd2ml_set_ui_ready_callback \
             bd2ml_is_paused bd2ml_set_paused bd2ml_status_detail \
             bd2ml_set_enabled_many bd2ml_release_unused bd2ml_choose; do
    echo "$EXP" | grep -qx "_$API" || die "$DYLIB does not export $API"
  done
  if [ "$CORE_ONLY" = 0 ]; then echo "$EXP" | grep -qx "_bd2ui_bootstrap" || die "$DYLIB does not export bd2ui_bootstrap"; fi
  local EXTRA; EXTRA="$(echo "$EXP" | grep -v -E '^_bd2(ml|ui)_' || true)"
  [ -z "$EXTRA" ] || die "unexpected exports: $EXTRA"

  mv -f "$TMP" "$OUT/$NAME"   # atomic, only after every check passed (bd2inject.py may be copying the previous build)
  trap - EXIT
  DYLIB="$OUT/$NAME"
  echo "    out  ${DYLIB#$ROOT/}  ($(stat -f %z "$DYLIB") bytes, platform $PLAT, build $(xcrun dwarfdump --uuid "$DYLIB" | awk '{ print $2; exit }'), sha256 $(shasum -a 256 "$DYLIB" | cut -c1-16)…)"
  echo "    id   $(otool -D "$DYLIB" | tail -n +2)"
  echo
  BUILT_OK=1
}
BUILT_OK=0   # set at the very end of build_target: a target whose function stopped early for any reason has failed

if [ ${#TARGETS[@]} -eq 1 ] || [ "$JOBS" -eq 1 ]; then
  for t in "${TARGETS[@]}"; do BUILT_OK=0; build_target "$t"; [ "$BUILT_OK" = 1 ] || die "the build of $t stopped before its end"; done
else
  # side by side: each target in a shell of its own, its output kept in a file and printed in one piece, in order
  note "building ${TARGETS[*]} side by side (their output follows as each is done)"
  TPIDS=(); TLOGS=(); TFAIL=()
  for t in "${TARGETS[@]}"; do
    mkdir -p "$OUT_ROOT/$t"; TLOGS+=("$OUT_ROOT/$t/build.log")
    ( BUILT_OK=0; build_target "$t"; [ "$BUILT_OK" = 1 ] ) > "$OUT_ROOT/$t/build.log" 2>&1 &
    TPIDS+=($!)
  done
  for n in "${!TARGETS[@]}"; do
    wait "${TPIDS[$n]}" || TFAIL+=("${TARGETS[$n]}")
    cat "${TLOGS[$n]}"
  done
  [ ${#TFAIL[@]} -eq 0 ] || die "failed: ${TFAIL[*]}"
fi

# ---- install ---------------------------------------------------------------------------------------------------------
if [ "$INSTALL" = 1 ]; then
  IFAIL=(); IDONE=""
  for t in "${TARGETS[@]}"; do
    case " $IDONE " in *" $t "*) continue ;; esac   # `all macabi install` names a target twice: once is enough
    IDONE="$IDONE $t"
    case "$t" in
      macabi)
        note "[macabi] install into PlayCover (tools/bd2inject.py install)"
        if game_running; then echo "build.sh: the game was started meanwhile: not installed" >&2; IFAIL+=(macabi)
        elif ! python3 "$ROOT/tools/bd2inject.py" install --dylib "$OUT_ROOT/macabi/$NAME"; then IFAIL+=(macabi); fi ;;
      ios)
        if [ -x "$DEVICE_INSTALL" ]; then
          note "[ios] install on devices (${DEVICE_INSTALL#$ROOT/})"
          "$DEVICE_INSTALL" "$OUT_ROOT/ios/$NAME" || IFAIL+=(ios)
        else
          note "[ios] built, not installed: there is no device install script (${DEVICE_INSTALL#$ROOT/}). Patch the game's IPA with web/bd2ipa.mjs, then sign and install it with AltStore or TrollStore"
        fi ;;
    esac
    echo
  done
  [ ${#IFAIL[@]} -eq 0 ] || die "not installed: ${IFAIL[*]}"
fi
