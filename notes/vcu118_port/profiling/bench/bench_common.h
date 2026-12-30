/* bench_common.h - shared helpers for the VCU118 Gemmini profiling drivers.
 *
 * Not part of upstream gemmini-rocc-tests.  The drivers are built with its own
 * bareMetalC/Makefile (see Makefile next to this file), as -baremetal and
 * -linux from the same source.
 *
 * Output: one CSV line per measured run, prefixed so a log can be filtered:
 *   CSVI,...  build info (once)          CSVG,...  counter-group legend
 *   CSVH,...  column header (per bench)  CSV,...   one run
 *   CSVS,...  summary (pass/fail/skip)
 */
#ifndef BENCH_COMMON_H
#define BENCH_COMMON_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#ifndef BAREMETAL
#include <sys/mman.h>
#endif
#include "include/gemmini_testutils.h"
#include "bench_flags.h"

/* ------------------------------------------------------------------ build */

#define BENCH_STR2(x) #x
#define BENCH_STR(x) BENCH_STR2(x)
#ifndef BENCH_TABLE
#define BENCH_TABLE smoke
#endif
#define BENCH_TABLE_NAME BENCH_STR(BENCH_TABLE)
#define BENCH_TABLE_FILE BENCH_STR(tables/BENCH_TABLE.h)

/* Runtime environment label in every CSV line: "bm" or "linux" (4 KiB pages). */
static const char *bench_env_label = "bm";
#define BENCH_ENV bench_env_label

/* Linux-only runtime overrides (environment variables; ignored bare-metal):
 *   BENCH_GROUPS=0,1   run every workload (each group-0 table row) once per
 *                      listed counter group; rows of other groups are dropped.
 *                      Only group 0 keeps the row's check flag.
 *   BENCH_REPS=N       repetitions per run (overrides the table, 1..255).  */
static int bench_env_int(const char *name, int dflt) {
#ifdef BAREMETAL
  (void)name;
  return dflt;
#else
  const char *v = getenv(name);
  return (v && *v) ? atoi(v) : dflt;
#endif
}

enum { BENCH_SKIPPED = -2, BENCH_UNCHECKED = -1, BENCH_FAIL = 0, BENCH_PASS = 1 };

/* ----------------------------------------------------------------- output */
/* riscv-tests' bare-metal printf() sends every character as its own HTIF
 * syscall, i.e. several UART-TSI round trips per character.  Lines are built
 * in a buffer and sent with one SYS_write instead (uart_tsi.py and fesvr
 * both serve SYS_write on fd 1).  Output always happens outside timed code. */

#define BENCH_LINE_MAX 1024
typedef struct { char b[BENCH_LINE_MAX]; size_t n; } bench_line_t;

static void bl_reset(bench_line_t *l) { l->n = 0; l->b[0] = 0; }

static void bl_str(bench_line_t *l, const char *s) {
  while (*s && l->n < BENCH_LINE_MAX - 2) l->b[l->n++] = *s++;
  l->b[l->n] = 0;
}

static void bl_u64(bench_line_t *l, uint64_t v) {
  char t[24];
  int i = 0;
  do { t[i++] = (char)('0' + v % 10); v /= 10; } while (v);
  while (i && l->n < BENCH_LINE_MAX - 2) l->b[l->n++] = t[--i];
  l->b[l->n] = 0;
}

static void bl_s64(bench_line_t *l, int64_t v) {
  if (v < 0) { bl_str(l, "-"); bl_u64(l, (uint64_t)(-(v + 1)) + 1); }
  else bl_u64(l, (uint64_t)v);
}

static void bl_cs(bench_line_t *l, const char *s) { bl_str(l, ","); bl_str(l, s); }
static void bl_cu(bench_line_t *l, uint64_t v) { bl_str(l, ","); bl_u64(l, v); }
static void bl_ci(bench_line_t *l, int64_t v) { bl_str(l, ","); bl_s64(l, v); }

