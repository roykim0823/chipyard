/* gemm_bench.c - GEMM driver for the VCU118 Gemmini profiling.
 *
 * C = A * B: int8 inputs in {-1,0,1}, int32 accumulation, int8 output, no
 * bias.  One timed call of the official library entry point, with the same
 * arguments as bareMetalC/tiled_matmul_ws.c (strides = row lengths, identity
 * scales, no activation):
 *
 *   ws   tiled_matmul_auto(..., WS)  -> tiled_matmul_outer -> gemmini_loop_ws
 *        (LoopMatmul), the path of the official benchmarks
 *   cpu  tiled_matmul_auto(..., CPU) -> matmul_cpu (4x4 register blocking),
 *        the library's CPU-only path
 *
 * Columns (before the common group,rep,pass,cycles,instret,c0..c7):
 *   I,J,K,df            the call
 *   tI,tJ,tK            tile tiled_matmul_auto() chose, in DIM-blocks (ws;
 *                       0 for cpu).  gemm_auto_tile() mirrors the choice.
 *   first_issue_cycles  cycles from the start of the timed region until just
 *                       before the first RoCC command (config_ex), taken by
 *                       GEMMINI_HOOK_FIRST_ISSUE in gemmini.h's
 *                       tiled_matmul_outer (needs the hook patch, see
 *                       Makefile `setup`).  cycles minus it is the Gemmini
 *                       span: first command handed over .. fence passed.
 *                       0 for cpu.
 *   time_ticks          wall clock over the timed region in CLINT mtime ticks
 *                       (50 kHz, 20 us = 1,000 cycles at 50 MHz); its window
 *                       encloses the cycles window.
 *
 * Usage
 *   bare-metal: runs GEMM_TABLE from tables/<BENCH_TABLE>.h
 *   Linux:      the same with no arguments, or one config from argv:
 *     gemm_bench-linux I J K {ws|cpu} group reps check [tag]
 *
 * Per config: inputs are generated (seeded by I,J,K), then `reps` timed runs.
 * Rep 0 is the first run after gemmini_flush(): cold Gemmini TLB, inputs just
 * written by the CPU.  With check=1 the output is compared with a naive CPU
 * result (computed outside the timed region) after rep 0 and after the last
 * rep; other reps report pass=-1.  Counter groups apply to ws only (cpu runs
 * are group 0).
 *
 * BENCH_GEMM_NOP=1 (bench_flags.h) leaves the timed region empty, for
 * `time ./gemm_bench-linux ...` runs that measure the program time outside it.
 */
#define BENCH_GEMM 1
#include <stdint.h>
#include "bench_flags.h"
/* first_issue_cycles: rdcycle just before the first RoCC command.  gemmini.h
 * runs this hook in tiled_matmul_outer; it is defined before gemmini.h is
 * included (through bench_common.h), which leaves it a no-op otherwise. */
static uint64_t gemm_issue_first;
#define GEMMINI_HOOK_FIRST_ISSUE() do {                     \
    uint64_t t_;                                            \
    asm volatile("rdcycle %0" : "=r"(t_) :: "memory");      \
    gemm_issue_first = t_;                                  \
  } while (0)
#include "bench_common.h"

enum { DF_WS = 0, DF_CPU, DF_N };
static const char *const df_name[DF_N] = {"ws", "cpu"};

typedef struct {
  const char *tag;
  uint16_t I, J, K;
  uint8_t df;
  uint8_t group;       /* counter group (ws only; cpu runs use 0) */
  uint8_t reps;
  uint8_t check;
} gemm_cfg_t;

#define GEMM(tag, I, J, K, df, g, reps, chk) { tag, I, J, K, df, g, reps, chk }

#include BENCH_TABLE_FILE
#ifdef HAVE_GEMM_TABLE
#define GEMM_TABLE_N (sizeof(GEMM_TABLE) / sizeof(GEMM_TABLE[0]))
#else
static const gemm_cfg_t GEMM_TABLE[1];
#define GEMM_TABLE_N 0
#endif

/* Code-generation pin.  The reference (E16) build also had a direct
 * tiled_matmul() call (explicit tiles), so gcc kept tiled_matmul out of line
 * as a constant-propagated clone shared by both calls.  With only the
 * tiled_matmul_auto() call, gcc inlines it into gemm_run and allocates
 * registers differently (matmul_cpu's inner loop: 51 instead of 53
 * instructions per 16 MACs), and CPU-only cycles would no longer match the
 * reference results.  gemm_run therefore keeps that second call behind this
 * flag, which is always 0: the call is never taken, and it would run the
 * same tile tiled_matmul_auto() picks anyway.  The flag also keeps OS in the
 * possible `type` values, as the reference table had OS rows; without it gcc
 * specialises the clone differently.  Result: tiled_matmul.constprop.0
 * (matmul_cpu's loops included) has the reference build's instruction
 * sequence; only PC-relative offsets differ.  The timed region in gemm_run
 * itself is shorter (no mode dispatch), a few instructions before the call. */
