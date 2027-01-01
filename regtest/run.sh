#!/bin/bash
# Host-side regression tests for the loader's core modules (no game needed). Each binary runs with a throw-away HOME.
#
#   regtest/run.sh        (needs the Xcode command line tools and python3; builds and runs in $TMPDIR/bd2ml-regtest)
#
# Optional: 7zz on the PATH (brew install sevenzip) makes the 7z fixtures; BD2_RAR_FIXTURE=/path/to/pack.rar, plus
# BD2_RAR_ENCRYPTED=/path/to/password-protected.rar, runs the RAR test. Both are skipped otherwise.
set -e
HERE=$(cd "$(dirname "$0")" && pwd); CORE="$HERE/../core"; OUT=${TMPDIR:-/tmp}/bd2ml-regtest; mkdir -p "$OUT"
clang -O1 -Wall -I"$CORE" "$HERE/harness2.c" "$CORE/registry.c" "$CORE/state.c" "$CORE/modfile.c" "$CORE/api.c" "$CORE/level.c" "$CORE/storage.c" "$CORE/texcache.c" -framework Foundation -lsqlite3 -lz -o "$OUT/harness2"
clang -O1 -Wall -I"$CORE" "$HERE/state_test.c" "$CORE/state.c" "$CORE/modfile.c" -lsqlite3 -o "$OUT/state_test"
clang -O1 -Wall -I"$CORE" "$HERE/log_test.c" "$CORE/registry.c" "$CORE/state.c" "$CORE/modfile.c" "$CORE/api.c" "$CORE/level.c" "$CORE/storage.c" "$CORE/texcache.c" -framework Foundation -lsqlite3 -lz -o "$OUT/log_test"
rm -rf "$OUT/home1" "$OUT/home2" "$OUT/home3"
HOME="$OUT/home1" "$OUT/harness2"
HOME="$OUT/home1" "$OUT/harness2" moved   # the same HOME again, as the next launch: folders moved meanwhile keep their switch
HOME="$OUT/home2" "$OUT/state_test"
HOME="$OUT/home3" "$OUT/log_test"
# Game Tweaks preferences and local art and voice catalogs
clang -O1 -Wall -I"$CORE" "$HERE/level_test.c" "$CORE/state.c" "$CORE/level.c" -lsqlite3 -o "$OUT/level_test"
HOME="$OUT" "$OUT/level_test"
# the baked-page cache's memo and sweep (core/texcache.c: deleted mods' pages go, shared and switched-off ones stay)
clang -O1 -Wall -I"$CORE" "$HERE/texcache_test.c" "$CORE/texcache.c" -o "$OUT/texcache_test"
"$OUT/texcache_test" "$OUT/texcache"
# what each mod and its cache files take, and the pruning of the caches by mod (core/storage.c with core/texcache.c)
clang -O1 -Wall -I"$CORE" "$HERE/storage_test.c" "$CORE/storage.c" "$CORE/texcache.c" -o "$OUT/storage_test"
"$OUT/storage_test" "$OUT/storage"
# the adaptive memory limit (core/memlimit.c: cuts, cooldown, growth back)
clang -O1 -Wall -I"$CORE" "$HERE/memlimit_test.c" "$CORE/memlimit.c" -o "$OUT/memlimit_test"
"$OUT/memlimit_test"
# the Logs page's parser (ui/Sources/LogLine.swift, Foundation only) on the host, with the three-generation fixture
xcrun swiftc -parse-as-library -O "$HERE/logline_test.swift" "$HERE/../ui/Sources/LogLine.swift" -o "$OUT/logline_test"
"$OUT/logline_test" "$HERE/log3gen.txt"
# update manifest parsing and mirror fallback
xcrun swiftc -parse-as-library -O "$HERE/update_test.swift" "$HERE/../ui/Sources/"{ProjectSite,UpdateManifest,UpdateFeed}.swift -o "$OUT/update_test"
"$OUT/update_test"
# the Mods tab's folder outline (ui/Sources/ModTree.swift, Foundation only)
xcrun swiftc -parse-as-library -O "$HERE/modtree_test.swift" "$HERE/../ui/Sources/ModTree.swift" -o "$OUT/modtree_test"
"$OUT/modtree_test" | tail -1
# the storage page's arithmetic (ui/Sources/ModStorage.swift, Foundation only): what a deletion and a prune free when mods share cache files
xcrun swiftc -parse-as-library -O "$HERE/modstorage_test.swift" "$HERE/../ui/Sources/ModStorage.swift" -o "$OUT/modstorage_test"
"$OUT/modstorage_test" | tail -1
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
# Spine 4.1 binary -> 4.2 binary (core/skelconv.c bd2_skel_41to42, the port of tools/spine_skel41to42.py) and
# bd2_skel_version. The inputs are the 4.1 binaries just made from the fixtures (ours for our converter, the Python
# tool's for the Python tool), ok_full42 once more without its editor data, and the skeletons skelconv_test builds by
# hand (--synth: string tables, references and numbers that no JSON gives). Every one must give the same exit code as the
# Python tool (0 converted, 1 broken, 2 the 4.2 binary cannot carry it) and, when converted, the same bytes.
rm -rf "$OUT/skel42"; mkdir -p "$OUT/skel42"; s2_fail=0; s2_n=0; s2_ok=0
said() { "$@" > "$OUT/skel42/said.log" 2>&1 || { cat "$OUT/skel42/said.log"; s2_fail=1; }; tail -1 "$OUT/skel42/said.log"; }   # runs a check: all it said when it fails, else its last line
said "$OUT/skelconv_test" --selftest
"$OUT/skelconv_test" --synth "$OUT/skel42" >/dev/null
python3 -I "$HERE/../tools/spine_json2skel.py" "$HERE/skel/ok_full42.json" "$OUT/skel42/ok_full42_essential.skel" --strip-nonessential -q
for s in "$OUT"/skel/*.c.skel "$OUT"/skel42/*.skel; do
  b=$(basename "$s" .skel); p="$s"; case "$s" in *.c.skel) p="${s%.c.skel}.py.skel" ;; esac
  s2_n=$((s2_n+1)); prc=0; crc=0
  python3 -I "$HERE/../tools/spine_skel41to42.py" "$p" "$OUT/skel42/$b.py42" -q 2>/dev/null || prc=$?
  "$OUT/skelconv_test" --to42 "$s" "$OUT/skel42/$b.c42" >/dev/null 2>&1 || crc=$?
  if [ "$prc" != "$crc" ]; then echo "skelconv 4.2: $b: the Python tool exits $prc, ours $crc"; s2_fail=1
  elif [ "$prc" = 0 ] && ! cmp -s "$OUT/skel42/$b.py42" "$OUT/skel42/$b.c42"; then echo "skelconv 4.2: $b: the output differs"; s2_fail=1
  elif [ "$prc" = 0 ] && ! [ -s "$OUT/skel42/$b.c42" ]; then echo "skelconv 4.2: $b: no output"; s2_fail=1
  elif [ "$prc" = 0 ]; then s2_ok=$((s2_ok+1)); "$OUT/skelconv_test" --mutants "$s" "$OUT/skel42/$b.pack" 500 >/dev/null; fi
done
[ "$s2_ok" -ge 12 ] || { echo "skelconv 4.2: only $s2_ok of $s2_n skeletons convert"; s2_fail=1; }
said "$OUT/skelconv_test" --versions 401 "$HERE"/skel/ok_*.json "$OUT"/skel/ok_*.c.skel
said "$OUT/skelconv_test" --versions 402 "$OUT"/skel42/*.c42
# Damaged input: 500 copies of every skeleton that converts, each with a few bytes changed or its end cut off
# (--mutants wrote them, with our result for each). The Python tool must give the same result and the same bytes.
python3 -I - "$HERE/../tools/spine_skel41to42.py" "$OUT"/skel42/*.pack <<'EOF' || s2_fail=1
import importlib.util, sys, zlib
spec = importlib.util.spec_from_file_location("skel41to42", sys.argv[1]); tool = importlib.util.module_from_spec(spec); spec.loader.exec_module(tool)
total = bad = 0; by = [0, 0, 0]
for pack in sys.argv[2:]:
    data = open(pack, "rb").read()
    for i, line in enumerate(open(pack + ".tsv")):
        off, n, rc, outlen, crc = (int(x) for x in line.split())
        try: out = tool.convert(data[off:off + n]); theirs = (0, len(out), zlib.crc32(out))
        except tool.Unsupported: theirs = (2, 0, 0)
        except Exception: theirs = (1, 0, 0)               # Broken, or anything else the tool would die of: exit 1
        total += 1; by[theirs[0]] += 1
        if theirs != (rc, outlen, crc):
            bad += 1
            if bad <= 10: print("skelconv 4.2: %s copy %d: the Python tool gives %s, ours %s" % (pack, i, theirs, (rc, outlen, crc)))
print("skelconv 4.2: %d damaged copies: %d convert, %d broken, %d that 4.2 cannot carry; %d where the two tools differ" % (total, by[0], by[1], by[2], bad))
sys.exit(1 if bad or not total else 0)
EOF
# The Python tool's folder mode: a tree with a binary, a JSON, a JSON skeleton beside a .skel of its name (the JSON is
# the one taken), a JSON that is no skeleton beside a .skel of its name (the .skel is), a skeleton that is already 4.2,
# a cut one, a texture and a hidden file. On one worker and on three it must write the bytes the single-file runs above
# wrote, exit 1 and name the cut one. With --copy the rest comes over as it is, except the JSON skeletons and the .skel
# a JSON stands in for. An output folder inside the input is refused.
F="$OUT/skel42/folder"; rm -rf "$F"; mkdir -p "$F/in/a/deep" "$F/in/b" "$F/in/c" "$F/in/d" "$F/in/e"
cp "$OUT/skel/ok_hash_neg.py.skel" "$F/in/e/pose.skel"; echo '{"name": "notes"}' > "$F/in/e/pose.json"
cp "$OUT/skel/ok_full.py.skel" "$F/in/a/deep/full.skel"; echo atlas > "$F/in/a/deep/full.atlas"
cp "$HERE/skel/ok_full42.json" "$F/in/b/full42.json"; echo '{"name": "a mod"}' > "$F/in/b/info.json"
cp "$HERE/skel/ok_minimal.json" "$F/in/c/twin.json"; cp "$OUT/skel/ok_escapes.py.skel" "$F/in/c/twin.skel"
cp "$OUT/skel42/ok_full.c.py42" "$F/in/d/new.skel"; head -c 100 "$OUT/skel/ok_full.py.skel" > "$F/in/d/cut.skel"
cp "$F/in/d/cut.skel" "$F/in/d/.hidden.skel"
fo() { echo "skelconv 4.2 folder: $*"; s2_fail=1; }
folder_run() {   # <name> <options...>: one run into $F/<name>, checked against the single-file results
  local o="$F/$1" rc=0; shift
  python3 -I "$HERE/../tools/spine_skel41to42.py" "$F/in" "$o" "$@" -q > "$o.log" 2>&1 || rc=$?
  [ "$rc" = 1 ] || fo "$o: exit $rc, not 1"
  grep -q "d/cut.skel: broken" "$o.log" || fo "$o: the cut skeleton is not named"
  cmp -s "$o/a/deep/full.skel" "$OUT/skel42/ok_full.c.py42" || fo "$o: full.skel differs"
  cmp -s "$o/b/full42.skel" "$OUT/skel42/ok_full42.c.py42" || fo "$o: full42.skel differs"
  cmp -s "$o/c/twin.skel" "$OUT/skel42/ok_minimal.c.py42" || fo "$o: twin.skel is not the JSON's skeleton"
  cmp -s "$o/e/pose.skel" "$OUT/skel42/ok_hash_neg.c.py42" || fo "$o: pose.skel differs"
}
folder_run one -j 1; folder_run three -j 3 --copy
[ "$(find "$F/one" -type f | wc -l | tr -d ' ')" = 4 ] || fo "one worker: not exactly the four skeletons"
for f in a/deep/full.atlas b/info.json d/new.skel d/cut.skel e/pose.json; do cmp -s "$F/in/$f" "$F/three/$f" || fo "--copy: $f is not copied"; done
[ "$(find "$F/three" -type f | wc -l | tr -d ' ')" = 9 ] || fo "--copy: not exactly nine files"
rc=0; python3 -I "$HERE/../tools/spine_skel41to42.py" "$F/in" "$F/in/out" -q >/dev/null 2>&1 || rc=$?
{ [ "$rc" = 1 ] && [ ! -e "$F/in/out" ]; } || fo "an output folder inside the input is not refused"
# The same converter under the address and undefined-behaviour sanitizers, its allocations counted (-DSKELCONV_TRACK):
# every skeleton above cut at every offset and damaged 3000 times. Every answer must be 0, 1 or 2, within the limits
# on time and memory, with nothing read outside the input and nothing left allocated.
clang -O1 -g -Wall -fsanitize=address,undefined -fno-sanitize-recover=undefined -DSKELCONV_TRACK -I"$CORE" "$HERE/skelconv_test.c" -o "$OUT/skelconv_robust"
said "$OUT/skelconv_robust" --selftest
said "$OUT/skelconv_robust" --robust 3000 "$OUT"/skel/*.c.skel "$OUT"/skel42/*.skel
if [ $s2_fail = 0 ]; then echo "skelconv_test 4.1 -> 4.2: ALL OK ($s2_n skeletons, $s2_ok converted)"; else echo "skelconv_test 4.1 -> 4.2: FAILED"; exit 1; fi
