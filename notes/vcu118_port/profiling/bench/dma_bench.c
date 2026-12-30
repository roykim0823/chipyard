/* dma_bench.c - Gemmini DMA microbenchmark for the VCU118 profiling.
 *
 * Rocket issues a stream of single mvin or mvout commands
 * (gemmini_extended_mvin / gemmini_extended_mvout) and the whole stream is
 * timed.  These are the commands the matmul path moves data with, but there
 * LoopMatmul generates them (up to 4 blocks of DIM columns per mvin); here
 * Rocket issues each one, so the rate also includes Rocket's issue cost.  A
 * microbenchmark of the DMA engine, not of a library call.
 *
 *   mvin_sp    DRAM -> scratchpad, int8      (A/B loads)   cols <= 64
 *   mvin_acc   DRAM -> accumulator, int32    (bias loads)  cols <= 16
 *   mvout_acc  accumulator -> DRAM, int8     (C stores)    cols <= 64
 *
 * One command moves `rows` (1..DIM) rows of `cols` elements; rows are
 * `stride` bytes apart in DRAM (0 = dense).  Commands walk through a DRAM
 * window of `footprint` bytes (0 = no reuse) and wrap, so footprint <= 512 KiB
 * keeps the stream in L2 after rep 0 and a larger one streams from DDR.
 * Commands rotate through scratchpad/accumulator slots in the same way.
 *
 * check=1 (rep 0 only): the last command's data is read back and compared.
 *
 * Columns: mode,cols,rows,stride,footprint (the stream), ncmds, bytes (payload),
 * time_ticks (wall clock over the timed region in CLINT mtime ticks, 50 kHz).
 *
 * Usage: bare-metal runs DMA_TABLE from tables/<BENCH_TABLE>.h.  Linux: the
 * same, or one config from argv:
 *   dma_bench-linux {mvin_sp|mvin_acc|mvout_acc} cols rows stride footprint total group reps check [tag]
 */
#define BENCH_DMA 1
#include "bench_common.h"

enum { DMA_MVIN_SP = 0, DMA_MVIN_ACC, DMA_MVOUT_ACC, DMA_N };
static const char *const dma_mode_name[DMA_N] = {"mvin_sp", "mvin_acc", "mvout_acc"};

typedef struct {
  const char *tag;
  uint8_t mode;
  uint8_t cols, rows;
  uint32_t stride;     /* bytes between rows in DRAM; 0 = dense */
  uint32_t footprint;  /* DRAM window in bytes; 0 = whole stream, no reuse */
  uint32_t total;      /* payload bytes to move */
  uint8_t group, reps, check;
} dma_cfg_t;

#define DMA(tag, mode, cols, rows, stride, fp, total, g, reps, chk) \
  { tag, mode, cols, rows, stride, fp, total, g, reps, chk }

#include BENCH_TABLE_FILE
#ifdef HAVE_DMA_TABLE
#define DMA_TABLE_N (sizeof(DMA_TABLE) / sizeof(DMA_TABLE[0]))
#else
static const dma_cfg_t DMA_TABLE[1];
#define DMA_TABLE_N 0
#endif

#define ACC_BIT (1u << 31)

typedef struct {
  size_t esz, row_bytes, stride, span, ncmds, regions, footprint, blocks, slots, payload;
} dma_plan_t;

static bool dma_plan(const dma_cfg_t *c, dma_plan_t *p) {
  if (c->mode >= DMA_N || c->rows < 1 || c->rows > DIM || c->cols < 1) return false;
  if (c->reps < 1 || c->group >= BENCH_NGROUPS) return false;
  const size_t max_cols = c->mode == DMA_MVIN_ACC ? MAX_BLOCK_LEN_ACC * DIM : MAX_BLOCK_LEN * DIM;
  if (c->cols > max_cols) return false;
  p->esz = c->mode == DMA_MVIN_ACC ? sizeof(acc_t) : sizeof(elem_t);
  p->row_bytes = c->cols * p->esz;
  p->stride = c->stride ? c->stride : p->row_bytes;
  if (p->stride < p->row_bytes) return false;
  p->span = (size_t)c->rows * p->stride;
  const size_t cmd_bytes = (size_t)c->rows * p->row_bytes;
  p->ncmds = c->total / cmd_bytes;
  if (p->ncmds == 0) p->ncmds = 1;
  p->payload = p->ncmds * cmd_bytes;
  p->regions = c->footprint ? c->footprint / p->span : p->ncmds;
  if (p->regions == 0) p->regions = 1;
  if (p->regions > p->ncmds) p->regions = p->ncmds;
  p->footprint = p->regions * p->span;
  p->blocks = (c->cols + DIM - 1) / DIM;
  const size_t local_rows = c->mode == DMA_MVIN_SP ? BANK_NUM * BANK_ROWS : ACC_ROWS;
  p->slots = local_rows / (p->blocks * DIM);
  return p->slots > 0;
}