#ifdef BAREMETAL
extern volatile uint64_t tohost;    /* riscv-tests benchmarks/common/syscalls.c */
extern volatile uint64_t fromhost;
static void bench_write(const char *s, size_t n) {
  volatile uint64_t magic_mem[8] __attribute__((aligned(64)));
  magic_mem[0] = 64;              /* SYS_write */
  magic_mem[1] = 1;               /* stdout */
  magic_mem[2] = (uintptr_t)s;
  magic_mem[3] = n;
  __sync_synchronize();
  tohost = (uintptr_t)magic_mem;
  while (fromhost == 0)
    ;
  fromhost = 0;
  __sync_synchronize();
}
#else
static void bench_write(const char *s, size_t n) {
  fwrite(s, 1, n, stdout);
  fflush(stdout);
}
#endif

static void bl_emit(bench_line_t *l) {
  l->b[l->n++] = '\n';
  bench_write(l->b, l->n);
  bl_reset(l);
}

static void bench_msg(const char *s) {
  bench_line_t l;
  bl_reset(&l);
  bl_str(&l, s);
  bl_emit(&l);
}

/* --------------------------------------------------------------- data/rng */
/* Own PRNG (xorshift32) so bare-metal (newlib) and Linux (glibc) generate the
 * same matrices.  Values in {-1,0,1}: no int8 saturation up to K ~ 2048. */

static uint32_t bench_rng = 1;
static void bench_srand(uint32_t s) { bench_rng = s ? s : 1; }
static uint32_t bench_rand(void) {
  uint32_t x = bench_rng;
  x ^= x << 13; x ^= x >> 17; x ^= x << 5;
  return bench_rng = x;
}
static elem_t bench_rand_elem(void) { return (elem_t)((int)(bench_rand() % 3) - 1); }


static bool bench_equal(const void *a, const void *b, size_t n) {
  const uint8_t *x = (const uint8_t *)a, *y = (const uint8_t *)b;
  for (size_t i = 0; i < n; i++)
    if (x[i] != y[i]) return false;
  return true;
}

/* ----------------------------------------------------------------- memory */
/* Bare-metal: buffers live in a fixed DDR window above the ELF image, so the
 * loader does not zero-fill them over the UART (it does zero-fill .bss).  DDR
 * is 0x8000_0000 + 2 GiB; the ELF, tohost and the stack (_end + 128 KiB) sit
 * at its bottom.  Linux: one mlock'ed pool of 4 KiB pages sized by the caller,
 * every page faulted in before any DMA. */

#ifndef BENCH_ARENA_BASE
#define BENCH_ARENA_BASE 0xA0000000UL
#endif
#ifndef BENCH_ARENA_SIZE
#define BENCH_ARENA_SIZE (512UL << 20)
#endif

static uint8_t *bench_arena, *bench_arena_cur, *bench_arena_end;

static void bench_mem_init(size_t linux_bytes) {
#ifdef BAREMETAL
  (void)linux_bytes;
  bench_arena = (uint8_t *)BENCH_ARENA_BASE;
  bench_arena_end = bench_arena + BENCH_ARENA_SIZE;
#else
  bench_env_label = "linux";
  if (mlockall(MCL_CURRENT | MCL_FUTURE) != 0) {
    perror("mlockall failed");
    exit(2);
  }
  size_t n = (linux_bytes + 4095) & ~(size_t)4095;
  if (n == 0) n = 4096;
  /* posix_memalign, not aligned_alloc: the official flags are -std=gnu99,
   * which does not declare the C11 function (an implicit int return would
   * truncate the pointer on rv64). */
  void *pool = NULL;
  if (posix_memalign(&pool, 4096, n) != 0 || !pool) {
    perror("posix_memalign failed");
    exit(2);
  }
  bench_arena = (uint8_t *)pool;
  memset(bench_arena, 0, n);  /* fault every page in before any DMA */
  bench_arena_end = bench_arena + n;
#endif
  bench_arena_cur = bench_arena;
}

static void bench_mem_reset(void) { bench_arena_cur = bench_arena; }

