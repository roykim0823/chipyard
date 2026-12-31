# Gemmini Profiling on VCU118 (`GemminiVCU118DualBootConfig`)

Drivers that time stock Gemmini library calls on the dual-boot bitstream and
read Gemmini's built-in performance counters. Every run reports:

- **`cycles`**: Rocket's `cycle` CSR (`rdcycle`), from just before the call
  until a `fence` has seen Gemmini go idle. The main metric.
- **`instret`**: Rocket's `instret` CSR over the same window.
- **`time_ticks`**: wall-clock time over the window, in CLINT `mtime` ticks
  (50 kHz: 1 tick = 20 µs = 1,000 cycles).
- **Gemmini counters**: 8 events per run, selected by a counter group
  (section 7).
- **`first_issue_cycles`** (gemm): cycles until the library's first RoCC
  command, read through a one-line hook in `gemmini.h`.

Runs work on Linux (4 KiB pages) and on bare metal. The bitstream is not
changed; everything here is software. All commands below run from the
Chipyard root on the `dev_dn` branch.

| Section | Content |
|---|---|
| 1 | What each file does, and how the drivers relate to gemmini-rocc-tests |
| 2 | Quick start |
| 3 | Board setup: SD image, booting Linux, the hook patch, board rules |
| 4 | Building, and the build checks |
| 5 | Running: scripts, every option, direct runs, new tables |
| 6 | What is measured; logs and CSV files |
| 7 | Gemmini counter groups |
| 8 | Fixed choices of the drivers |
| 9 | Metric definitions |
| 10 | Known limits |
| 11 | Troubleshooting |

## 1. Files

### 1.1 Layout

