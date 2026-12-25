#!/bin/bash
# Runs the regression tests: test/run.sh [binary] [name pattern]
here=$(cd "$(dirname "$0")" && pwd)
bin=$(realpath "${1:-$here/../build/huepnr}") && [ -x "$bin" ] || { echo "no program at ${1:-build/huepnr}, run make first"; exit 1; }
cd "$here"
pattern=${2:-*}
export HUEPNR_TMP=$(mktemp -d)
trap 'rm -rf "$HUEPNR_TMP"' EXIT
one() {
  t0=$(date +%s.%N)
  if "$1" -exit "$2" > "$HUEPNR_TMP/$(basename "$2").log" 2>&1; then s=pass; else s=FAIL; fi
  printf '%-5s %-22s %5.1f s  %s\n' $s "$(basename "$2" .tcl)" "$(echo "$(date +%s.%N) - $t0" | bc 2> /dev/null || echo 0)" "$(tail -1 "$HUEPNR_TMP/$(basename "$2").log")"
  [ $s = pass ] || { grep -E 'FAILED|rror' "$HUEPNR_TMP/$(basename "$2").log" | head -20; return 1; }
}
export -f one
ls $pattern.tcl | grep -v '^util.tcl$' | xargs -P "${JOBS:-2}" -I{} bash -c 'one "$@"' _ "$bin" {}
rc=$?
[ $rc = 0 ] && echo "all tests passed" || echo "some tests failed"
exit $rc