static volatile uint8_t gemm_codegen_pin;

static size_t pad_blocks(size_t d) { return d / DIM + (d % DIM != 0); }

/* Mirror of tiled_matmul_auto()'s tile choice (include/gemmini.h,
 * tiled_matmul_auto, non-LAYERNORM/SOFTMAX case, double-buffered for WS), so
 * that every row reports the tile that actually ran.  Outside the timed
 * region.  (Names avoid the db_* macros that gemmini.h leaves defined.) */
static void gemm_auto_tile(size_t dim_I, size_t dim_J, size_t dim_K,
                           size_t *ptI, size_t *ptJ, size_t *ptK) {
  const size_t s_rows = BANK_NUM * BANK_ROWS / 2;
  const size_t d_max_ij = (size_t)sqrt((ACC_ROWS / 2) / DIM);
  const size_t d_max_k = ((s_rows / 2) / DIM) / d_max_ij;
  const size_t Ib = pad_blocks(dim_I), Jb = pad_blocks(dim_J), Kb = pad_blocks(dim_K);
  const size_t max_spad_rows = BANK_NUM * BANK_ROWS / 2;
  const size_t max_acc_rows = ACC_ROWS / 2;
  size_t tI = Ib < d_max_ij ? Ib : d_max_ij;
  size_t tJ = Jb < d_max_ij ? Jb : d_max_ij;
  size_t tK = Kb < d_max_k ? Kb : d_max_k;
#define SPAD_ROWS(i, j, k) (((i) * (k) + (k) * (j)) * DIM)
#define ACC_ROWS_USED(i, j) ((i) * (j) * DIM)
  while (true) {
    bool inc = false;
    if (SPAD_ROWS(tI, tJ + 1, tK) <= max_spad_rows && ACC_ROWS_USED(tI, tJ + 1) <= max_acc_rows &&
        (tJ + 1) <= Jb) { tJ++; inc = true; }
    if (SPAD_ROWS(tI + 1, tJ, tK) <= max_spad_rows && ACC_ROWS_USED(tI + 1, tJ) <= max_acc_rows &&
        (tI + 1) <= Ib) { tI++; inc = true; }
    if (SPAD_ROWS(tI, tJ, tK + 1) <= max_spad_rows && (tK + 1) <= Kb) { tK++; inc = true; }
    if (!inc) break;
  }
#undef SPAD_ROWS
#undef ACC_ROWS_USED
  *ptI = tI; *ptJ = tJ; *ptK = tK;
}

static inline elem_t sat8(acc_t x) {
  return x > elem_t_max ? elem_t_max : (x < elem_t_min ? elem_t_min : (elem_t)x);
}

/* Gold result for the check (never timed). */
static void gemm_naive(size_t I, size_t J, size_t K, const elem_t *A, const elem_t *B, elem_t *C) {
  for (size_t i = 0; i < I; i++)
    for (size_t j = 0; j < J; j++) {
      acc_t s = 0;
      for (size_t k = 0; k < K; k++) s += (acc_t)A[i * K + k] * B[k * J + j];
      C[i * J + j] = sat8(s);
    }
}

static size_t gemm_bytes(const gemm_cfg_t *c) {
  const size_t I = c->I, J = c->J, K = c->K;
  return I * K + K * J + 2 * I * J + 4 * BENCH_ALLOC_SLACK;
}

#define GEMM_COLS "I,J,K,df,tI,tJ,tK,first_issue_cycles,time_ticks"

static void gemm_head(bench_line_t *l, int idx, const gemm_cfg_t *c,
                      size_t tI, size_t tJ, size_t tK, uint64_t first, uint64_t ticks) {
  bench_row_head(l, "gemm", idx, c->tag);
  bl_cu(l, c->I); bl_cu(l, c->J); bl_cu(l, c->K);
  bl_cs(l, c->df < DF_N ? df_name[c->df] : "?");
  bl_cu(l, tI); bl_cu(l, tJ); bl_cu(l, tK);
  bl_cu(l, first); bl_cu(l, ticks);
}

