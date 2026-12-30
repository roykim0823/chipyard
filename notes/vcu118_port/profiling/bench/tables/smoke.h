/* smoke - functional check of every driver path.  Small sizes, all checked
 * (group 0) plus one MAIN_* run (group 1) per driver.  Expected: every
 * checked row pass=1, the deliberately bad dma config pass=-2 (skipped),
 * CSVS fail=0.  Board time: under a minute bare-metal.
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

#ifdef BENCH_GEMM
#define HAVE_GEMM_TABLE 1
static const gemm_cfg_t GEMM_TABLE[] = {
  GEMM("ws64",      64,  64,  64, DF_WS,  0, 2, 1),
  GEMM("ws64_g1",   64,  64,  64, DF_WS,  1, 2, 1),
  GEMM("ws_odd",   100,  48, 200, DF_WS,  0, 1, 1),
  GEMM("ws256",    256, 256, 256, DF_WS,  0, 1, 1),
  GEMM("cpu64",     64,  64,  64, DF_CPU, 0, 1, 1),
};
#endif

#ifdef BENCH_CONV
#define HAVE_CONV_TABLE 1
static const conv_cfg_t CONV_TABLE[] = {
  CONV_DWC("dw_chk",     1, 14,  32,      3, 1, 1,          0, 2, 1),
  CONV_DWC("dw_g1",      1, 14,  32,      3, 1, 1,          1, 1, 0),
  CONV_STC("st_chk",     1, 14,  64,  64, 3, 1, 1,          0, 2, 1),
  CONV_STC("st_g1",      1, 14,  64,  64, 3, 1, 1,          1, 1, 0),
  CONV_STP("st_pool_chk",1, 56,   3,  64, 7, 2, 3, 3, 2, 1, 0, 1, 1),
  CONV_DSC("ds_chk",     1, 14, 256, 256,                   0, 2, 1),
  CONV_RAC("ra_chk",     1, 14, 256,                        0, 2, 1),
};
#endif

#ifdef BENCH_DMA
#define HAVE_DMA_TABLE 1
static const dma_cfg_t DMA_TABLE[] = {
  DMA("in_sp_c16",    DMA_MVIN_SP,   16, 16,   0,      0, 16384, 0, 2, 1),
  DMA("in_sp_c64",    DMA_MVIN_SP,   64, 16,   0,      0, 65536, 1, 2, 1),
  DMA("in_sp_strd",   DMA_MVIN_SP,   16, 16, 256,      0, 16384, 0, 1, 1),
  DMA("in_sp_fp4k",   DMA_MVIN_SP,   64, 16,   0,   4096, 65536, 0, 1, 1),
  DMA("in_acc_c16",   DMA_MVIN_ACC,  16, 16,   0,      0, 65536, 0, 1, 1),
  DMA("out_acc_c64",  DMA_MVOUT_ACC, 64, 16,   0,      0, 65536, 1, 1, 1),
  DMA("in_acc_bad",   DMA_MVIN_ACC,  32, 16,   0,      0, 16384, 0, 1, 1),  /* > 16 cols -> skip */
};
#endif