static inline uint32_t dma_local(const dma_cfg_t *c, const dma_plan_t *p, size_t n) {
  const uint32_t row = (uint32_t)((n % p->slots) * p->blocks * DIM);
  return c->mode == DMA_MVIN_SP ? row : (ACC_BIT | row);
}

static size_t dma_bytes(const dma_cfg_t *c) {
  dma_plan_t p;
  if (!dma_plan(c, &p)) return 0;
  /* DRAM window + check scratch + accumulator staging for mvout_acc */
  return p.footprint + DIM * DIM * MAX_BLOCK_LEN * sizeof(acc_t) +
         p.slots * p.blocks * DIM * DIM * sizeof(acc_t) + 4 * BENCH_ALLOC_SLACK;
}

/* time_ticks: wall clock over the timed region in CLINT mtime ticks (50 kHz,
 * 20 us), read outside the cycles window, as gemm_bench's column. */
#define DMA_COLS "mode,cols,rows,stride,footprint,ncmds,bytes,time_ticks"

static void dma_head(bench_line_t *l, int idx, const dma_cfg_t *c, const dma_plan_t *p,
                     uint64_t ticks) {
  bench_row_head(l, "dma", idx, c->tag);
  bl_cs(l, c->mode < DMA_N ? dma_mode_name[c->mode] : "?");
  bl_cu(l, c->cols); bl_cu(l, c->rows);
  bl_cu(l, p ? p->stride : c->stride); bl_cu(l, p ? p->footprint : c->footprint);
  bl_cu(l, p ? p->ncmds : 0); bl_cu(l, p ? p->payload : 0);
  bl_cu(l, ticks);
}

static void dma_run(int idx, const dma_cfg_t *c) {
  dma_plan_t p;
  bench_line_t l;
  if (!dma_plan(c, &p)) {
    dma_head(&l, idx, c, NULL, 0);
    bench_row_tail(&l, c->group, 0, BENCH_SKIPPED, NULL);
    return;
  }
  const int g = c->group;

  bench_mem_reset();
  uint8_t *win = (uint8_t *)bench_alloc(p.footprint);
  uint8_t *scratch = (uint8_t *)bench_alloc(DIM * DIM * MAX_BLOCK_LEN * sizeof(acc_t));
  acc_t *stage = NULL;

  bench_srand(0x51ED270Bu ^ (uint32_t)(idx * 2654435761u));
  if (c->mode == DMA_MVIN_ACC) {
    acc_t *w = (acc_t *)win;
    for (size_t x = 0; x < p.footprint / sizeof(acc_t); x++) w[x] = (acc_t)(bench_rand() % 201) - 100;
  } else {
    for (size_t x = 0; x < p.footprint; x++) win[x] = (uint8_t)((int)(bench_rand() % 201) - 100);
  }

  gemmini_flush(0);

  if (c->mode == DMA_MVOUT_ACC) {
    /* Fill every accumulator slot with known small values (untimed). */
    const size_t stage_rows = p.slots * p.blocks * DIM;
    stage = (acc_t *)bench_alloc(stage_rows * DIM * sizeof(acc_t));
    for (size_t x = 0; x < stage_rows * DIM; x++) stage[x] = (acc_t)(bench_rand() % 201) - 100;
    gemmini_extended3_config_ld(DIM * sizeof(acc_t), MVIN_SCALE_IDENTITY, false, 0);
    for (size_t r = 0; r < stage_rows; r += DIM) {
      gemmini_extended_mvin(stage + r * DIM, ACC_BIT | (uint32_t)r, DIM, DIM);
    }
    gemmini_fence();
  }

  bench_counters_config(g);
  for (int rep = 0; rep < c->reps; rep++) {
    /* Gemmini command macros expand to "{...};": always brace them. */
    if (c->mode == DMA_MVOUT_ACC) {
      gemmini_extended_config_st(p.stride, NO_ACTIVATION, ACC_SCALE_IDENTITY);
    } else {
      gemmini_extended3_config_ld(p.stride, MVIN_SCALE_IDENTITY, false, 0);
    }
    gemmini_fence();

    /* The DRAM region and the local slot of command n are (n % regions) and
     * (n % slots), kept as wrap counters: a remu in this loop costs ~60
     * cycles on Rocket whenever its quotient is 0 (divider early-out,
     * Multiplier.scala:150-156), i.e. for every command of a first pass,
     * which made the loop, not the DMA, the bottleneck (README, E11). */
    const uint32_t slot_step = (uint32_t)(p.blocks * DIM);
    const uint32_t slot_end = (uint32_t)(p.slots * p.blocks * DIM);
    const uint32_t local_base = c->mode == DMA_MVIN_SP ? 0u : ACC_BIT;
    uint8_t *const win_end = win + p.regions * p.span;
    bench_sample_t s;
    bench_begin(g, &s);
    {
      uint8_t *dram = win;
      uint32_t row = 0;
      if (c->mode == DMA_MVOUT_ACC) {
        for (size_t n = 0; n < p.ncmds; n++) {
          gemmini_extended_mvout(dram, local_base | row, c->cols, c->rows);
          dram += p.span; if (dram == win_end) dram = win;
          row += slot_step; if (row == slot_end) row = 0;
        }
      } else {
        for (size_t n = 0; n < p.ncmds; n++) {
          gemmini_extended_mvin(dram, local_base | row, c->cols, c->rows);
          dram += p.span; if (dram == win_end) dram = win;
          row += slot_step; if (row == slot_end) row = 0;
        }
      }
    }
    bench_end(g, &s);

    int pass = BENCH_UNCHECKED;
    if (c->check && rep == 0) {
      /* Compare the first block (up to DIM columns) of one timed command:
       *   mvout_acc: the last command (its DRAM region is not rewritten).
       *   mvin_*:    the last command that used local slot 0.  Reading it back
       *              needs an mvout from that slot; spike's model indexes its
       *              1024-row accumulator array even for scratchpad mvouts, so
       *              slot 0 keeps the check runnable on spike too. */
      const size_t n = c->mode == DMA_MVOUT_ACC ? p.ncmds - 1
                                                : ((p.ncmds - 1) / p.slots) * p.slots;
      const uint8_t *dram = win + (n % p.regions) * p.span;
      const uint32_t local = dma_local(c, &p, n);
      const size_t ccols = c->cols < DIM ? c->cols : DIM;
      bool ok = true;
      if (c->mode == DMA_MVOUT_ACC) {
        const size_t slot_row = (n % p.slots) * p.blocks * DIM;
        for (size_t r = 0; r < c->rows && ok; r++)
          for (size_t col = 0; col < (size_t)c->cols && ok; col++) {
            const size_t b = col / DIM, w = col % DIM;
            const acc_t v = stage[(slot_row + b * DIM + r) * DIM + w];
            ok = (elem_t)dram[r * p.stride + col] == (elem_t)v;
          }
      } else {
        /* mvout the block back: from the scratchpad as int8, from the
         * accumulator as int8 (values are within int8, so no clamping). */
        gemmini_extended_config_st(DIM, NO_ACTIVATION, ACC_SCALE_IDENTITY);
        gemmini_extended_mvout(scratch, local, ccols, c->rows);
        gemmini_fence();
        for (size_t r = 0; r < c->rows && ok; r++)
          for (size_t col = 0; col < ccols && ok; col++) {
            const elem_t got = (elem_t)scratch[r * DIM + col];
            const elem_t want = c->mode == DMA_MVIN_ACC
                ? (elem_t)((const acc_t *)(dram + r * p.stride))[col]
                : (elem_t)dram[r * p.stride + col];
            ok = got == want;
          }
      }
      pass = ok ? BENCH_PASS : BENCH_FAIL;
    }
    dma_head(&l, idx, c, &p, s.time);
    bench_row_tail(&l, g, rep, pass, &s);
  }
}

