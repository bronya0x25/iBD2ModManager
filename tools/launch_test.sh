#!/bin/zsh
# Development helper (Mac, PlayCover): launch the game, wait until the loader's log shows a pattern, the game exits or
# the wait runs out, then quit the game and print the log and the name of the newest crash report.
#
#   tools/launch_test.sh <logfile> [wait-seconds] [grep-pattern-for-done] [keep]
#     <logfile>       is EMPTIED first; normally the game's log,
#                     ~/Library/Containers/com.neowizgames.game.browndust2ios/Data/Documents/bd2modloader.log
#     wait-seconds    default 45
#     keep            any 4th argument leaves the game running
LOG="${1:-}"; WAIT="${2:-45}"; PAT="${3:-}"; KEEP="${4:-}"
[ -n "$LOG" ] || { echo "usage: tools/launch_test.sh <logfile> [wait-seconds] [grep-pattern-for-done] [keep]" >&2; exit 2; }
: > "$LOG" 2>/dev/null
open "$HOME/Library/Containers/io.playcover.PlayCover/Applications/com.neowizgames.game.browndust2ios.app" || { echo "open failed"; exit 1; }
for i in $(seq 1 10); do pgrep -x BrownDustII > /dev/null && break; sleep 1; done
echo "process appeared after ${i}s: $(pgrep -x BrownDustII || echo NO)"
for i in $(seq 1 $WAIT); do
  sleep 1
  if [ -n "$PAT" ] && grep -q "$PAT" "$LOG" 2>/dev/null; then echo "pattern seen after ${i}s"; break; fi
  pgrep -x BrownDustII > /dev/null || { echo "process exited after ${i}s"; break; }
done
echo "--- running: $(pgrep -x BrownDustII || echo no)"
if [ -z "$KEEP" ]; then pkill -x BrownDustII 2>/dev/null && echo "killed game"; fi
echo "--- log:"; cat "$LOG" 2>/dev/null || echo "(no log)"
echo "--- newest crash report:"; ls -t ~/Library/Logs/DiagnosticReports 2>/dev/null | grep -i browndust | head -1
