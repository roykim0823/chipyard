/* release - the shared measurement set: GEMM (E16 sizes), vision-model conv
 * kernels (E15 + E14 shapes) and a DMA sweep (subset of E4).
 *
 * Every workload has a group-0 row (timing: cycles, instret, time_ticks;
 * the checked one where it has a check) and a group-1 row (MAIN_* x7 +
 * LOOP_MATMUL_ACTIVE_CYCLES, unchecked).  Bare-metal runs exactly these rows.
 * On Linux, BENCH_GROUPS=0,1 (run_linux.sh's default) gives the same rows;
 * any other group list (0-6, see bench_common.h) runs each workload once per
 * listed group with no rebuild, and BENCH_REPS=21 overrides the reps below.
 *
 * CPU baseline: not in the table (about 23 min on Linux at 21 reps, 512^3
 * alone about 9 min).  tools/run_linux_cpu.sh release runs it, one
 * invocation per size from argv:
 *   gemm_bench-linux N N N cpu 0 21 1 cpuN
 *
 * Checks: gemm ws g0 rows check every size against the naive CPU result
 * (rep 0 and the last rep).  conv checks only the small *_chk rows (one per
 * kind and path); the network-size rows are unchecked, their CPU gold takes
 * minutes.  dma g0 rows check the transferred data.
 *
 * Columns:
 *   GEMM(tag, I, J, K, df, group, reps, check)
 *   CONV_DWC(tag, batch, dim, ch, kernel, stride, padding, group, reps, check)
 *   CONV_STC(tag, batch, dim, in_ch, out_ch, kernel, stride, padding, group, reps, check)
 *   CONV_STP(tag, batch, dim, in_ch, out_ch, kernel, stride, padding,
 *            pool_size, pool_stride, pool_padding, group, reps, check)
 *   CONV_DSC(tag, batch, dim, in_ch, out_ch, group, reps, check)
 *   CONV_RAC(tag, batch, dim, ch, group, reps, check)
 *   DMA(tag, mode, cols, rows, stride, footprint, total, group, reps, check)
 */

/* ------------------------------------------------------------------ GEMM
 * Square N^3, ws = tiled_matmul_auto(WS), the library path (LoopMatmul).
 * Same sizes and reps as E16. */