```text
profiling/
├── README.md
├── bench/                       # drivers (new files, outside the submodule)
│   ├── Makefile                 # builds with gemmini-rocc-tests' bareMetalC/Makefile
│   ├── bench_common.h           # code shared by the three drivers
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

The hook patch is with the other patches:
[`../patches/gemmini-rocc-tests-prof-hook.patch`](../patches/gemmini-rocc-tests-prof-hook.patch).

### 1.2 What each file does

**`bench/`: the drivers.** Each driver is one C file, built twice from the
same source as `<driver>-baremetal` and `<driver>-linux`.

| File | Role | Contents |
|---|---|---|
| `Makefile` | Build entry point | Calls the official `bareMetalC/Makefile` with `src_dir=bench/`, so the flags, crt and linker script are the official ones, and adds `-DBENCH_TABLE=<TABLE>`. Targets: `all` (needs `check-hook`, then runs `verify_build.sh`), `setup` (applies the hook patch), `check-hook`, `clean` |
| `bench_common.h` | Code shared by the drivers | **Timed region:** `bench_begin` / `bench_end` (section 6.1). **Counter groups:** the group definitions, `bench_counters_config`, `bench_check_groups`. **Output:** a CSV line builder; on bare metal it sends one HTIF `SYS_write` per line instead of one `printf` round trip per character. **Memory:** the buffer arena (section 8). **PRNG:** xorshift32, so both targets get the same inputs. **Table runner:** `BENCH_RUN_TABLE`, which applies `BENCH_GROUPS` and `BENCH_REPS` on Linux |
| `bench_flags.h` | Compile-time options | `BENCH_GEMM_NOP` (section 4.1) |
| `gemm_bench.c` | GEMM driver | Defines the hook macro before `gemmini.h` is included. Per config it allocates A, B and C, generates the inputs, computes a naive reference if the row is checked, calls `gemmini_flush(0)`, configures the counter group, then makes `reps` timed calls of `tiled_matmul_auto`. It also mirrors the library's tile choice (`gemm_auto_tile`) for the `tI,tJ,tK` columns |
| `conv_bench.c` | Conv driver | Four kinds, each one stock library call: `dw` `tiled_conv_dw_auto`, `st` `tiled_conv_auto` (optional pool), `ds` `tiled_conv_downsample`, `ra` `tiled_resadd_auto`. Data is NHWC. The reference is the same call on the library's CPU path |
| `dma_bench.c` | DMA microbenchmark | Rocket issues a stream of single `mvin` / `mvout` commands, and the whole stream is timed. Checks the data of the last command |
| `tables/*.h` | Measurement sets | One array per driver, built from row macros (section 5.5). Compiled in; bare metal can run nothing else |

**`tools/`: host-side scripts.**

| File | Input → output | What it does |
|---|---|---|
| `run_linux.sh` | build name → `logs/`, `results/linux_<build>/` | For each driver: `linux_console.py push`, then `run` with `BENCH_GROUPS` / `BENCH_REPS`, then `bench_csv.py` over the logs |
| `run_linux_cpu.sh` | build name → `results/linux_<build>_cpu/` | Pushes `gemm_bench-linux` and runs `N N N cpu 0 REPS 1` once per size |
| `run_bm.sh` | `BUILD:DRIVER ...` → `logs/bm_*.log` | Waits for Enter (press CPU_RESET first), loads the ELF with `../uart_tsi.py`, then checks the log for `CSVS` and `exit code 0` |
| `linux_console.py` | subcommand → board shell | Logs in to the Linux console (root / `fpga`) and sets its own prompt. `push` sends a binary as gzip + base64 in short shell lines, decodes it on the board with `uudecode` and checks the sha256. `run` buffers the command's output in `/tmp` on the board, sends it at the end and returns the exit code. Also `wait-login` and `interrupt` |
| `bench_csv.py` | logs → `<driver>.csv`, `<driver>_counters.csv` | Keeps only the tagged lines and adds one `ev_<EVENT>` column per event. Exits 1 on a failed check, truncated log, column mismatch or non-zero exit code |
| `verify_build.sh` | build dir → `verify.txt` | Runs `check_timed_region.py` on every binary, with the golden file when one applies (section 4.2) |
| `check_timed_region.py` | ELF → report | Disassembles the binary and checks the structure of the timed region |
| `test_check_timed_region.py` | — | Self-test of the checker: plants seven kinds of broken region and expects each one to be caught |
| `golden/` | — | One text file per table, driver and target: the region summary of the reviewed build |

### 1.3 Relation to gemmini-rocc-tests

The drivers live outside the submodule and use it as a library.

| | From gemmini-rocc-tests |
|---|---|
| Used as is | `bareMetalC/Makefile` (`-O2`, rv64gc, crt, linker script). `include/gemmini.h` and its library calls: `tiled_matmul_auto`, `tiled_conv_auto`, `tiled_conv_dw_auto`, `tiled_conv_downsample`, `tiled_resadd_auto`, `gemmini_extended_mvin/mvout`, `counter_*`. The `gemmini_params.h` of this bitstream |
| Changed | One line in `include/gemmini.h`: the `GEMMINI_HOOK_FIRST_ISSUE()` call (section 3.3). It is empty unless a program defines the macro |
| New | Everything in `profiling/` |

`gemm_bench ws` makes the same call as `bareMetalC/tiled_matmul_ws.c`, with
the same arguments (strides = row lengths, identity scales, no activation).
The conv calls follow `imagenet/resnet50.c` and `imagenet/mobilenet.c`. What
the drivers add around the call:

- sizes taken at run time (Linux CLI) instead of compile-time defines;
- repeated runs (`reps`), so that rep 0 (cold) and the warm median are
  reported separately;
- Gemmini counter groups, `first_issue_cycles` and `time_ticks`;
- one CSV format for every driver;
- a build check that the compiler kept the work inside the timed region.

Differences from the official test that change the numbers:

| | Official `tiled_matmul_ws.c` | `gemm_bench` |
|---|---|---|
| Sizes | compile-time constants | run-time arguments; costs about 170 cycles (7 %) at 64³ |
| Runs | one, cold | `reps`; rep 0 is cold, the rest are warm |
| Inputs | {0, 1} | {-1, 0, 1} (section 8) |
| End of region | `read_cycles()` right after the call | `fence`, then `rdcycle`. The call already ends with a fence, so this adds a few cycles |
| CPU baseline | naive triple loop | the library's CPU path, `matmul_cpu` |

## 2. Quick start

With the board running Linux (section 3.2):

```bash
source env.sh
B=notes/vcu118_port/profiling
make -C $B/bench setup                      # once: gemmini.h hook patch (section 3.3)
make -C $B/bench TABLE=smoke                # build + timed-region check
$B/tools/run_linux.sh smoke                 # under a minute
make -C $B/bench TABLE=release
$B/tools/run_linux.sh release               # gemm ws, conv, dma; groups 0 and 1
$B/tools/run_linux_cpu.sh release           # CPU-only GEMM baseline
```

The smoke run must give `pass=1` on every checked row and `fail=0` in every
`CSVS` line. Release results go to `results/linux_release/` and
`results/linux_release_cpu/`, and raw logs to `logs/linux_release_*`.

| Step | Board time |
|---|---|
| Linux boot, from CPU_RESET to the login prompt | about 9 min (section 3.2) |
| `run_linux.sh smoke` | under 1 min |
| `run_linux.sh release` | about 8 min (conv 3.7, gemm 2.9, dma 0.9) |
| `run_linux_cpu.sh release` | about 23 min (512³ alone about 9 min) |
| `run_bm.sh` | one CPU_RESET per ELF, then a Linux boot to get back to Linux |

## 3. Board setup

### 3.1 Bitstream and SD image

The board must run the `GemminiVCU118DualBootConfig` bitstream with the
dual-boot SD image ([`../README.md`](../README.md) chapters 4, 5 and 7).
User-mode `rdcycle` / `rdinstret` need two things in the SD image:

1. `kernel.perf_user_access = 2` (overlay `etc/sysctl.d/90-perf-user-access.conf`,
   `../README.md` 7.2 Step 2). Without it the drivers die with SIGILL (`rc=132`).
2. OpenSBI patched with
   [`../patches/opensbi-sbi_pmu-keep-cy-ir.patch`](../patches/opensbi-sbi_pmu-keep-cy-ir.patch)
   (`../README.md` 7.2 Step 0). Without it `cycles` and `instret` read 0.

Check on the board with `cat /proc/sys/kernel/perf_user_access`, which must
print 2. The smoke run fails visibly if either is missing.

### 3.2 Booting Linux

`linux_console.py` and the `run_linux*.sh` scripts talk to a Linux shell
that is already up; they do not boot the board. When they time out with no
output at all, Linux is not running. This is the normal state after a
bare-metal run, which replaces Linux; the board then stays silent until the
next boot.

```bash
source env.sh
# 1. Press SW5 CPU_RESET on the board (never PROG)
# 2. Ask the boot ROM for the Linux path; the script exits as soon as the ROM prints INIT
python3 notes/vcu118_port/uart_tsi.py --tty /dev/ttyUSB1 --baud 921600 --boot-linux
# 3. Wait for the login prompt, log in, print the system info
python3 notes/vcu118_port/profiling/tools/linux_console.py --tty /dev/ttyUSB1 wait-login
```

Expected time from CPU_RESET to the login prompt: **about 9 minutes**.

| Phase | Time |
|---|---|
| Boot ROM copies the 48 MiB payload from the SD card (SPI at 1 MHz) | about 7 min |
| OpenSBI, kernel, Buildroot init | about 2 min |

`wait-login` waits up to 15 minutes (`--timeout`) and prints `uname -a`, the
ISA line and `free -m` once it has logged in. During the copy the console
shows nothing readable at 115200; that is normal
([`../README.md`](../README.md) 7.5, which also lists boot failures).

The board's root file system is an initramfs in RAM, so files pushed to
`/root/bench/` are gone after every reboot. The `run_linux*.sh` scripts
push on every run; this only matters for direct runs (section 5.3).

### 3.3 The first-issue hook

`gemm_bench` reports `first_issue_cycles`: the cycles from the start of the
timed region until just before the library's first RoCC command. Measuring
this needs a hook inside the library. The hook patch adds one line to
`include/gemmini.h` in the gemmini-rocc-tests submodule: a
`GEMMINI_HOOK_FIRST_ISSUE()` call in `tiled_matmul_outer`, before the first
`gemmini_extended_config_ex`. The macro is empty unless a program defines it,
so other programs build unchanged.

```bash
make -C notes/vcu118_port/profiling/bench setup    # applies it, or says it is there
# undo:
git -C generators/gemmini/software/gemmini-rocc-tests apply -R \
    "$PWD/notes/vcu118_port/patches/gemmini-rocc-tests-prof-hook.patch"
```

Every build checks for the hook first and stops if it is missing; without it
`first_issue_cycles` would silently read 0.

### 3.4 Rules for the shared board

- One user at a time. `/dev/ttyUSB1` carries both the TSI loader and the
  Linux console, so do not open it while someone else's run is going.
- Bare-metal runs need the physical CPU_RESET button (SW5) before each ELF,
  and they replace the running Linux. Never use PROG; it reloads the
  bitstream.
- Console output during a timed run means UART interrupts inside the
  measurement. `linux_console.py run` buffers the output on the board for
  this reason. Do not measure with `--live` or from a terminal session.

## 4. Building

### 4.1 Make variables

```bash
make -C notes/vcu118_port/profiling/bench TABLE=release              # -> prof-build/release/
make -C notes/vcu118_port/profiling/bench TABLE=release TARGETS=linux BENCHES=gemm_bench
```

| Variable | Default | Meaning |
|---|---|---|
| `TABLE` | `smoke` | `bench/tables/<TABLE>.h` |
| `TARGETS` | `baremetal linux` | which binaries |
| `BENCHES` | `gemm_bench conv_bench dma_bench` | which drivers |
| `OUT` | `prof-build/<TABLE>` | output directory |
| `EXTRA_CFLAGS` | empty | build options (below). A `CFLAGS=` on the make line would replace the official flags; do not use it |
| `VERIFY` | `1` | run the build check (4.2); `0` skips it |

**Build option.** `EXTRA_CFLAGS=-DBENCH_GEMM_NOP=1` replaces gemm_bench's
library call with an empty statement and leaves everything else in place.
Use it only to measure the rest of the program, for example whole-process
time with busybox `time`, and run it with `check=0`. Build it into its own
`OUT`.

### 4.2 Build check and golden files

After each build, `tools/verify_build.sh` disassembles every binary and
checks the timed region with `check_timed_region.py`:

| Check | Requirement |
|---|---|
| B (begin) | time, `rdinstret`, `rdcycle`, with no call, RoCC command, branch or fence between them |
| E (end) | a `fence` right before `rdcycle`, then `rdinstret` and time, with nothing between them |
| P (paths) | every path from begin reaches an end; none returns or reads the clocks on the way |
| W (work) | the library call (or the RoCC commands) is inside the region |
| H (hook) | the number of RoCC commands before the hook's `rdcycle`; reported, not judged |

This check exists because the timestamp reads have no "memory" clobber (as
in the earlier reference measurements), so only the disassembly shows
whether the compiler kept the work between them.

A **golden file** (`tools/golden/<TABLE>_<driver>-<target>.txt`) is the text
summary of the reviewed build's region: the functions called inside it, the
RoCC count and the hook position, without addresses. When one exists for the
table and the build has no `EXTRA_CFLAGS`, the summary must match it. A
mismatch means the region changed, for example after a compiler or
`gemmini.h` update, and must be reviewed. The files are plain text so that a
change shows up as a readable diff in review.

| Build | Checks applied |
|---|---|
| `TABLE=smoke` or `release`, no `EXTRA_CFLAGS` | B, E, P, W and golden |
| a new table, or any `EXTRA_CFLAGS` | B, E, P, W only |
| `BENCH_GEMM_NOP=1` | as above, with an empty gemm region allowed |
| `VERIFY=0` | none; do not publish numbers from such a build |

The report, with each binary's sha256, goes to `$(OUT)/verify.txt`.
`verify FAIL` fails the make; do not measure with that binary.

To accept a reviewed change, regenerate the golden file and commit it with
the change:

```bash
python3 notes/vcu118_port/profiling/tools/check_timed_region.py prof-build/release/gemm_bench-linux \
    --write-golden notes/vcu118_port/profiling/tools/golden/release_gemm_bench-linux.txt
```

`python3 notes/vcu118_port/profiling/tools/test_check_timed_region.py` tests
the checker itself. Run it only after changing the checker.

## 5. Running

### 5.1 Scripts

```bash
T=notes/vcu118_port/profiling/tools
$T/run_linux.sh release                              # Linux, groups 0 and 1
$T/run_linux_cpu.sh release                          # Linux, CPU baseline
$T/run_bm.sh release:gemm release:conv release:dma   # bare metal
python3 $T/bench_csv.py -o results/bm_release logs/bm_release_*.log
```

- `run_linux.sh <build>` takes a directory under `prof-build/`. For each
  driver it pushes the binary to `/root/bench/<build>/` and checks its
  sha256. It then runs the binary with `BENCH_GROUPS=$BGROUPS BENCH_REPS=$REPS`,
  logs to `logs/linux_<build>_<driver>_<ts>.log`, and collects the logs into
  `results/linux_<build>/`. Exit status 1 means a failed check, a truncated
  log or a non-zero exit code.
- `run_linux_cpu.sh <build>` runs gemm_bench's `cpu` path for square N³,
  one invocation per size, into `results/linux_<build>_cpu/`. It is kept
  outside the table because it is long. Speedup is `cycles(cpu) / cycles(ws)`
  at the same N.
- `run_bm.sh BUILD:DRIVER ...` runs one ELF per item, and each ELF runs that
  driver's whole table. Before each ELF the script waits for Enter: press
  CPU_RESET, then Enter. Boot Linux again afterwards (section 3.2).

Examples with options (all options in 5.2):

```bash
T=notes/vcu118_port/profiling/tools
# one driver: gemm only, the release table, groups 0 and 1, 21 reps
BENCHES=gemm_bench $T/run_linux.sh release
# one driver with fewer reps: conv only, 5 reps
BENCHES=conv_bench REPS=5 $T/run_linux.sh release
# two drivers, other counter groups: gemm and dma, groups 0, 2 and 3, 10 reps
BENCHES="gemm_bench dma_bench" BGROUPS=0,2,3 REPS=10 $T/run_linux.sh release
# timing only: dma, group 0, 3 reps (a quick check)
BENCHES=dma_bench BGROUPS=0 REPS=3 $T/run_linux.sh release
# CPU baseline for two sizes, 5 reps
SIZES="16 64" REPS=5 $T/run_linux_cpu.sh release
# bare metal, one driver (table rows and reps as built; no options)
$T/run_bm.sh release:gemm
```

Each `run_linux.sh` call replaces the CSV files of the drivers it ran in
`results/linux_<build>/` (section 6.4); the logs in `logs/` are kept.

### 5.2 Options

| Option | Where | Default | Effect |
|---|---|---|---|
| `BGROUPS` | `run_linux.sh` env | `0,1` | counter groups (0–6); each workload runs once per group |
| `REPS` | `run_linux.sh`, `run_linux_cpu.sh` env | `21` | reps per run (1..255) |
| `BENCHES` | `run_linux.sh` env | every `*_bench-linux` in the build | drivers to run, e.g. `gemm_bench` |
| `SIZES` | `run_linux_cpu.sh` env | the 12 release sizes | N for the CPU baseline, e.g. `"16 64"` |
| `TTY` | `run_linux*.sh` env | `/dev/ttyUSB1` | console port |
| `--tty`, `--baud` | `run_bm.sh` | `/dev/ttyUSB1`, `921600` | loader port and rate |
| `BENCH_GROUPS` | driver env (Linux) | the table's groups | what `BGROUPS` sets |
| `BENCH_REPS` | driver env (Linux) | the table's reps | what `REPS` sets |
| CLI arguments | Linux driver | the table | one config instead of the table (5.3) |

What can be changed where, without editing code:

| To change | Linux, scripts | Linux, direct run | Bare metal |
|---|---|---|---|
| Counter group | `BGROUPS` | `BENCH_GROUPS` or CLI `group` | table rows (rebuild) |
| Reps | `REPS` | `BENCH_REPS` or CLI `reps` | table rows (rebuild) |
| Driver | `BENCHES` | choice of binary | `run_bm.sh <build>:<driver>` |
| ws / cpu (gemm) | `run_linux.sh` runs the table; `run_linux_cpu.sh` runs cpu | CLI `{ws\|cpu}` | table `DF_WS` / `DF_CPU` (rebuild) |
| Sizes, layers | new table (rebuild) | CLI arguments | new table (rebuild) |
| Check on / off | table | CLI `check` | table (rebuild) |

Notes:

- With `BENCH_GROUPS`, each workload's group-0 row (or its first row) runs
  once per listed group, and its tag gets `_g<group>`. Only the group-0 run
  keeps the row's check. This also applies to a CLI config.
- Counter groups apply to Gemmini paths only; gemm `cpu` runs are group 0.
- Bare metal has no environment and no arguments. It runs exactly the
  table's rows and reps.

### 5.3 One config, by hand (Linux)

Each Linux binary takes one config from its arguments instead of the table:

```sh
gemm_bench-linux  I J K {ws|cpu} group reps check [tag]
conv_bench-linux  {dw|st|ds|ra} batch in_dim in_ch out_ch kernel stride padding group reps check [tag]
dma_bench-linux   {mvin_sp|mvin_acc|mvout_acc} cols rows stride footprint total group reps check [tag]
```

| Argument | Meaning |
|---|---|
| `group` | counter group 0–6 (section 7) |
| `reps` | timed runs, 1..255; rep 0 is the cold run |
| `check` | 1 = compare with a CPU reference (computed outside the timed region) |
| `tag` | label for the CSV (default `argv`) |
| conv shape | All fields are used as given. `dw` and `ra` need `out_ch` = `in_ch`; `ds` needs `kernel stride padding` = `1 2 0`; `ra` needs `1 1 0`. A config the library cannot run reports `pass=-2`. An unknown kind runs as `st`. There is no pool from the CLI |
| dma `cols rows` | elements per row, rows per command (1..16) |
| dma `stride footprint total` | bytes between rows (0 = dense); the DRAM window the stream wraps in (0 = no reuse); payload bytes to move |

A direct run takes three steps: push the binary, run it, convert the log.

```bash
source env.sh
LC="python3 -u notes/vcu118_port/profiling/tools/linux_console.py --tty /dev/ttyUSB1"
# 1. Push (again after every reboot: the board's /root is in RAM)
$LC push prof-build/release/gemm_bench-linux /root/bench/gemm_bench-linux
# 2. Run; the output is buffered on the board and written to the log at the end
$LC run "/root/bench/gemm_bench-linux 128 128 128 ws 1 21 0 ws128" --log logs/my_ws128.log
# 3. Convert to CSV
python3 notes/vcu118_port/profiling/tools/bench_csv.py -o results/my_ws128 logs/my_ws128.log
```

More examples:

```bash
# whole table, groups 2 and 3, 5 reps
$LC run "BENCH_GROUPS=2,3 BENCH_REPS=5 /root/bench/gemm_bench-linux" --log logs/my_g23.log
# ResNet50 3x3 layer at 56x56, group 1
$LC run "/root/bench/conv_bench-linux st 4 56 64 64 3 1 1 1 5 0 r_conv3" --log logs/my_conv3.log
# mvin of 64-byte rows, 16 rows per command, 256 KiB, group 5
$LC run "/root/bench/dma_bench-linux mvin_sp 64 16 0 0 262144 5 10 0 in_c64" --log logs/my_dma.log
```

Other subcommands: `run CMD` runs any shell command (`$LC run "uname -a"`),
`interrupt` sends Ctrl-C to a hung command, and `wait-login` waits for the
boot. `run` returns the command's exit code, and `push` returns 3 on a
sha256 mismatch.

A terminal (picocom) on the console also works, and `bench_csv.py` reads its
log file. The output then goes to the UART while the driver runs, so use a
terminal only for trying things out, not for numbers.

### 5.4 One ELF, by hand (bare metal)

```bash
source env.sh
# press CPU_RESET first
python3 notes/vcu118_port/uart_tsi.py --tty /dev/ttyUSB1 --baud 921600 \
    prof-build/release/gemm_bench-baremetal 2>&1 | tee logs/bm_my_gemm.log
python3 notes/vcu118_port/profiling/tools/bench_csv.py -o results/bm_my logs/bm_my_gemm.log
```

Each ELF needs its own CPU_RESET. The run ends with `exit code 0`, and the
board then needs a reset before the next ELF or a Linux boot.

### 5.5 A new table

A table is a header in `bench/tables/` with one array per driver. A driver
whose array is missing from the table runs nothing. The row macros:

```c
GEMM(tag, I, J, K, df, group, reps, check)                  /* df: DF_WS or DF_CPU */
CONV_DWC(tag, batch, dim, ch, kernel, stride, padding, group, reps, check)
CONV_STC(tag, batch, dim, in_ch, out_ch, kernel, stride, padding, group, reps, check)
CONV_STP(tag, batch, dim, in_ch, out_ch, kernel, stride, padding,
         pool_size, pool_stride, pool_padding, group, reps, check)