/* Every buffer starts on a 64-byte line (Gemmini needs DIM-byte rows). */
#define BENCH_ALIGN 64
#define BENCH_ALLOC_SLACK BENCH_ALIGN
static void *bench_alloc(size_t bytes) {
  uintptr_t p = ((uintptr_t)bench_arena_cur + BENCH_ALIGN - 1) & ~(uintptr_t)(BENCH_ALIGN - 1);
  if (p + bytes > (uintptr_t)bench_arena_end) {
    bench_msg("ERROR,arena exhausted");
    exit(2);
  }
  bench_arena_cur = (uint8_t *)(p + bytes);
  return (void *)p;
}

/* --------------------------------------------------------------- counters */
/* Gemmini has 8 counter slots.  A group fills all 8; one run reads one group.
 * Group 0 configures nothing and reads nothing (pure timing).  Event codes are
 * the ones in include/gemmini_counter.h; all of them are wired in this
 * bitstream's RTL.  Configuring a slot clears it; counter_reset() clears all
 * counters but keeps the configuration.
 *
 * A group must be all-incremental or all-external.  CounterFile.scala:179
 * takes the "is external" flag of the slot addressed by the command
 * (counter_is_external(io.addr)) when it captures a snapshot, and the
 * snapshot command addresses slot 0: every slot is captured as if it had
 * slot 0's type.  A mixed group therefore reads garbage in the slots whose
 * type differs from slot 0 (seen on the board in Phase 2 / e0).
 * bench_check_groups() rejects mixed groups at start-up. */

#define BENCH_G1(X) X(MAIN_LD_CYCLES) X(MAIN_ST_CYCLES) X(MAIN_EX_CYCLES) \
  X(MAIN_LD_EX_CYCLES) X(MAIN_LD_ST_CYCLES) X(MAIN_ST_EX_CYCLES) \
  X(MAIN_LD_ST_EX_CYCLES) X(LOOP_MATMUL_ACTIVE_CYCLES)
#define BENCH_G2(X) X(EXE_ACTIVE_CYCLE) X(EXE_FLUSH_CYCLE) X(EXE_CONTROL_Q_BLOCK_CYCLE) \
  X(EXE_PRELOAD_HAZ_CYCLE) X(EXE_OVERLAP_HAZ_CYCLE) X(SCRATCHPAD_A_WAIT_CYCLE) \
  X(SCRATCHPAD_B_WAIT_CYCLE) X(ACC_D_WAIT_CYCLE)
#define BENCH_G3(X) X(LOAD_ACTIVE_CYCLE) X(LOAD_DMA_WAIT_CYCLE) X(LOAD_SCRATCHPAD_WAIT_CYCLE) \
  X(STORE_ACTIVE_CYCLE) X(STORE_DMA_WAIT_CYCLE) X(STORE_SCRATCHPAD_WAIT_CYCLE) \
  X(RESERVATION_STATION_FULL_CYCLES) X(RESERVATION_STATION_ACTIVE_CYCLES)
/* G4 is the only all-external group.  RESERVATION_STATION_*_COUNT are queue
 * occupancies at capture time (0 after the fence: a check that the queues
 * drained); slot 7 repeats RDMA_BYTES_REC as a self-check. */
#define BENCH_G4(X) X(RDMA_BYTES_REC) X(WDMA_BYTES_SENT) X(RDMA_TOTAL_LATENCY) \
  X(WDMA_TOTAL_LATENCY) X(RESERVATION_STATION_LD_COUNT) X(RESERVATION_STATION_ST_COUNT) \
  X(RESERVATION_STATION_EX_COUNT) X(RDMA_BYTES_REC)
#define BENCH_G5(X) X(RDMA_ACTIVE_CYCLE) X(WDMA_ACTIVE_CYCLE) X(RDMA_TL_WAIT_CYCLES) \
  X(WDMA_TL_WAIT_CYCLES) X(RDMA_TLB_WAIT_CYCLES) X(WDMA_TLB_WAIT_CYCLES) \
  X(DMA_TLB_MISS_CYCLE) X(DMA_TLB_TOTAL_REQ)
#define BENCH_G6(X) X(DMA_TLB_HIT_REQ) X(DMA_TLB_TOTAL_REQ) X(SCRATCHPAD_D_WAIT_CYCLE) \
  X(ACC_A_WAIT_CYCLE) X(ACC_B_WAIT_CYCLE) X(A_GARBAGE_CYCLES) X(B_GARBAGE_CYCLES) \
  X(D_GARBAGE_CYCLES)