static void gemm_run(int idx, const gemm_cfg_t *c) {
  const size_t I = c->I, J = c->J, K = c->K;
  const bool gem = c->df == DF_WS;
  /* OS is never selected (gemm_codegen_pin is 0); it keeps the type range of the
   * reference build, whose table also had OS rows, see gemm_codegen_pin. */
  const enum tiled_matmul_type_t type = gemm_codegen_pin ? OS : (gem ? WS : CPU);
  size_t tI = 0, tJ = 0, tK = 0;
  bench_line_t l;

  const bool ok = I && J && K && c->df < DF_N && c->reps > 0 && c->group < BENCH_NGROUPS;
  if (!ok) {
    gemm_head(&l, idx, c, 0, 0, 0, 0, 0);
    bench_row_tail(&l, c->group, 0, BENCH_SKIPPED, NULL);
    return;
  }
  if (gem) gemm_auto_tile(I, J, K, &tI, &tJ, &tK);
  const int g = gem ? c->group : 0;
  const bool check = c->check;

  bench_mem_reset();
  elem_t *A = (elem_t *)bench_alloc(I * K);
  elem_t *B = (elem_t *)bench_alloc(K * J);
  elem_t *C = (elem_t *)bench_alloc(I * J);
  elem_t *G = check ? (elem_t *)bench_alloc(I * J) : NULL;

  bench_srand(0x9E3779B9u ^ (uint32_t)(I * 73856093u) ^ (uint32_t)(J * 19349663u) ^
              (uint32_t)(K * 83492791u));
  for (size_t x = 0; x < I * K; x++) A[x] = bench_rand_elem();
  for (size_t x = 0; x < K * J; x++) B[x] = bench_rand_elem();
  if (check) {
    gemm_naive(I, J, K, A, B, G);
    memset(C, 0x55, I * J);  /* an unwritten output cannot pass */
  }

  gemmini_flush(0);
  bench_counters_config(g);
  const bool pin = gemm_codegen_pin;  /* always 0, see gemm_codegen_pin */

  for (int rep = 0; rep < c->reps; rep++) {
    bench_sample_t s;
    bench_begin(g, &s);
    const uint64_t t_start = s.cycles;  /* bench_end() turns s.cycles into a difference */
    gemm_issue_first = 0;
#if BENCH_GEMM_NOP
    /* No work: keep A, B, C live so their setup is not optimised away. */
    asm volatile("" :: "r"(A), "r"(B), "r"(C) : "memory");
    (void)type; (void)pin;
#else
    if (!pin) {
      tiled_matmul_auto(I, J, K, A, B, NULL, C, K, J, J, J,
                        MVIN_SCALE_IDENTITY, MVIN_SCALE_IDENTITY, MVIN_SCALE_IDENTITY,
                        NO_ACTIVATION, ACC_SCALE_IDENTITY, 0, false,
                        false, false, false, false, 0, type);
    } else {
      tiled_matmul(I, J, K, A, B, NULL, C, K, J, J, J,
                   MVIN_SCALE_IDENTITY, MVIN_SCALE_IDENTITY, MVIN_SCALE_IDENTITY,
                   NO_ACTIVATION, ACC_SCALE_IDENTITY, 0, false,
                   tI, tJ, tK, false, false, false, false, 0, type);
    }
#endif
    bench_end(g, &s);

    int pass = BENCH_UNCHECKED;
    if (check && (rep == 0 || rep == c->reps - 1))
      pass = bench_equal(C, G, I * J) ? BENCH_PASS : BENCH_FAIL;
    gemm_head(&l, idx, c, tI, tJ, tK, gemm_issue_first ? gemm_issue_first - t_start : 0, s.time);
    bench_row_tail(&l, g, rep, pass, &s);
  }
}

#ifndef BAREMETAL
static int parse_df(const char *s) {
  for (int d = 0; d < DF_N; d++)
    if (strcmp(s, df_name[d]) == 0) return d;
  return -1;
}
#endif

int main(int argc, char **argv) {
  gemm_cfg_t one;
  const gemm_cfg_t *tab = GEMM_TABLE;
  size_t n = GEMM_TABLE_N;

#ifndef BAREMETAL
  if (argc > 1) {
    if (argc < 8) {
      fprintf(stderr, "usage: %s I J K {ws|cpu} group reps check [tag]\n", argv[0]);
      return 2;
    }
    const int df = parse_df(argv[4]);
    if (df < 0) {
      fprintf(stderr, "unknown dataflow '%s' (ws or cpu)\n", argv[4]);
      return 2;
    }
    one.tag = argc > 8 ? argv[8] : "argv";
    one.I = (uint16_t)atoi(argv[1]); one.J = (uint16_t)atoi(argv[2]); one.K = (uint16_t)atoi(argv[3]);
    one.df = (uint8_t)df;
    one.group = (uint8_t)atoi(argv[5]); one.reps = (uint8_t)atoi(argv[6]); one.check = (uint8_t)atoi(argv[7]);
    tab = &one;
    n = 1;
  }
#else
  (void)argc; (void)argv; (void)one;
#endif

  size_t need = 0;
  for (size_t i = 0; i < n; i++)
    if (gemm_bytes(&tab[i]) > need) need = gemm_bytes(&tab[i]);
  bench_mem_init(need);

  bench_print_preamble("gemm");
  bench_print_header("gemm", GEMM_COLS);
  BENCH_RUN_TABLE(gemm_cfg_t, tab, n, gemm_run);
  return bench_finish("gemm");
}
