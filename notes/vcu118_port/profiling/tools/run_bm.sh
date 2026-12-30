#!/usr/bin/env bash
# Run bare-metal driver ELFs on the board, one CPU_RESET per ELF.
#
#   tools/run_bm.sh [--tty /dev/ttyUSB1] [--baud 921600] BUILD:DRIVER ...
#   tools/run_bm.sh smoke:gemm smoke:conv smoke:dma
#
# BUILD is a directory under prof-build/ (make TABLE=<t> writes
# prof-build/<t>), DRIVER one of gemm, conv, dma.  Before each ELF it waits
# for Enter (press CPU_RESET first).  Logs go to
# logs/bm_<BUILD>_<DRIVER>_<timestamp>.log; collect them with
# bench_csv.py -o results/bm_<BUILD> logs/bm_<BUILD>_*.log.
# Run from the Chipyard root.
set -u
TTY=/dev/ttyUSB1
BAUD=921600
while [ $# -gt 0 ]; do
  case "$1" in
    --tty) TTY=$2; shift 2 ;;
    --baud) BAUD=$2; shift 2 ;;
    *) break ;;
  esac
done
[ $# -gt 0 ] || { sed -n '2,12p' "$0"; exit 2; }
LOADER=notes/vcu118_port/uart_tsi.py
mkdir -p logs
status=0
for item in "$@"; do
  exp=${item%%:*}; drv=${item##*:}
  elf=prof-build/$exp/${drv}_bench-baremetal
  [ -f "$elf" ] || { echo "missing $elf"; status=1; continue; }
  log=logs/bm_${exp}_${drv}_$(date +%Y%m%d_%H%M%S).log
  read -r -p "[$exp:$drv] press CPU_RESET on the board, then Enter: " _
  python3 -u "$LOADER" --tty "$TTY" --baud "$BAUD" "$elf" 2>&1 | tee "$log"
  if grep -q "^CSVS," "$log" && grep -q "exit code 0" "$log"; then
    echo ">> $exp:$drv OK: $(grep -h '^CSVS,' "$log")"
  else
    echo ">> $exp:$drv FAILED or incomplete, see $log"; status=1
  fi
done
exit $status