CONV_DSC(tag, batch, dim, in_ch, out_ch, group, reps, check)
CONV_RAC(tag, batch, dim, ch, group, reps, check)
DMA(tag, mode, cols, rows, stride, footprint, total, group, reps, check)
                                     /* mode: DMA_MVIN_SP, DMA_MVIN_ACC, DMA_MVOUT_ACC */
```

An example, `bench/tables/my.h`:

```c
#ifdef BENCH_GEMM
#define HAVE_GEMM_TABLE 1
static const gemm_cfg_t GEMM_TABLE[] = {
  GEMM("ws200_g0", 200, 200, 200, DF_WS, 0, 10, 1),
  GEMM("ws200_g1", 200, 200, 200, DF_WS, 1, 10, 0),
};
#endif
```

```bash
make -C notes/vcu118_port/profiling/bench TABLE=my BENCHES=gemm_bench   # structure check only, no golden
notes/vcu118_port/profiling/tools/run_linux.sh my
notes/vcu118_port/profiling/tools/run_bm.sh my:gemm
```

Name the rows of one workload `<base>_g<group>`: with `BENCH_GROUPS` the
drivers treat rows with the same base name as one workload. A config the
hardware cannot run is reported with `pass=-2` and skipped, and the run goes
on.

## 6. What is measured

### 6.1 Timed region

```text
begin:  TIME, rdinstret, rdcycle          (counters reset just before)
        <library call>
