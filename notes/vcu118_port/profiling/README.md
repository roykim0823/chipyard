# Gemmini Profiling on VCU118 (`GemminiVCU118DualBootConfig`)

Drivers that time stock Gemmini library calls on the dual-boot bitstream and
read Gemmini's built-in counters. Every run reports:

- **`cycles`**: Rocket's `cycle` CSR (`rdcycle`), from just before the call
  until a `fence` has seen Gemmini go idle. The main metric.
- **`instret`**: Rocket's `instret` CSR over the same window.
- **`time_ticks`**: wall-clock time over the window, in CLINT `mtime` ticks
  (50 kHz: 1 tick = 20 µs = 1,000 cycles).
- **Gemmini counters**: 8 events per run, selected by a counter group.
  Group 1 holds `MAIN_*` (load / store / execute occupancy and overlap) and
  `LOOP_MATMUL_ACTIVE_CYCLES`.

Runs work on Linux (4 KiB pages) and on bare metal. The bitstream is not
changed; everything here is software.

```text
profiling/
├── README.md
├── bench/                       # drivers (new files, outside the submodule)
│   ├── Makefile                 # builds with gemmini-rocc-tests' bareMetalC/Makefile
│   ├── bench_common.h           # timed region, counter groups, CSV output, memory, PRNG
│   ├── bench_flags.h            # build option: BENCH_GEMM_NOP
│   ├── gemm_bench.c             # GEMM: tiled_matmul_auto, ws or cpu
│   ├── conv_bench.c             # conv kernels: dw / st / ds / ra
│   ├── dma_bench.c              # mvin / mvout stream
│   └── tables/
│       ├── release.h            # the shared measurement set
│       └── smoke.h              # quick functional check (< 1 min)
└── tools/
    ├── run_linux.sh             # Linux: push, run a table, collect CSV
    ├── run_linux_cpu.sh         # Linux: CPU-only GEMM baseline, one size per run
    ├── run_bm.sh                # bare metal: one CPU_RESET per ELF
    ├── linux_console.py         # drives the board's Linux console over the UART
    ├── bench_csv.py             # logs -> CSV
    ├── verify_build.sh          # build gate (run by the Makefile)
    ├── check_timed_region.py    # timed-region checker used by verify_build.sh
    ├── test_check_timed_region.py  # checker self-test
    └── golden/                  # expected timed-region summaries (smoke, release)
```

## 1. Quick start

From the Chipyard root, with the board running Linux (section 2):

```bash
source env.sh
B=notes/vcu118_port/profiling
make -C $B/bench setup                      # once: gemmini.h hook patch (section 3)
make -C $B/bench TABLE=release              # build + timed-region check
$B/tools/run_linux.sh release               # gemm ws, conv, dma; groups 0 and 1
$B/tools/run_linux_cpu.sh release           # CPU-only GEMM baseline
```

Results go to `results/linux_release/` and `results/linux_release_cpu/`.
Raw logs go to `logs/linux_release_*`. Board time: about 8 min for
`run_linux.sh release` (2026-12-30: conv 3.7, gemm 2.9, dma 0.9 min), about 23 min for `run_linux_cpu.sh release`.

Try `TABLE=smoke` first (`run_linux.sh smoke`, under a minute): every
checked row must report `pass=1`, and `CSVS` lines must show `fail=0`.

## 2. Board prerequisites

The board must run the `GemminiVCU118DualBootConfig` bitstream and the
dual-boot SD image; see [`../README.md`](../README.md) 7.5 for booting
Linux. Once Linux is up, check that the console is logged in:

```bash
python3 notes/vcu118_port/profiling/tools/linux_console.py --tty /dev/ttyUSB1 wait-login
```

User-mode `rdcycle` / `rdinstret` need two things in the SD image:

1. `kernel.perf_user_access = 2` (overlay `etc/sysctl.d/90-perf-user-access.conf`,
   `../README.md` 7.2 Step 2).
   Without it the drivers die with SIGILL (`rc=132`).
2. OpenSBI patched with
   [`../patches/opensbi-sbi_pmu-keep-cy-ir.patch`](../patches/opensbi-sbi_pmu-keep-cy-ir.patch).
   Without it `cycles` and `instret` read 0.

Check on the board with `cat /proc/sys/kernel/perf_user_access`, which must
print 2. The smoke run then fails visibly if either is missing.

Rules for the shared board:

- One user at a time. `/dev/ttyUSB1` carries both the TSI loader and the
  Linux console, so do not open it while someone else's run is going.