#ifndef BAREMETAL
static int parse_mode(const char *s) {
  for (int m = 0; m < DMA_N; m++)
    if (strcmp(s, dma_mode_name[m]) == 0) return m;
  return -1;
}
#endif

int main(int argc, char **argv) {
  dma_cfg_t one;
  const dma_cfg_t *tab = DMA_TABLE;
  size_t n = DMA_TABLE_N;

#ifndef BAREMETAL
  if (argc > 1) {
    if (argc < 10) {
      fprintf(stderr, "usage: %s {mvin_sp|mvin_acc|mvout_acc} cols rows stride footprint total group reps check [tag]\n", argv[0]);
      return 2;
    }
    const int m = parse_mode(argv[1]);
    if (m < 0) {
      fprintf(stderr, "unknown mode '%s'\n", argv[1]);
      return 2;
    }
    one.tag = argc > 10 ? argv[10] : "argv";
    one.mode = (uint8_t)m;
    one.cols = (uint8_t)atoi(argv[2]); one.rows = (uint8_t)atoi(argv[3]);
    one.stride = (uint32_t)strtoul(argv[4], 0, 0); one.footprint = (uint32_t)strtoul(argv[5], 0, 0);
    one.total = (uint32_t)strtoul(argv[6], 0, 0);
    one.group = (uint8_t)atoi(argv[7]); one.reps = (uint8_t)atoi(argv[8]); one.check = (uint8_t)atoi(argv[9]);
    tab = &one;
    n = 1;
  }
#else
  (void)argc; (void)argv; (void)one;
#endif

  size_t need = 0;
  for (size_t i = 0; i < n; i++)
    if (dma_bytes(&tab[i]) > need) need = dma_bytes(&tab[i]);
  bench_mem_init(need);

  bench_print_preamble("dma");
  bench_print_header("dma", DMA_COLS);
  BENCH_RUN_TABLE(dma_cfg_t, tab, n, dma_run);
  return bench_finish("dma");
}