end:    fence, rdcycle, rdinstret, TIME   (counters snapshotted just after)
```

- **`cycles`** counts every core clock, so on Linux it includes the timer
  interrupt (250 Hz) and any other interrupt taken during the call. It
  excludes only WFI. Rocket and Gemmini share the 50 MHz clock, so cycles
  and Gemmini counter values are in the same unit. Rocket's `fence` waits
  until Gemmini reports idle, so all work issued inside the region is
  counted.
- **TIME** is `mtime`, the CLINT's 50 kHz counter (`0x200bff8`). On bare
  metal it is a direct load. On Linux it is `rdtime`, which Rocket does not
  implement in hardware: the instruction traps to OpenSBI, which reads
  `mtime` and returns it (about 450 cycles). The reads sit outside the
  cycles window, so their cost is in `time_ticks` but not in `cycles`. The
  resolution is 20 µs, so `time_ticks` is only meaningful for calls well
  above that.
- **Gemmini counters** are reset right before begin and snapshotted right
  after end, so their window encloses the cycles window by a few cycles.
- **rep 0** is the first run after `gemmini_flush()`: Gemmini's TLB is cold
  and the inputs were just written by the CPU. Later reps are warm. Report
  rep 0 separately and use the median of reps 1..n as the warm value.

### 6.2 Driver columns

Every `CSV` row ends with `group,rep,pass,cycles,instret,c0..c7`, where
c0..c7 are the group's 8 counters. `bench_csv.py` adds one `ev_<EVENT>`
column per event.

| Driver | Timed call | Own columns |
|---|---|---|
| `gemm_bench` | `tiled_matmul_auto(I,J,K,...)`. `ws`: Gemmini, `tiled_matmul_outer` → `gemmini_loop_ws` (LoopMatmul). `cpu`: the library's CPU path, `matmul_cpu` | `I,J,K,df`; `tI,tJ,tK` = the tile the library picked (in DIM blocks); `first_issue_cycles` (0 for cpu); `time_ticks` |
| `conv_bench` | `dw` `tiled_conv_dw_auto`, `st` `tiled_conv_auto` (+ optional pool), both LoopConv. `ds` `tiled_conv_downsample` (LoopMatmul per output row). `ra` `tiled_resadd_auto` | `kind,batch,in_dim,in_ch,out_ch,out_dim,kernel,stride,padding,pool,macs`; `issue_cycles`; `time_ticks` |
| `dma_bench` | A stream of single `mvin` (to scratchpad / accumulator) or `mvout` (from accumulator) commands issued by Rocket | `mode,cols,rows,stride,footprint,ncmds,bytes,time_ticks` |

- **`first_issue_cycles`** (gemm): cycles from the start of the region until
  just before the first RoCC command, read by the hook. This is the CPU-side
  preparation. `cycles − first_issue_cycles` is the Gemmini span, from the
  first command handed over until the fence passes.
- **`issue_cycles`** (conv): cycles until the library call returns, before
  the final fence. `dw` and `st` return right after issuing, so there it is
  Rocket's issue time. `ds` and `ra` fence inside the library, so there it
  covers nearly all the work.
- **`pass`**: 1 = checked and correct, 0 = wrong, -1 = not checked, -2 = a
  config the hardware cannot run (skipped).

### 6.3 The release table

[`bench/tables/release.h`](bench/tables/release.h): every workload has a
group-0 row (timing) and a group-1 row (`MAIN_*`).

| Driver | Workloads | Reps (bare metal) | Checked |
|---|---|---|---|
| gemm | `ws` square N³, N = 16, 32, 48, 64, 96, 128, 192, 256, 320, 384, 448, 512 | 10 | every g0 row |
| conv | ResNet50 / MobileNet layers, batch 4: st conv_1 (7×7 s2 + pool), MobileNet conv_1, ResNet50 3×3 at 56/28/14/7 and one s2; ds conv_15, conv_47; ra stage 1 and 4; dw MobileNet dw2/5/8/14/23/44. Plus six small `*_chk` rows | 3 (`*_chk`: 2) | `*_chk` rows only |
| dma | mvin to scratchpad: row size 8–64 B, 1/4/16 rows per command, 4 KiB stride, L2 vs DDR; mvin to accumulator; mvout from accumulator, 16/64 cols, L2 and DDR | 10 | every g0 row |

Compared with the earlier E16 build (the source of earlier spreadsheets),
release gemm `ws` agrees within ±0.5 % from 192³ up. Below that it is 60–90
cycles shorter (922 vs 1,002 at 16³, 2,784 vs 2,883 at 64³; Linux, group 0,
median of reps 1–20), because the release driver dropped a mode dispatch
that sat inside the timed region. `cpu` agrees within 0.2 %.

### 6.4 Logs and CSV files

A run produces three kinds of file:

| File | Written by | Content |
|---|---|---|
| `logs/linux_<build>_<driver>_<ts>.log`, `logs/bm_<build>_<driver>_<ts>.log` | `run_linux*.sh`, `run_bm.sh`, `linux_console.py run --log` | everything the driver printed; one file per driver run, never overwritten |
| `results/<dir>/<driver>.csv` | `bench_csv.py` | one row per timed run |
| `results/<dir>/<driver>_counters.csv` | `bench_csv.py` | one row per counter value (groups 1–6 only) |

**Log.** The lines that matter start with a tag; everything else is loader
or console text and is ignored by `bench_csv.py`.

```text
# linux_console.py run: /root/bench/release/gemm_bench-linux 16 16 16 cpu 0 5 1 cpu16
CSVI,gemm,release,linux,DIM=16,BANK_NUM=4,BANK_ROWS=4096,ACC_ROWS=1024,MAX_BYTES=64
CSVG,1,MAIN_LD_CYCLES,MAIN_ST_CYCLES,...,LOOP_MATMUL_ACTIVE_CYCLES
CSVH,gemm,table,env,idx,tag,I,J,K,df,tI,tJ,tK,first_issue_cycles,time_ticks,group,rep,pass,cycles,instret,c0,...,c7
CSV,gemm,release,linux,0,cpu16,16,16,16,cpu,0,0,0,0,43,0,0,1,42732,22497,0,0,0,0,0,0,0,0
...
CSVS,gemm,release,linux,rows=5,pass=2,fail=0,skip=0
  elapsed 0.4 s
  exit code 0