#define BENCH_EV_CODE(e) e,
#define BENCH_EV_NAME(e) #e,
#define BENCH_NGROUPS 7

static const uint8_t bench_group_ev[BENCH_NGROUPS][8] = {
  {0, 0, 0, 0, 0, 0, 0, 0},
  {BENCH_G1(BENCH_EV_CODE)}, {BENCH_G2(BENCH_EV_CODE)}, {BENCH_G3(BENCH_EV_CODE)},
  {BENCH_G4(BENCH_EV_CODE)}, {BENCH_G5(BENCH_EV_CODE)}, {BENCH_G6(BENCH_EV_CODE)},
};
static const char *const bench_group_name[BENCH_NGROUPS][8] = {
  {"-", "-", "-", "-", "-", "-", "-", "-"},
  {BENCH_G1(BENCH_EV_NAME)}, {BENCH_G2(BENCH_EV_NAME)}, {BENCH_G3(BENCH_EV_NAME)},
  {BENCH_G4(BENCH_EV_NAME)}, {BENCH_G5(BENCH_EV_NAME)}, {BENCH_G6(BENCH_EV_NAME)},
};

/* counter_configure() treats codes above INCREMENTAL_COUNTERS as external. */
static void bench_check_groups(void) {
  for (int g = 1; g < BENCH_NGROUPS; g++) {
    const bool ext0 = bench_group_ev[g][0] > INCREMENTAL_COUNTERS;
    for (int s = 1; s < 8; s++)
      if ((bench_group_ev[g][s] > INCREMENTAL_COUNTERS) != ext0) {
        bench_msg("ERROR,counter group mixes incremental and external events");
        exit(2);
      }
  }
}

typedef struct {
  uint64_t cycles, instret;
  uint64_t time;    /* wall-clock ticks (CLINT mtime, timebase 50 kHz = 20 us) */
  uint32_t c[8];
} bench_sample_t;

/* Timestamp reads: the official headers' read_cycles() and gemmini_fence()
 * (no "memory" clobber), as in the reference (E16) measurements.  Their order
 * around the work is checked in the disassembly by tools/verify_build.sh. */
#define bench_rdcycle() read_cycles()
#define bench_fence() gemmini_fence()

static inline uint64_t bench_rdinstret(void) {
  uint64_t x;
  asm volatile("rdinstret %0" : "=r"(x));
  return x;
}

/* Wall clock, independent of the cycle counter: the CLINT's mtime.  Rocket
 * has no time CSR (CSR.scala maps only cycle/instret), so on Linux rdtime
 * traps and OpenSBI reads mtime for us (a few hundred cycles); bare-metal
 * runs in M-mode and reads mtime directly (CLINT at 0x0200_0000, mtime at
 * +0xBFF8, from the DTS).  bench_begin/bench_end read it outside the rdcycle
 * window, so the trap does not land in `cycles`. */
#define BENCH_CLINT_MTIME 0x0200BFF8UL
static inline uint64_t bench_rdtime(void) {
#ifdef BAREMETAL
  return *(volatile uint64_t *)BENCH_CLINT_MTIME;
#else
  uint64_t x;
  asm volatile("rdtime %0" : "=r"(x));
  return x;
#endif
}

static void bench_counters_config(int g) {
  if (g <= 0 || g >= BENCH_NGROUPS) return;
  for (int s = 0; s < 8; s++) counter_configure(s, bench_group_ev[g][s]);
}

/* Timed region: bench_begin() ... work ... bench_end().
 * bench_end() fences first, so Gemmini work issued inside is complete
 * (Rocket's fence waits until the RoCC unit is idle).
 * Nesting, outermost first: rdtime > rdinstret > rdcycle, so
 * each clock's read cost lands only in the clocks outside it. */
static inline void bench_begin(int g, bench_sample_t *s) {
  if (g > 0) counter_reset();
  s->time = bench_rdtime();       /* outside the rdcycle / rdinstret window */
  s->instret = bench_rdinstret();
  s->cycles = bench_rdcycle();
}

