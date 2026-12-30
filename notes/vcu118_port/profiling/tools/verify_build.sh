#!/usr/bin/env bash
# Build gate: check the timed region of every driver binary in a build dir.
# Run by bench/Makefile after each build (VERIFY=1, the default); can also be
# run by hand on an existing build:
#
#   source env.sh; notes/vcu118_port/profiling/tools/verify_build.sh OUTDIR [TABLE]
#
# For each <bench>-<target> in OUTDIR, check_timed_region.py checks the
# timed-region structure; if tools/golden/<TABLE>_<bench>-<target>.txt exists
# (and the build has no EXTRA_CFLAGS) the region summary must also match
# it.  The full output, with each binary's sha256 and the build flags
# (EXTRA_CFLAGS from the environment), goes to OUTDIR/verify.txt.  Exit 1 if any binary fails.
set -u
OUT=${1:?usage: verify_build.sh OUTDIR [TABLE]}
TABLE=${2:-$(basename "$OUT")}
HERE=$(cd "$(dirname "$0")" && pwd)
REP=$OUT/verify.txt
fail=0 n=0
{
  echo "# timed-region check, $(date -u +%Y-%m-%dT%H:%M:%SZ)"
  echo "# table=$TABLE EXTRA_CFLAGS='${EXTRA_CFLAGS:-}'"
} > "$REP"
for b in "$OUT"/*_bench-baremetal "$OUT"/*_bench-linux; do
  [ -f "$b" ] || continue
  n=$((n + 1))
  name=$(basename "$b")
  gold=$HERE/golden/${TABLE}_${name}.txt
  # golden summaries are for the default build: none with extra flags
  [ -n "${EXTRA_CFLAGS:-}" ] && gold=/nonexistent
  args=()
  [ -f "$gold" ] && args=(--golden "$gold")
  # BENCH_GEMM_NOP: gemm_bench's region is empty on purpose
  case " ${EXTRA_CFLAGS:-} " in
    *-DBENCH_GEMM_NOP=1*) [ "${name%%-*}" = gemm_bench ] && args+=(--allow-empty) ;;
  esac
  {
    echo
    echo "## $name  sha256 $(sha256sum "$b" | cut -d' ' -f1)"
    python3 "$HERE/check_timed_region.py" "$b" "${args[@]}"
  } >> "$REP" 2>&1
  res=$(tail -1 "$REP")
  warn=$(awk -v n="## $name" '$0 ~ "^## " {on = index($0, n) == 1} on && /^WARN/' "$REP" | wc -l)
  note=""
  [ -f "$gold" ] && note=" (golden ${TABLE}_${name}.txt)"
  [ "$warn" -gt 0 ] && note="$note ($warn warning(s))"
  case $res in
    "RESULT ok") echo "verify ok   $name$note" ;;
    *) echo "verify FAIL $name$note, see $REP"; fail=1 ;;
  esac
done
[ $n -eq 0 ] && { echo "verify: no *_bench-* binaries in $OUT"; exit 1; }
exit $fail