#ifdef BENCH_GEMM
#define HAVE_GEMM_TABLE 1
#define REL_WS(n) GEMM("ws" #n "_g0", n, n, n, DF_WS, 0, 10, 1), \
                  GEMM("ws" #n "_g1", n, n, n, DF_WS, 1, 10, 0)
static const gemm_cfg_t GEMM_TABLE[] = {
  REL_WS(16),  REL_WS(32),  REL_WS(48),  REL_WS(64),  REL_WS(96),  REL_WS(128),
  REL_WS(192), REL_WS(256), REL_WS(320), REL_WS(384), REL_WS(448), REL_WS(512),
};
#undef REL_WS
#endif

/* ------------------------------------------------------------------ CONV
 * Shapes of imagenet/resnet50_params.h and mobilenet_params.h, batch 4:
 *   st  tiled_conv_auto        LOOP_CONV_WS
 *   ds  tiled_conv_downsample  tiled_matmul_auto per batch and output row (LoopMatmul)
 *   ra  tiled_resadd_auto      sp_tiled_resadd -> gemmini_loop_ws(is_resadd)
 *   dw  tiled_conv_dw_auto     LOOP_CONV_WS, depthwise (3x3, padding 1)
 * Same shapes and reps as E15 / E14. */
#ifdef BENCH_CONV
#define HAVE_CONV_TABLE 1
#define REL_G01(mk, tag, ...) mk(tag "_g0", __VA_ARGS__, 0, 3, 0), \
                              mk(tag "_g1", __VA_ARGS__, 1, 3, 0)
static const conv_cfg_t CONV_TABLE[] = {
  /* correctness, small shapes, checked against the CPU */
  CONV_STC("st_chk_g0",     1, 14,  64,  64, 3, 1, 1,          0, 2, 1),
  CONV_STC("st_s2_chk_g0",  1, 28,  32,  32, 3, 2, 1,          0, 2, 1),
  CONV_STP("st_pool_chk_g0",1, 56,   3,  64, 7, 2, 3, 3, 2, 1, 0, 2, 1),
  CONV_DSC("ds_chk_g0",     1, 14, 256, 256,                   0, 2, 1),
  CONV_RAC("ra_chk_g0",     1, 14, 256,                        0, 2, 1),
  CONV_DWC("dw_chk_g0",     1, 14,  32,      3, 1, 1,          0, 2, 1),
  /* st: ResNet50 conv_1 (7x7 s2 + 3x3 pool), MobileNet conv_1, ResNet50 3x3 */
  REL_G01(CONV_STP, "r_conv1",  4, 224,   3,  64, 7, 2, 3, 3, 2, 1),
  REL_G01(CONV_STC, "m_conv1",  4, 224,   3,  32, 3, 2, 1),
  REL_G01(CONV_STC, "r_conv3",  4,  56,  64,  64, 3, 1, 1),
  REL_G01(CONV_STC, "r_conv13", 4,  56, 128, 128, 3, 2, 1),
  REL_G01(CONV_STC, "r_conv17", 4,  28, 128, 128, 3, 1, 1),
  REL_G01(CONV_STC, "r_conv30", 4,  14, 256, 256, 3, 1, 1),
  REL_G01(CONV_STC, "r_conv49", 4,   7, 512, 512, 3, 1, 1),
  /* ds: ResNet50 1x1 s2 downsample */
  REL_G01(CONV_DSC, "r_conv15", 4,  56,  256,  512),
  REL_G01(CONV_DSC, "r_conv47", 4,  14, 1024, 2048),
  /* ra: ResNet50 residual adds (stage 1, stage 4) */
  REL_G01(CONV_RAC, "r_ra56",   4,  56,  256),
  REL_G01(CONV_RAC, "r_ra7",    4,   7, 2048),
  /* dw: MobileNet depthwise layers (ch, stride) */
  REL_G01(CONV_DWC, "dw2",      4, 112,  32, 3, 1, 1),
  REL_G01(CONV_DWC, "dw5",      4, 112,  96, 3, 2, 1),
  REL_G01(CONV_DWC, "dw8",      4,  56, 144, 3, 1, 1),
  REL_G01(CONV_DWC, "dw14",     4,  28, 192, 3, 1, 1),
  REL_G01(CONV_DWC, "dw23",     4,  14, 384, 3, 1, 1),
  REL_G01(CONV_DWC, "dw44",     4,   7, 960, 3, 1, 1),
};
#undef REL_G01
#endif

/* ------------------------------------------------------------------- DMA
 * A stream of identical mvin / mvout commands issued by Rocket.  Payload
 * 256 KiB with footprint 0 (= the payload) stays in L2 from rep 1 on; the
 * 4 MiB rows with no reuse stream from DDR on every rep.  Same configs and
 * reps as the matching E4 rows. */
#ifdef BENCH_DMA
#define HAVE_DMA_TABLE 1
#define REL_DMA(tag, mode, cols, rows, stride, fp, total) \
  DMA(tag "_g0", mode, cols, rows, stride, fp, total, 0, 10, 1), \
  DMA(tag "_g1", mode, cols, rows, stride, fp, total, 1, 10, 0)
#define KiB 1024u
#define MiB (1024u * 1024u)
static const dma_cfg_t DMA_TABLE[] = {
  /* bytes per row (cols x 1 B), 16 rows per command */
  REL_DMA("in_c8",       DMA_MVIN_SP,    8, 16,    0,         0, 256 * KiB),
  REL_DMA("in_c16",      DMA_MVIN_SP,   16, 16,    0,         0, 256 * KiB),
  REL_DMA("in_c32",      DMA_MVIN_SP,   32, 16,    0,         0, 256 * KiB),
  REL_DMA("in_c64",      DMA_MVIN_SP,   64, 16,    0,         0, 256 * KiB),
  /* rows per command: per-command overhead */
  REL_DMA("in_c64_r1",   DMA_MVIN_SP,   64,  1,    0,         0, 256 * KiB),
  REL_DMA("in_c64_r4",   DMA_MVIN_SP,   64,  4,    0,         0, 256 * KiB),
  /* DRAM stride between rows: one page per row */
  REL_DMA("in_c64_s4k",  DMA_MVIN_SP,   64, 16, 4096,         0, 256 * KiB),
  /* L2 vs DDR */
  REL_DMA("in_c64_ddr",  DMA_MVIN_SP,   64, 16,    0,         0,   4 * MiB),
  REL_DMA("in_c64_l2",   DMA_MVIN_SP,   64, 16,    0, 256 * KiB,   4 * MiB),
  /* accumulator mvin (int32 rows) and mvout from the accumulator (int8) */
  REL_DMA("inacc_c16",   DMA_MVIN_ACC,  16, 16,    0,         0, 256 * KiB),
  REL_DMA("out_c16",     DMA_MVOUT_ACC, 16, 16,    0,         0, 256 * KiB),
  REL_DMA("out_c64",     DMA_MVOUT_ACC, 64, 16,    0,         0, 256 * KiB),
  REL_DMA("out_c64_ddr", DMA_MVOUT_ACC, 64, 16,    0,         0,   4 * MiB),
};
#undef REL_DMA
#undef KiB
#undef MiB
#endif