static inline void bench_end(int g, bench_sample_t *s) {
  bench_fence();
  const uint64_t c = bench_rdcycle();
  const uint64_t i = bench_rdinstret();
  const uint64_t t = bench_rdtime();
  s->cycles = c - s->cycles;
  s->instret = i - s->instret;
  s->time = t - s->time;
  if (g > 0) {
    counter_snapshot_take();
    for (int k = 0; k < 8; k++) s->c[k] = counter_read(k);
    counter_snapshot_reset();
  } else {
    for (int k = 0; k < 8; k++) s->c[k] = 0;
  }
}

/* ------------------------------------------------------------- CSV frame */

static int bench_n_pass, bench_n_fail, bench_n_skip, bench_n_rows;

static void bench_print_preamble(const char *bench) {
  bench_line_t l;
  bench_check_groups();
  bl_reset(&l);
  bl_str(&l, "CSVI");
  bl_cs(&l, bench); bl_cs(&l, BENCH_TABLE_NAME); bl_cs(&l, BENCH_ENV);
  bl_str(&l, ",DIM="); bl_u64(&l, DIM);
  bl_str(&l, ",BANK_NUM="); bl_u64(&l, BANK_NUM);
  bl_str(&l, ",BANK_ROWS="); bl_u64(&l, BANK_ROWS);
  bl_str(&l, ",ACC_ROWS="); bl_u64(&l, ACC_ROWS);
  bl_str(&l, ",MAX_BYTES="); bl_u64(&l, MAX_BYTES);
  bl_emit(&l);
  for (int g = 0; g < BENCH_NGROUPS; g++) {
    bl_str(&l, "CSVG,");
    bl_u64(&l, (uint64_t)g);
    for (int s = 0; s < 8; s++) bl_cs(&l, bench_group_name[g][s]);
    bl_emit(&l);
  }
}

/* Header: "CSVH,<bench>,table,env,idx,tag,<cols...>,group,rep,pass,cycles,instret,c0..c7" */
static void bench_print_header(const char *bench, const char *cols) {
  bench_line_t l;
  bl_reset(&l);
  bl_str(&l, "CSVH"); bl_cs(&l, bench);
  bl_str(&l, ",table,env,idx,tag,");
  bl_str(&l, cols);
  bl_str(&l, ",group,rep,pass,cycles,instret,c0,c1,c2,c3,c4,c5,c6,c7");
  bl_emit(&l);
}

static void bench_row_head(bench_line_t *l, const char *bench, int idx, const char *tag) {
  bl_reset(l);
  bl_str(l, "CSV"); bl_cs(l, bench); bl_cs(l, BENCH_TABLE_NAME); bl_cs(l, BENCH_ENV);
  bl_cu(l, (uint64_t)idx); bl_cs(l, tag ? tag : "-");
}

/* s == NULL: no measurement (skipped config). */
static void bench_row_tail(bench_line_t *l, int g, int rep, int pass, const bench_sample_t *s) {
  bl_ci(l, g); bl_ci(l, rep); bl_ci(l, pass);
  bl_cu(l, s ? s->cycles : 0); bl_cu(l, s ? s->instret : 0);
  for (int k = 0; k < 8; k++) bl_cu(l, s ? s->c[k] : 0);
  bl_emit(l);
  bench_n_rows++;
  if (pass == BENCH_PASS) bench_n_pass++;
  else if (pass == BENCH_FAIL) bench_n_fail++;
  else if (pass == BENCH_SKIPPED) bench_n_skip++;
}

/* ------------------------------------------------------- table iteration */
/* BENCH_GROUPS parsing: up to BENCH_NGROUPS distinct groups, in order. */
static int bench_env_groups(int *out) {
#ifdef BAREMETAL
  (void)out;
  return 0;
#else
  const char *v = getenv("BENCH_GROUPS");
  int n = 0;
  if (!v) return 0;
  for (const char *p = v; *p && n < BENCH_NGROUPS; p++)
    if (*p >= '0' && *p < '0' + BENCH_NGROUPS) out[n++] = *p - '0';
  return n;
#endif
}