- Bare-metal runs need the physical CPU_RESET button (SW5) before each ELF,
  and they replace the running Linux. Never use PROG; it reloads the
  bitstream.
- Console output during a timed run means UART interrupts inside the
  measurement. `linux_console.py run` buffers output on the board for this
  reason; do not use `--live` for measurements.

## 3. Setup: the first-issue hook

`gemm_bench` reports `first_issue_cycles`: the cycles from the start of the
timed region until just before the library's first RoCC command. Measuring
this needs a hook inside the library, so
[`../patches/gemmini-rocc-tests-prof-hook.patch`](../patches/gemmini-rocc-tests-prof-hook.patch)
adds one line to `include/gemmini.h` in the gemmini-rocc-tests submodule. It
places a `GEMMINI_HOOK_FIRST_ISSUE()` call in `tiled_matmul_outer` before the
first `gemmini_extended_config_ex`. The macro is empty unless a program
defines it, so other programs build unchanged.

```bash
make -C notes/vcu118_port/profiling/bench setup    # applies it, or says it is there
# undo: git -C generators/gemmini/software/gemmini-rocc-tests apply -R <patch>
```

Every build checks for the hook first and stops with this hint if it is
missing; without it `first_issue_cycles` would silently read 0. Nothing else
in the submodule is changed, and the drivers use `include/gemmini.h`
unmodified otherwise.

## 4. Building

```bash
make -C notes/vcu118_port/profiling/bench TABLE=release              # -> prof-build/release/
make -C notes/vcu118_port/profiling/bench TABLE=release TARGETS=linux
```

| Variable | Default | Meaning |
|---|---|---|
| `TABLE` | `smoke` | `bench/tables/<TABLE>.h` |
| `TARGETS` | `baremetal linux` | which binaries |
| `BENCHES` | `gemm_bench conv_bench dma_bench` | which drivers |
| `OUT` | `prof-build/<TABLE>` | output directory |
| `EXTRA_CFLAGS` | empty | build options (below). A `CFLAGS=` on the make line would replace the official flags; do not use it |
| `VERIFY` | `1` | run the timed-region check |

The compiler flags, crt and linker script are those of the official
`bareMetalC/Makefile` (`-O2`, rv64gc).

**Build option.** `EXTRA_CFLAGS=-DBENCH_GEMM_NOP=1` replaces gemm_bench's
library call with an empty statement, leaving everything else in place.
Use it only to measure the cost of the rest of the program, for example
whole-process time with busybox `time`. Build it into its own `OUT`.

**Build check.** After each build `tools/verify_build.sh` disassembles every
binary and checks the timed region. The begin sequence (time, `rdinstret`,
`rdcycle`) and the end sequence (`fence`, `rdcycle`, `rdinstret`, time) must
have nothing between their reads. Every path from begin must reach end, and
the work must be inside. For `smoke` and `release` the region summary must
also match `tools/golden/`. The report goes to `$(OUT)/verify.txt`, and
`verify FAIL` fails the make. `tools/test_check_timed_region.py` is the
checker's self-test: it plants seven kinds of broken region in the smoke
gemm_bench disassembly and expects each one to be caught.

## 5. Running

### Linux (main results)

```bash
notes/vcu118_port/profiling/tools/run_linux.sh release
BGROUPS=0,1,2,3,5 notes/vcu118_port/profiling/tools/run_linux.sh release   # more groups
BENCHES=conv_bench REPS=5 notes/vcu118_port/profiling/tools/run_linux.sh release
```

`run_linux.sh <build>` takes a directory under `prof-build/`. For each driver
it pushes the binary to `/root/bench/<build>/` over the console and checks its
sha256. It then runs the driver with `BENCH_GROUPS=$BGROUPS BENCH_REPS=$REPS`,
logs to `logs/linux_<build>_<driver>_<ts>.log`, and collects the logs into
`results/linux_<build>/`. Defaults: `BGROUPS=0,1`, `REPS=21`. Exit status 1
means a failed check, a truncated log or a non-zero exit code.

On Linux the drivers read two environment variables:

- `BENCH_GROUPS=0,1,...` runs each workload once per listed group (0–6, see
  section 7), whatever groups the table lists. No rebuild is needed. Only the
  group-0 run keeps the row's check.
- `BENCH_REPS=N` overrides the table's reps (1..255).

