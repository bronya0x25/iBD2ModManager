#!/bin/bash
# Host-side regression tests for the loader's core modules (no game needed). Each binary runs with a throw-away HOME.
#
#   regtest/run.sh        (needs the Xcode command line tools and python3; builds and runs in $TMPDIR/bd2ml-regtest)
#
# Optional: 7zz on the PATH (brew install sevenzip) makes the 7z fixtures; BD2_RAR_FIXTURE=/path/to/pack.rar, plus
# BD2_RAR_ENCRYPTED=/path/to/password-protected.rar, runs the RAR test. Both are skipped otherwise.
set -e
HERE=$(cd "$(dirname "$0")" && pwd); CORE="$HERE/../core"; OUT=${TMPDIR:-/tmp}/bd2ml-regtest; mkdir -p "$OUT"
clang -O1 -Wall -I"$CORE" "$HERE/harness2.c" "$CORE/registry.c" "$CORE/state.c" "$CORE/modfile.c" "$CORE/api.c" -framework Foundation -lsqlite3 -lz -o "$OUT/harness2"
clang -O1 -Wall -I"$CORE" "$HERE/state_test.c" "$CORE/state.c" "$CORE/modfile.c" -lsqlite3 -o "$OUT/state_test"
clang -O1 -Wall -I"$CORE" "$HERE/log_test.c" "$CORE/registry.c" "$CORE/state.c" "$CORE/modfile.c" "$CORE/api.c" -framework Foundation -lsqlite3 -lz -o "$OUT/log_test"
rm -rf "$OUT/home1" "$OUT/home2" "$OUT/home3"
HOME="$OUT/home1" "$OUT/harness2"
HOME="$OUT/home2" "$OUT/state_test"
HOME="$OUT/home3" "$OUT/log_test"
# the baked-page cache's memo and sweep (core/texcache.c: deleted mods' pages go, shared and switched-off ones stay)
clang -O1 -Wall -I"$CORE" "$HERE/texcache_test.c" "$CORE/texcache.c" -o "$OUT/texcache_test"
"$OUT/texcache_test" "$OUT/texcache"
# the adaptive memory limit (core/memlimit.c: cuts, cooldown, growth back)
clang -O1 -Wall -I"$CORE" "$HERE/memlimit_test.c" "$CORE/memlimit.c" -o "$OUT/memlimit_test"
"$OUT/memlimit_test"
# the Logs page's parser (ui/Sources/LogLine.swift, Foundation only) on the host, with the three-generation fixture
xcrun swiftc -parse-as-library -O "$HERE/logline_test.swift" "$HERE/../ui/Sources/LogLine.swift" -o "$OUT/logline_test"
"$OUT/logline_test" "$HERE/log3gen.txt"
# the update check's reading of versions.json (ui/Sources/UpdateManifest.swift, Foundation only)
xcrun swiftc -parse-as-library -O "$HERE/update_test.swift" "$HERE/../ui/Sources/UpdateManifest.swift" -o "$OUT/update_test"
"$OUT/update_test"
# 7z import (core/sevenzip.c on core/lzma): fixtures are made with 7zz when it is installed (brew install sevenzip)
if command -v 7zz >/dev/null 2>&1; then
  FX="$OUT/7z-fixtures"; rm -rf "$FX" "$OUT/7z-out"; mkdir -p "$FX/src/PackA/char000301" "$OUT/7z-out"
  printf '{"name":"char000301","defaultmix":0.2}' > "$FX/src/PackA/char000301/char000301.modfile"
  head -c 300000 /dev/urandom > "$FX/src/PackA/char000301/char000301.png"
  printf 'readme %s\n' "$(date)" > "$FX/src/PackA/readme.txt"; printf 'not an archive\n' > "$FX/notes.txt"
  (cd "$FX/src" && 7zz a -bso0 -bsp0 "$FX/plain.7z" PackA && 7zz a -bso0 -bsp0 -m0=PPMd "$FX/ppmd.7z" PackA \
     && 7zz a -bso0 -bsp0 -pregtest "$FX/enc.7z" PackA && 7zz a -bso0 -bsp0 -pregtest -mhe=on "$FX/enchdr.7z" PackA)
  clang -O1 -Wall -I"$CORE" "$HERE/sevenzip_test.c" "$CORE/sevenzip.c" "$CORE"/lzma/*.c -DZ7_ST -DZ7_PPMD_SUPPORT -w -o "$OUT/sevenzip_test"
  "$OUT/sevenzip_test" "$FX" "$OUT/7z-out"
else
  echo "sevenzip_test: skipped (7zz not installed)"
fi
# RAR import (core/rar.cpp on core/unrar): no RAR creator exists here, so the fixture is any .rar mod pack named by
# BD2_RAR_FIXTURE (and BD2_RAR_ENCRYPTED for a password-protected .rar); skipped when unset.
if [ -n "${BD2_RAR_FIXTURE:-}" ]; then
  UNRAR=(); while IFS= read -r u; do [ -n "$u" ] && UNRAR+=("$CORE/unrar/$u"); done < "$CORE/unrar/SOURCES.txt"
  clang++ -O1 -std=c++11 -DRARDLL -DSILENT -D_FILE_OFFSET_BITS=64 -D_LARGEFILE_SOURCE -fexceptions -w -I"$CORE" -c "$CORE/rar.cpp" -o "$OUT/rar.o"
  for u in "${UNRAR[@]}"; do clang++ -O1 -std=c++11 -DRARDLL -DSILENT -D_FILE_OFFSET_BITS=64 -D_LARGEFILE_SOURCE -fexceptions -w -c "$u" -o "$OUT/unrar_$(basename "${u%.cpp}").o"; done
  clang -O1 -Wall -I"$CORE" "$HERE/rar_test.c" "$CORE/sevenzip.c" "$CORE"/lzma/*.c -DZ7_ST -DZ7_PPMD_SUPPORT -w "$OUT"/rar.o "$OUT"/unrar_*.o -lc++ -o "$OUT/rar_test"
  rm -rf "$OUT/rar-out"; mkdir -p "$OUT/rar-out"
  "$OUT/rar_test" "$BD2_RAR_FIXTURE" "$OUT/rar-out" ${BD2_RAR_ENCRYPTED:+"$BD2_RAR_ENCRYPTED"}
else
  echo "rar_test: skipped (set BD2_RAR_FIXTURE=/path/to/pack.rar)"
fi
# Spine JSON -> binary (core/skelconv.c, the port of tools/spine_json2skel.py): every fixture under regtest/skel must
# give the same exit code as the Python tool (0 converted, 1 broken, 2 unsupported) and, when converted, the same bytes.
clang -O1 -Wall -I"$CORE" "$HERE/skelconv_test.c" "$CORE/skelconv.c" -o "$OUT/skelconv_test"
rm -rf "$OUT/skel"; mkdir -p "$OUT/skel"; sk_fail=0; sk_n=0
for j in "$HERE"/skel/*.json; do
  b=$(basename "$j" .json); sk_n=$((sk_n+1)); prc=0; crc=0
  python3 -I "$HERE/../tools/spine_json2skel.py" "$j" "$OUT/skel/$b.py.skel" -q 2>/dev/null || prc=$?
  "$OUT/skelconv_test" "$j" "$OUT/skel/$b.c.skel" >/dev/null 2>&1 || crc=$?
  if [ "$prc" != "$crc" ]; then echo "skelconv: $b: the Python tool exits $prc, ours $crc"; sk_fail=1
  elif [ "$prc" = 0 ] && ! cmp -s "$OUT/skel/$b.py.skel" "$OUT/skel/$b.c.skel"; then echo "skelconv: $b: the output differs"; sk_fail=1
  elif [ "$prc" = 0 ] && ! [ -s "$OUT/skel/$b.c.skel" ]; then echo "skelconv: $b: no output"; sk_fail=1; fi
done
if [ $sk_fail = 0 ]; then echo "skelconv_test: ALL OK ($sk_n fixtures)"; else echo "skelconv_test: FAILED"; exit 1; fi