/* "<base>_g<g>": an existing trailing _g<digits> is replaced. */
static const char *bench_group_tag(const char *tag, int g) {
  static char buf[96];
  size_t n = strlen(tag ? tag : "-");
  if (n > sizeof(buf) - 8) n = sizeof(buf) - 8;
  memcpy(buf, tag ? tag : "-", n);
  size_t k = n;
  while (k > 0 && buf[k - 1] >= '0' && buf[k - 1] <= '9') k--;
  if (k < n && k >= 2 && buf[k - 1] == 'g' && buf[k - 2] == '_') n = k - 2;
  buf[n++] = '_'; buf[n++] = 'g'; buf[n++] = (char)('0' + g); buf[n] = 0;
  return buf;
}

/* Same workload: tags equal once a trailing "_g<digits>" is dropped. */
static size_t bench_base_len(const char *t) {
  size_t n = strlen(t), k = n;
  while (k > 0 && t[k - 1] >= '0' && t[k - 1] <= '9') k--;
  return (k < n && k >= 2 && t[k - 1] == 'g' && t[k - 2] == '_') ? k - 2 : n;
}
static bool bench_same_base(const char *a, const char *b) {
  a = a ? a : "-"; b = b ? b : "-";
  const size_t n = bench_base_len(a);
  return n == bench_base_len(b) && strncmp(a, b, n) == 0;
}

/* Run a driver table, applying BENCH_GROUPS / BENCH_REPS (Linux).  cfg_t must
 * have tag, group, reps and check fields; RUN(idx, const cfg_t *).
 * With BENCH_GROUPS, a workload is led by its group-0 row, or by its first
 * row when it has none. */
#define BENCH_RUN_TABLE(cfg_t, TAB, N, RUN) do {                              \
    int gl_[BENCH_NGROUPS];                                                    \
    const int ng_ = bench_env_groups(gl_);                                     \
    int reps_ = bench_env_int("BENCH_REPS", 0);                                \
    if (reps_ > 255) reps_ = 255;                                              \
    for (size_t i_ = 0; i_ < (size_t)(N); i_++) {                              \
      if (ng_ == 0) {                                                          \
        cfg_t c_ = (TAB)[i_];                                                  \
        if (reps_ > 0) c_.reps = (uint8_t)reps_;                               \
        RUN((int)i_, &c_);                                                     \
        continue;                                                              \
      }                                                                        \
      if ((TAB)[i_].group != 0) {                                              \
        bool lead_ = true;                                                     \
        for (size_t j_ = 0; j_ < (size_t)(N) && lead_; j_++)                  \
          if (j_ != i_ && bench_same_base((TAB)[j_].tag, (TAB)[i_].tag) &&     \
              ((TAB)[j_].group == 0 || j_ < i_))                               \
            lead_ = false;                                                     \
        if (!lead_) continue;                                                  \
      }                                                                        \
      for (int k_ = 0; k_ < ng_; k_++) {                                       \
        cfg_t c_ = (TAB)[i_];                                                  \
        c_.group = (uint8_t)gl_[k_];                                           \
        if (gl_[k_] != 0) c_.check = 0;                                        \
        if (reps_ > 0) c_.reps = (uint8_t)reps_;                               \
        c_.tag = bench_group_tag((TAB)[i_].tag, gl_[k_]);                      \
        RUN((int)i_, &c_);                                                     \
      }                                                                        \
    }                                                                          \
  } while (0)

/* Returns the process exit code: 1 if any checked run failed, else 0. */
static int bench_finish(const char *bench) {
  bench_line_t l;
  bl_reset(&l);
  bl_str(&l, "CSVS"); bl_cs(&l, bench); bl_cs(&l, BENCH_TABLE_NAME); bl_cs(&l, BENCH_ENV);
  bl_str(&l, ",rows="); bl_u64(&l, (uint64_t)bench_n_rows);
  bl_str(&l, ",pass="); bl_u64(&l, (uint64_t)bench_n_pass);
  bl_str(&l, ",fail="); bl_u64(&l, (uint64_t)bench_n_fail);
  bl_str(&l, ",skip="); bl_u64(&l, (uint64_t)bench_n_skip);
  bl_emit(&l);
  return bench_n_fail ? 1 : 0;
}

#endif /* BENCH_COMMON_H */