**CPU baseline.** `run_linux_cpu.sh <build>` runs gemm_bench's `cpu` path for
square N³ at the release sizes, one invocation per size. Its results go to
`results/linux_<build>_cpu/`. `SIZES="16 64"` and `REPS=5` shorten it. It is
outside the table because it is long: about 23 min at 21 reps, 512³ alone
about 9 min. Speedup is `cycles(cpu) / cycles(ws)` at the same N.

**Single configs.** Each Linux binary also takes one config from its
arguments instead of the table:

```sh
gemm_bench-linux  I J K {ws|cpu} group reps check [tag]
conv_bench-linux  {dw|st|ds|ra} batch in_dim in_ch out_ch kernel stride padding group reps check [tag]
dma_bench-linux   {mvin_sp|mvin_acc|mvout_acc} cols rows stride footprint total group reps check [tag]
```

```bash
LC="python3 -u notes/vcu118_port/profiling/tools/linux_console.py --tty /dev/ttyUSB1"
$LC run "/root/bench/release/gemm_bench-linux 128 128 128 ws 1 21 0 ws128" --log logs/my_ws128.log
python3 notes/vcu118_port/profiling/tools/bench_csv.py -o results/my_ws128 logs/my_ws128.log
```

Other `linux_console.py` subcommands: `push LOCAL [REMOTE]`, `run CMD`
(any shell command), `interrupt` (Ctrl-C), `wait-login`.

### Bare metal (OS-free baseline)

```bash
notes/vcu118_port/profiling/tools/run_bm.sh release:gemm release:conv release:dma
python3 notes/vcu118_port/profiling/tools/bench_csv.py -o results/bm_release logs/bm_release_*.log
```

One ELF runs that driver's whole table. Before each ELF the script waits for
Enter: press CPU_RESET, then Enter. Bare metal has no environment, so it
runs exactly the table's rows and reps. Boot Linux again afterwards
([`../README.md`](../README.md) 7.5).

## 6. What is measured

### Timed region

```text
begin:  TIME, rdinstret, rdcycle      (counters reset just before)
        <library call>
end:    fence, rdcycle, rdinstret, TIME   (counters snapshotted just after)
```

- **`cycles`** counts every core clock, so on Linux it includes the timer
  interrupt (250 Hz) and any other interrupt taken during the call. It
  excludes only WFI. Rocket and Gemmini share the 50 MHz clock, so cycles and
  Gemmini counter values are in the same unit. The `fence` waits until
  Gemmini reports idle, so all work issued inside is counted.
- **TIME** is `mtime`, the CLINT's 50 kHz counter (`0x200bff8`). On bare
  metal it is a direct load. On Linux it is `rdtime`, which Rocket does not
  implement in hardware: the instruction traps to OpenSBI, which reads
  `mtime` and returns it (about 450 cycles). The reads sit outside the cycles
  window, so their cost is in `time_ticks` but not in `cycles`.
  `clock_gettime(CLOCK_MONOTONIC_RAW)` reads the same `mtime` through the
  vDSO. A cross-check of the three clocks agreed within one or two ticks.
  Resolution is 20 µs, so `time_ticks` is only meaningful for calls well
  above that.
- **Gemmini counters** are reset right before begin and snapshotted right
  after end, so their window encloses the cycles window by a few cycles.
- **rep 0** is the first run after `gemmini_flush()`: Gemmini's TLB is cold
  and the inputs were just written by the CPU. Later reps are warm. Report
  rep 0 separately and use the median of reps 1..n as the warm value.

### Drivers and their columns

