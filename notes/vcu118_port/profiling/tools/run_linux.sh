#!/usr/bin/env bash
# Run the drivers of one build on the board's Linux (4 KiB pages) and
# collect their CSV lines.
#
#   source env.sh                                   # from the Chipyard root
#   notes/vcu118_port/profiling/tools/run_linux.sh smoke          # prof-build/smoke
#   BGROUPS=0 REPS=5 notes/vcu118_port/profiling/tools/run_linux.sh smoke
#   BENCHES=gemm_bench notes/vcu118_port/profiling/tools/run_linux.sh release
#
# The argument is a directory under prof-build/ (make TABLE=<t> writes
# prof-build/<t>).  Needs Linux booted and logged in (linux_console.py
# wait-login).
# Env: TTY (/dev/ttyUSB1), BGROUPS (0,1), REPS (21),
#      BENCHES (every *_bench-linux in the build).
# Logs:    logs/linux_<build>_<bench>_<ts>.log
# Results: results/linux_<build>/ (bench_csv.py output of this run's logs)
set -u
build=${1:?usage: run_linux.sh <build under prof-build/>}
TTY=${TTY:-/dev/ttyUSB1}
BGROUPS=${BGROUPS:-0,1}
REPS=${REPS:-21}
T=$(dirname "$0")
LC="python3 -u $T/linux_console.py --tty $TTY"
dir=prof-build/$build
benches=${BENCHES:-$(cd "$dir" 2>/dev/null && ls *_bench-linux 2>/dev/null | sed 's/-linux$//')}
[ -n "$benches" ] || { echo "no *_bench-linux in $dir"; exit 2; }
mkdir -p logs
ts=$(date +%Y%m%d_%H%M%S)
status=0
logs_in=""

for b in $benches; do
  [ -f "$dir/$b-linux" ] || { echo "missing $dir/$b-linux"; status=1; continue; }
  $LC push "$dir/$b-linux" "/root/bench/$build/$b-linux" || exit 2
  log=logs/linux_${build}_${b%_bench}_$ts.log
  echo "== $build $b -> $log"
  $LC run "BENCH_GROUPS=$BGROUPS BENCH_REPS=$REPS /root/bench/$build/$b-linux" \
      --log "$log" --timeout 14400 | grep -E "^CSVS|exit code|elapsed" || status=1
  logs_in="$logs_in $log"
done

[ -n "$logs_in" ] && { python3 "$T/bench_csv.py" -o "results/linux_$build" $logs_in || status=1; }
exit $status
