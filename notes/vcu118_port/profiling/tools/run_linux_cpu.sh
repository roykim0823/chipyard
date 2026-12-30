#!/usr/bin/env bash
# CPU-only GEMM baseline on the board's Linux: gemm_bench's cpu path
# (tiled_matmul_auto(..., CPU) -> matmul_cpu) for square N^3, one
# invocation per size from argv.  Pairs with the ws rows of the release
# table (speedup = cpu cycles / ws cycles).
#
#   source env.sh                                   # from the Chipyard root
#   notes/vcu118_port/profiling/tools/run_linux_cpu.sh release
#   SIZES="16 64" REPS=5 notes/vcu118_port/profiling/tools/run_linux_cpu.sh release
#
# The argument is a directory under prof-build/ with gemm_bench-linux.
# Needs Linux booted and logged in (linux_console.py wait-login).
# Board time at the defaults: about 23 min, 512^3 alone about 9 min.
# Each size is checked against the naive CPU result (rep 0 and the last).
# Env: TTY (/dev/ttyUSB1), REPS (21),
#      SIZES ("16 32 48 64 96 128 192 256 320 384 448 512", the release sizes).
# Logs:    logs/linux_<build>_gemmcpu_<N>_<ts>.log
# Results: results/linux_<build>_cpu/ (bench_csv.py output of this run's logs)
set -u
build=${1:?usage: run_linux_cpu.sh <build under prof-build/>}
TTY=${TTY:-/dev/ttyUSB1}
REPS=${REPS:-21}
SIZES=${SIZES:-"16 32 48 64 96 128 192 256 320 384 448 512"}
T=$(dirname "$0")
LC="python3 -u $T/linux_console.py --tty $TTY"
bin=prof-build/$build/gemm_bench-linux
[ -f "$bin" ] || { echo "missing $bin"; exit 2; }
mkdir -p logs
ts=$(date +%Y%m%d_%H%M%S)
status=0
logs_in=""

# push always re-sends the binary and checks sha256 on the board
$LC push "$bin" "/root/bench/$build/gemm_bench-linux" || exit 2
for n in $SIZES; do
  log=logs/linux_${build}_gemmcpu_${n}_$ts.log
  echo "== $build cpu $n^3 -> $log"
  $LC run "/root/bench/$build/gemm_bench-linux $n $n $n cpu 0 $REPS 1 cpu$n" \
      --log "$log" --timeout 14400 | grep -E "^CSVS|exit code|elapsed" || status=1
  logs_in="$logs_in $log"
done

python3 "$T/bench_csv.py" -o "results/linux_${build}_cpu" $logs_in || status=1
exit $status