All drivers use int8 inputs in {-1, 0, 1} from their own PRNG, so bare metal
and Linux get identical inputs. Every `CSV` row ends with
`group,rep,pass,cycles,instret,c0..c7` (c0..c7 = the group's 8 counters).
`bench_csv.py` adds one `ev_<EVENT>` column per event.

| Driver | Timed call | Own columns |
|---|---|---|
| `gemm_bench` | `tiled_matmul_auto(I,J,K,...)` with the arguments of `bareMetalC/tiled_matmul_ws.c`. `ws`: Gemmini, `tiled_matmul_outer` → `gemmini_loop_ws` (LoopMatmul). `cpu`: the library's CPU path, `matmul_cpu` | `I,J,K,df`; `tI,tJ,tK` = tile the library picked (DIM blocks); `first_issue_cycles` = cycles until just before the first RoCC command (0 for cpu); `time_ticks` |
| `conv_bench` | `dw` `tiled_conv_dw_auto`, `st` `tiled_conv_auto` (+ optional pool), both LoopConv. `ds` `tiled_conv_downsample` (LoopMatmul per row). `ra` `tiled_resadd_auto` | `kind,batch,in_dim,in_ch,out_ch,kernel,stride,padding,out_dim,pool,macs`; `issue_cycles` = cycles until the library call returns, before the final fence; `time_ticks` |
| `dma_bench` | A stream of single `mvin` (to scratchpad / accumulator) or `mvout` (from accumulator) commands issued by Rocket: a DMA microbenchmark, not a library call | `mode,cols,rows,stride,footprint,ncmds,bytes,time_ticks` |

`cycles - first_issue_cycles` is the Gemmini span: from the first command
handed over until the fence passes. In `conv_bench`, `dw` and `st` return
right after issuing, so `issue_cycles` is Rocket's issue time. `ds` and `ra`
fence inside the library, so there it covers nearly all the work.

`pass`: 1 = checked and correct, 0 = wrong, -1 = not checked, -2 = config
the hardware cannot run (skipped; the batch continues). gemm checks rep 0
and the last rep against a naive CPU result. conv and dma check rep 0.

### The release table

[`bench/tables/release.h`](bench/tables/release.h): every workload has a
group-0 row (timing) and a group-1 row (`MAIN_*`).

| Driver | Workloads | Reps (bare metal) | Checked |
|---|---|---|---|
| gemm | `ws` square N³, N = 16, 32, 48, 64, 96, 128, 192, 256, 320, 384, 448, 512 | 10 | every g0 row |
| conv | ResNet50 / MobileNet layers, batch 4: st conv_1 (7×7 s2 + pool), MobileNet conv_1, ResNet50 3×3 at 56/28/14/7 and one s2; ds conv_15, conv_47; ra stage 1 and 4; dw MobileNet dw2/5/8/14/23/44. Plus six small `*_chk` rows | 3 (`*_chk`: 2) | `*_chk` rows only (CPU reference of the full layers takes minutes) |
| dma | mvin to scratchpad: row size 8–64 B, 1/4/16 rows per command, 4 KiB stride, L2 (256 KiB) vs DDR (4 MiB); mvin to accumulator; mvout from accumulator 16/64 cols, L2 and DDR | 10 | every g0 row |

Compared with the earlier E16 build (the source of earlier spreadsheets),
release gemm `ws` agrees within ±0.5 % from 192³ up. Below that it is 60–90
cycles shorter: 922 vs 1,002 at 16³, 2,784 vs 2,883 at 64³ (Linux, group 0,
median of reps 1–20). The release driver dropped a mode dispatch that sat
inside the timed region before the call, and `first_issue_cycles` is shorter
by about the same amount. `cpu` agrees within 0.2 % (16³, 64³).

### Output

Lines the drivers print, each starting with a tag:

| Tag | Content |
|---|---|
| `CSVI` | driver, table, env (`bm` / `linux`), Gemmini parameters |
| `CSVG` | counter-group legend: group number and its 8 event names |
| `CSVH` | column header |
| `CSV` | one run |
| `CSVS` | summary: rows, pass, fail, skip |

`bench_csv.py -o DIR LOGS...` writes `DIR/<driver>.csv` (one row per run)
and `DIR/<driver>_counters.csv` (one row per counter value, with the event
name). It exits 1 on a failed check, truncated log, column mismatch or
non-zero exit code.

## 7. Counter groups

Gemmini has 8 counter slots, so one run reads one group. Group 0 reads
nothing (pure timing) and is the only group that runs the check.

| Group | Events | Use |
|---|---|---|
| 0 | none | timing |
| 1 overlap | `MAIN_LD`, `MAIN_ST`, `MAIN_EX`, `MAIN_LD_EX`, `MAIN_LD_ST`, `MAIN_ST_EX`, `MAIN_LD_ST_EX` (`_CYCLES`), `LOOP_MATMUL_ACTIVE_CYCLES` | how long load / store / execute were busy and how they overlapped |
| 2 execute | `EXE_ACTIVE`, `EXE_FLUSH`, `EXE_CONTROL_Q_BLOCK`, `EXE_PRELOAD_HAZ`, `EXE_OVERLAP_HAZ`, `SCRATCHPAD_A_WAIT`, `SCRATCHPAD_B_WAIT`, `ACC_D_WAIT` | why execute stalled |
| 3 load/store | `LOAD_ACTIVE`, `LOAD_DMA_WAIT`, `LOAD_SCRATCHPAD_WAIT`, `STORE_ACTIVE`, `STORE_DMA_WAIT`, `STORE_SCRATCHPAD_WAIT`, `RESERVATION_STATION_FULL`, `RESERVATION_STATION_ACTIVE` | what load/store waited for; command-queue pressure |
| 4 DMA (external) | `RDMA_BYTES_REC`, `WDMA_BYTES_SENT`, `RDMA_TOTAL_LATENCY`, `WDMA_TOTAL_LATENCY`, `RESERVATION_STATION_LD/ST/EX_COUNT`, `RDMA_BYTES_REC` (repeated as a self-check) | bytes moved, average latency (dma_bench) |
| 5 DMA | `RDMA_ACTIVE`, `WDMA_ACTIVE`, `RDMA_TL_WAIT`, `WDMA_TL_WAIT`, `RDMA_TLB_WAIT`, `WDMA_TLB_WAIT`, `DMA_TLB_MISS_CYCLE`, `DMA_TLB_TOTAL_REQ` | memory-system and TLB waits |
| 6 TLB/bank | `DMA_TLB_HIT_REQ`, `DMA_TLB_TOTAL_REQ`, `SCRATCHPAD_D_WAIT`, `ACC_A_WAIT`, `ACC_B_WAIT`, `A/B/D_GARBAGE_CYCLES` | TLB hit rate, remaining operand waits |

The release table holds groups 0 and 1. On Linux any other set is one
environment variable away (`BGROUPS=...` in `run_linux.sh`). On bare metal,
add rows to a table.

Things to know when reading counters:

- **The seven `MAIN_*` are mutually exclusive.** Each counts cycles in which
  exactly that set of controllers is busy, so their sum is Gemmini's busy
  time and `cycles - sum` is idle time. `ld_any` = LD + LD_ST + LD_EX +
  LD_ST_EX, and the same for st and ex.
- **A group must not mix incremental and external events.** The snapshot
  takes slot 0's type for every slot (`CounterFile.scala:176-182`), so a
  mixed group reads garbage. The groups above are uniform, and the drivers
  refuse a mixed group at start-up.
- **`RDMA_BYTES_REC` is inflated.** It adds the request size on every
  16-byte beat (`DMA.scala:316-320`), so a 64-byte request counts 4×. Use
  workload bytes for true read traffic. `WDMA_BYTES_SENT` is exact.
- **`RESERVATION_STATION_FULL_CYCLES` is not "full".** It counts every cycle
  without an allocation, idle cycles included.
- **`RDMA_TLB_WAIT` / `WDMA_TLB_WAIT` count even when that direction is
  idle.** Read them only where that DMA direction is active.
- **`DMA_TLB_TOTAL_REQ` counts new pages, not DMA requests.** A 1-entry
  filter in front of the TLB passes only a change of page (bare metal, 64³
  GEMM: 3 = the A, B and C pages).
- Counter reads are 32 bits, so a single run must stay below 2³² events per
  counter (86 s at 50 MHz).

## 8. Metric definitions

f = 50 MHz, DIM = 16 (256 MACs per cycle).

| Metric | Definition |
|---|---|
| Time | cycles / f (or `time_ticks` × 20 µs) |
| MACs (GEMM) | I·J·K; ideal cycles = MACs / 256 |
| MAC utilization | ideal cycles / cycles |
| Throughput | 2·MACs / time; peak 25.6 GOPS |
| Gemmini span (gemm) | cycles − first_issue_cycles |
| Occupancy (group 1) | busy = Σ MAIN_*, as a fraction of cycles; `ld_any`, `st_any`, `ex_any` likewise |
| DMA bandwidth | payload `bytes` / cycles (B/cycle) |
| Speedup | cycles(cpu) / cycles(ws), same N and environment |

## 9. Troubleshooting

| Symptom | Cause / fix |
|---|---|
| `gemmini.h has no GEMMINI_HOOK_FIRST_ISSUE hook` | run `make setup` |
| `make setup`: `patch does not apply` | `include/gemmini.h` differs from the submodule commit; check `git -C generators/gemmini/software/gemmini-rocc-tests diff include/gemmini.h` |
| `verify FAIL` | the compiler moved code across the timed region, or the region changed; read `$(OUT)/verify.txt`. Do not measure with that binary |
| `rc=132` (SIGILL) on Linux | `perf_user_access` is not 2 (section 2) |
| `cycles` = 0 on Linux | SD image without the OpenSBI patch (section 2) |
| `linux_console.py`: timeout or no prompt | Linux not booted or console busy; `wait-login`, then `interrupt` if a command hangs. Without a response, reboot as in `../README.md` 7.5 (CPU_RESET, never PROG) |
| `No module named 'serial'` | `source env.sh` first (its Python has pyserial) |