```

| Tag | Content |
|---|---|
| `CSVI` | driver, table, env (`bm` / `linux`), Gemmini parameters |
| `CSVG` | counter-group legend: group number and its 8 event names |
| `CSVH` | column header of the `CSV` lines |
| `CSV` | one timed run |
| `CSVS` | summary: rows, pass, fail, skip |

A complete, good log has a `CSVS` line with `fail=0` and ends with
`exit code 0`. A log without `CSVS` was cut off.

**`<driver>.csv`.** One row per timed run, columns in this order:

| Columns | Meaning |
|---|---|
| `table,env,idx,tag` | which table, bare metal or Linux, row index in the table, row name |
| driver columns | the config and the driver's own values (section 6.2), e.g. `I,J,K,df,tI,tJ,tK,first_issue_cycles,time_ticks` |
| `group,rep,pass` | counter group, rep number (0 = cold), check result (section 6.2) |
| `cycles,instret` | the timed values |
| `c0..c7` | raw counter slots; 0 in group 0 |
| `log` | log file the row came from |
| `ev_<EVENT>` | the same counter values under their event names, one column per event of any group; empty when the row's group does not read that event |

To read it:

- **Timing:** rows with `group` = 0. Take rep 0 as the cold value and the
  median of `cycles` over rep ≥ 1 as the warm value.
- **Counters:** rows of that group, the `ev_<EVENT>` columns, same rep rule.
  Compare them with `cycles` of the same row.
- Leave out `pass` = -2 (skipped config, all values 0). `pass` = 0 is a wrong
  result; `bench_csv.py` reports it.

**`<driver>_counters.csv`.** The same counter values in long form, one row
per (run, counter): the config columns, then `group,rep,pass,cycles,event,value,log`.
Group-0 and skipped runs have no rows. Use it for pivot tables and plots,
filtered by `event`.

**`bench_csv.py`.** It takes any number of logs and merges them into one
set of files, for example the logs of one board session:

```bash
python3 notes/vcu118_port/profiling/tools/bench_csv.py -o results/my_session logs/linux_release_*_20261230_*.log
```

It prints one summary line per log and per driver, then a `PROBLEMS` list if
something is wrong (failed check, cut-off log, column mismatch, non-zero
exit code), and exits 1 in that case. The CSV files are written either way.

**Overwriting.** `bench_csv.py` rewrites `<driver>.csv` in the output
directory from the logs it is given. `run_linux.sh release` passes only the
logs of the current run, so `results/linux_release/` always holds the last
run; with `BENCHES=gemm_bench` only `gemm.csv` is replaced and the other
drivers' files stay from an earlier run. The logs are kept, so older results
can be rebuilt from them at any time. The output is CSV only; spreadsheets
are made from it separately.

## 7. Gemmini counter groups

### 7.1 What the counters are

Gemmini has 8 counter slots. Each slot is set to one event and, during the
run, adds 1 in every cycle in which that event's signal is high: for
example "only the load controller is busy" or "execute waits for operand
A". The counts are in cycles of the 50 MHz clock that Rocket also uses, so
they compare directly with `cycles`. A few events are instead values kept by
a Gemmini module, such as bytes moved by the DMA; these are called
external. Event codes and names are those of `include/gemmini_counter.h`;
the signals are in the Gemmini RTL (`generators/gemmini/src/main/scala/gemmini/`,
search for `connectEventSignal`).

Around each timed run the drivers reset the counters, and after the fence
they freeze all 8 values at once (a snapshot) and read them (section 6.1).
A read returns 32 bits, so one run must stay below 2³² counts per slot
(86 s).

### 7.2 Groups

Since there are 8 slots, one run reads one group of 8 events. The groups are
a choice of these drivers, defined in `bench_common.h` (`BENCH_G1` ..
`BENCH_G6`), built by these rules:

- **8 events per group**, so a run fills every slot.
- **One kind per group.** Incremental and external events cannot share a
  group: the hardware snapshot treats every slot as the kind of slot 0, so a
  mixed group reads garbage. The drivers refuse such a group at start-up.
  Group 4 is the external group.
- **One question per group.** Events that are compared with each other are
  read in the same run.
- **Group 0 reads nothing.** It is the timing reference and the only group
  that runs the correctness check.

| Group | Question | Events |
|---|---|---|
| 0 | how long does the call take? | none |
| 1 overlap | how long were load / store / execute busy, and how much did they overlap? | `MAIN_LD`, `MAIN_ST`, `MAIN_EX`, `MAIN_LD_EX`, `MAIN_LD_ST`, `MAIN_ST_EX`, `MAIN_LD_ST_EX` (`_CYCLES`), `LOOP_MATMUL_ACTIVE_CYCLES` |
| 2 execute | why is execute not computing? | `EXE_ACTIVE`, `EXE_FLUSH`, `EXE_CONTROL_Q_BLOCK`, `EXE_PRELOAD_HAZ`, `EXE_OVERLAP_HAZ`, `SCRATCHPAD_A_WAIT`, `SCRATCHPAD_B_WAIT`, `ACC_D_WAIT` |
| 3 load/store | what do load and store wait for? | `LOAD_ACTIVE`, `LOAD_DMA_WAIT`, `LOAD_SCRATCHPAD_WAIT`, `STORE_ACTIVE`, `STORE_DMA_WAIT`, `STORE_SCRATCHPAD_WAIT`, `RESERVATION_STATION_FULL`, `RESERVATION_STATION_ACTIVE` |
| 4 DMA (external) | how many bytes moved, at what latency? | `RDMA_BYTES_REC`, `WDMA_BYTES_SENT`, `RDMA_TOTAL_LATENCY`, `WDMA_TOTAL_LATENCY`, `RESERVATION_STATION_LD/ST/EX_COUNT`, `RDMA_BYTES_REC` again |
| 5 DMA | is the DMA held up by the bus or the TLB? | `RDMA_ACTIVE`, `WDMA_ACTIVE`, `RDMA_TL_WAIT`, `WDMA_TL_WAIT`, `RDMA_TLB_WAIT`, `WDMA_TLB_WAIT`, `DMA_TLB_MISS_CYCLE`, `DMA_TLB_TOTAL_REQ` |
| 6 TLB/bank | TLB hit rate and the operand waits group 2 has no room for | `DMA_TLB_HIT_REQ`, `DMA_TLB_TOTAL_REQ`, `SCRATCHPAD_D_WAIT`, `ACC_A_WAIT`, `ACC_B_WAIT`, `A/B/D_GARBAGE_CYCLES` |

Two repeats are deliberate: `RDMA_BYTES_REC` twice in group 4 (both slots
must agree, which `bench_csv.py` checks), and `DMA_TLB_TOTAL_REQ` in groups
5 and 6. Events not in any group: `STORE_POOLING_CYCLE`, the `IM2COL_*`
events and `TRANSPOSE_PRELOAD_UNROLLER_ACTIVE_CYCLES`.

The release table holds groups 0 and 1. On Linux any other set is one
environment variable away (`BGROUPS=0,1,2,3,5`); on bare metal, add rows to
a table.

### 7.3 Reading group 1

The seven `MAIN_*` events are mutually exclusive: each counts the cycles in
which exactly that set of controllers is busy.

| Value | Formula |
|---|---|
| busy | sum of the seven `MAIN_*` |
| idle | `cycles − busy` |
| `ld_any` | `MAIN_LD + MAIN_LD_ST + MAIN_LD_EX + MAIN_LD_ST_EX` |
| `st_any` | `MAIN_ST + MAIN_LD_ST + MAIN_ST_EX + MAIN_LD_ST_EX` |
| `ex_any` | `MAIN_EX + MAIN_LD_EX + MAIN_ST_EX + MAIN_LD_ST_EX` |

Idle includes the CPU-side time before the first command
(`first_issue_cycles`) and cycles in which Gemmini holds commands but no
controller runs yet.

### 7.4 Events that do not mean what the name says

Only relevant when reading groups 3–6:

- `RDMA_BYTES_REC` is inflated: it counts the whole request size on every
  16-byte beat (a 64-byte read counts 4×). Use the workload's bytes for
  read traffic. `WDMA_BYTES_SENT` is exact.
- `RESERVATION_STATION_FULL_CYCLES` counts every cycle without a new
  command, idle cycles included; it is not "full".
- `RDMA_TLB_WAIT_CYCLES` / `WDMA_TLB_WAIT_CYCLES` also count while that DMA
  direction is idle. Read them only where that direction is active.
- `DMA_TLB_TOTAL_REQ` counts changes of page, not DMA requests: a one-entry
  filter in front of the TLB absorbs requests to the same page.

## 8. Fixed choices of the drivers

These are choices made in the code, not by the hardware. Earlier results
depend on them, so change one only with a reason.

| Choice | Value | Where |
|---|---|---|
| Inputs | int8 in {-1, 0, 1} from an xorshift32 PRNG, seeded per config (gemm: I, J, K; conv: shape; dma: table row). Same values on bare metal and Linux; no int8 saturation up to K ≈ 2048 | `bench_common.h`, each driver |
| Library arguments | identity scales, no activation, no bias (gemm), strides = row lengths | each driver |
| Reps | release table: 10 (gemm, dma), 3 (conv), 2 (`*_chk`). Linux scripts: 21 | `tables/release.h`, `run_linux*.sh` |
| Warm value | median of reps 1..n; rep 0 reported separately | section 6.1 |
| Memory, bare metal | a fixed DDR window at `0xA0000000` (512 MiB), so the loader does not zero-fill it over the UART | `bench_common.h` |
| Memory, Linux | `mlockall`, one 4 KiB-aligned pool, every page touched before any DMA. 4 KiB pages only, no huge pages | `bench_common.h` |
| Buffer alignment | 64 bytes | `bench_common.h` |
| Checks | gemm: rep 0 and the last rep against a naive loop. conv: rep 0 against the library's CPU path, small `*_chk` rows only (full layers take minutes on the CPU). dma: rep 0, the last command's data. All are computed outside the timed region, in group 0 only | each driver |
| Release sizes | gemm and dma as in the earlier E16 / E4 runs; conv layers from `imagenet/resnet50_params.h` and `mobilenet_params.h`, batch 4 | `tables/release.h` |
| Counter groups | 8 events each, groups 0–6 (section 7) | `bench_common.h` |

## 9. Metric definitions

f = 50 MHz, DIM = 16 (256 MACs per cycle).

| Metric | Definition |
|---|---|
| Time | cycles / f (or `time_ticks` × 20 µs) |
| MACs (GEMM) | I·J·K; ideal cycles = MACs / 256 |
| MAC utilization | ideal cycles / cycles |
| Throughput | 2·MACs / time; peak 25.6 GOPS |
| Gemmini span (gemm) | cycles − first_issue_cycles |
| Occupancy (group 1) | busy = Σ MAIN_*, as a fraction of cycles; `ld_any`, `st_any`, `ex_any` likewise (section 7.3) |
| DMA bandwidth | payload `bytes` / cycles (B/cycle) |
| Speedup | cycles(cpu) / cycles(ws), same N and environment |

## 10. Known limits

- On Linux, `cycles` includes the 250 Hz timer interrupt (about 8 % of the
  time on this board) and any other interrupt. Bare metal is the
  interrupt-free reference.
- Counter reads are 32 bits; one run must stay below 2³² events per counter.
- One group per run: counters of different groups come from different runs
  of the same workload.
- conv has no CPU-only mode, so there is no conv speedup; gemm has one
  (`cpu`).
- The drivers time single library calls. Whole-model timing (resnet50,
  mobilenet) is not covered.

## 11. Troubleshooting

| Symptom | Cause / fix |
|---|---|
| `linux_console.py`: `error: timeout; last output: ''` | Nothing answers on the console: Linux is not running, usually after a bare-metal run. Boot it (section 3.2) |
| `linux_console.py`: timeout with some output | A command is still running or is hung: `interrupt`. If the shell still does not answer, reboot (section 3.2; CPU_RESET, never PROG) |
| `wait-login`: `no login prompt` | No boot was requested, or the boot stopped. Press CPU_RESET and repeat section 3.2; [`../README.md`](../README.md) 7.5 lists boot failures |
| `run` exits with rc=127 (`not found`) | The binary is not on the board, because it was rebooted after the last push. Push again (section 5.3) |
| `gemmini.h has no GEMMINI_HOOK_FIRST_ISSUE hook` | Run `make setup` |
| `make setup`: `patch does not apply` | `include/gemmini.h` differs from the submodule commit; check `git -C generators/gemmini/software/gemmini-rocc-tests diff include/gemmini.h` |
| `verify FAIL` | The compiler moved code across the timed region, or the region changed. Read `$(OUT)/verify.txt` (section 4.2), and do not measure with that binary |
| `rc=132` (SIGILL) on Linux | `perf_user_access` is not 2 (section 3.1) |
| `cycles` = 0 on Linux | SD image without the OpenSBI patch (section 3.1) |
| `uart_tsi.py`: `no response from target` | No CPU_RESET since the last run |
| `No module named 'serial'` | Run `source env.sh` first (its Python has pyserial) |
