/* conv_bench.c - Gemmini convolution kernels for the VCU118 profiling.
 *
 * One timed call of a stock kernel of include/gemmini.h, as the imagenet
 * programs call it in their "conv" mode:
 *   dw  tiled_conv_dw_auto()     depthwise conv (mobilenet.c) -> LoopConv
 *                                (gemmini_loop_conv_ws, one per channel /
 *                                output tile / kernel tile)
 *   st  tiled_conv_auto()        standard conv (resnet50.c) -> LoopConv;
 *                                optional max pool (ResNet50 conv_1)
 *   ds  tiled_conv_downsample()  1x1 stride-2 conv (resnet50.c): one
 *                                tiled_matmul_auto() (LoopMatmul) per batch
 *                                and output row
 *   ra  tiled_resadd_auto()      residual add, I = batch*dim*dim rows of
 *                                J = in_ch -> sp_tiled_resadd ->
 *                                gemmini_loop_ws(is_resadd) (LoopMatmul)
 * Layout NHWC (input batch x rows x cols x in_ch), weights as the imagenet
 * params headers (depthwise: ch x k x k; standard: (k*k*in_ch) x out_ch),
 * int8 in {-1,0,1}, int32 bias in {-1,0,1}, no activation, scale 1.
 *
 * Columns (before the common group,rep,pass,cycles,instret,c0..c7):
 *   kind,batch,in_dim,in_ch,out_ch,kernel,stride,padding   the call
 *   out_dim       conv output size before any pool
 *   pool          pool window (1 = none)
 *   macs          batch*orows*ocols*out_ch*k*k*(in_ch, or 1 for dw); 0 for ra
 *   issue_cycles  cycles from the start of the call until the library call
 *                 returns, before the final fence (rdcycle).  dw / st have no
 *                 fence inside the call, so this is when Rocket handed over
 *                 the last RoCC command; ds and ra fence inside the library
 *                 (tiled_matmul_outer, tiled_resadd), so there it covers
 *                 nearly all of the work.
 *   time_ticks    wall clock over the timed region in CLINT mtime ticks
 *                 (50 kHz, 20 us), read outside the cycles window
 *
 * check=1: rep 0 is compared with the same function run with CPU (conv_cpu /
 * conv_dw_cpu), computed outside the timed region.
 *
 * Usage: bare-metal runs CONV_TABLE from tables/<BENCH_TABLE>.h.  Linux: the
 * same, or one config from argv:
 *   conv_bench-linux {dw|st|ds|ra} batch in_dim in_ch out_ch kernel stride padding group reps check [tag]
 */
#define BENCH_CONV 1
#include "bench_common.h"

enum { CONV_DW = 0, CONV_ST = 1, CONV_DS = 2, CONV_RA = 3 };

typedef struct {
  const char *tag;
  uint8_t kind;
  uint16_t batch, in_dim, in_ch, out_ch;
  uint8_t kernel, stride, padding;
  uint8_t group, reps, check;
  uint8_t pool_size, pool_stride, pool_padding;   /* pool_stride 0 = no pool */
} conv_cfg_t;

/* depthwise: out_ch = in_ch */
#define CONV_DWC(tag, b, dim, ch, k, s, p, g, reps, chk) { tag, CONV_DW, b, dim, ch, ch, k, s, p, g, reps, chk, 1, 0, 0 }
#define CONV_STC(tag, b, dim, ich, och, k, s, p, g, reps, chk) { tag, CONV_ST, b, dim, ich, och, k, s, p, g, reps, chk, 1, 0, 0 }
#define CONV_STP(tag, b, dim, ich, och, k, s, p, ps, pst, pp, g, reps, chk) \
  { tag, CONV_ST, b, dim, ich, och, k, s, p, g, reps, chk, ps, pst, pp }
#define CONV_DSC(tag, b, dim, ich, och, g, reps, chk) { tag, CONV_DS, b, dim, ich, och, 1, 2, 0, g, reps, chk, 1, 0, 0 }
#define CONV_RAC(tag, b, dim, ch, g, reps, chk) { tag, CONV_RA, b, dim, ch, ch, 1, 1, 0, g, reps, chk, 1, 0, 0 }

#include BENCH_TABLE_FILE
#ifdef HAVE_CONV_TABLE
#define CONV_TABLE_N (sizeof(CONV_TABLE) / sizeof(CONV_TABLE[0]))
#else
static const conv_cfg_t CONV_TABLE[1];
#define CONV_TABLE_N 0
#endif

static int conv_out_dim(const conv_cfg_t *c) {
  return (c->in_dim + 2 * c->padding - c->kernel) / c->stride + 1;
}
/* dimension of the stored output (after the pool, if any) */
static int conv_st_dim(const conv_cfg_t *c) {
  const int o = conv_out_dim(c);
  if (c->pool_stride == 0) return o;
  return (o + 2 * c->pool_padding - c->pool_size) / c->pool_stride + 1;
}

static bool conv_ok(const conv_cfg_t *c) {
  return c->batch >= 1 && c->in_dim >= 1 && c->in_ch >= 1 && c->out_ch >= 1 && c->kernel >= 1 &&
         c->stride >= 1 && c->kernel > c->padding && c->in_dim + 2 * c->padding >= c->kernel &&
         (c->kind == CONV_ST || c->kind == CONV_DS || c->in_ch == c->out_ch) && c->kind <= CONV_RA &&
         (c->kind != CONV_DS || c->in_dim % 2 == 0) && (c->pool_stride == 0 || c->kind == CONV_ST) &&
         c->reps >= 1 && c->group < BENCH_NGROUPS;
}

static size_t conv_in_bytes(const conv_cfg_t *c) {
  return (size_t)c->batch * c->in_dim * c->in_dim * c->in_ch;
}
static size_t conv_w_bytes(const conv_cfg_t *c) {
  if (c->kind == CONV_RA) return conv_in_bytes(c);           /* second addend */
  return (size_t)c->kernel * c->kernel * (c->kind == CONV_DW ? c->in_ch : (size_t)c->in_ch * c->out_ch);
}
static size_t conv_out_bytes(const conv_cfg_t *c) {
  const size_t o = (size_t)conv_st_dim(c);
  return (size_t)c->batch * o * o * c->out_ch;
}

static size_t conv_bytes(const conv_cfg_t *c) {
  if (!conv_ok(c)) return 0;
  return conv_in_bytes(c) + conv_w_bytes(c) + c->out_ch * sizeof(acc_t) + 2 * conv_out_bytes(c) +
         5 * BENCH_ALLOC_SLACK;
}

static uint64_t conv_macs(const conv_cfg_t *c) {
  if (c->kind == CONV_RA) return 0;
  const uint64_t o = (uint64_t)conv_out_dim(c);
  return (uint64_t)c->batch * o * o * c->out_ch * c->kernel * c->kernel *
         (c->kind == CONV_DW ? 1 : c->in_ch);
}

#define CONV_COLS "kind,batch,in_dim,in_ch,out_ch,out_dim,kernel,stride,padding,pool,macs,issue_cycles,time_ticks"
static const char *const conv_kind_name[] = {"dw", "st", "ds", "ra"};

static void conv_head(bench_line_t *l, int idx, const conv_cfg_t *c, uint64_t issue, uint64_t ticks) {
  bench_row_head(l, "conv", idx, c->tag);
  bl_cs(l, c->kind <= CONV_RA ? conv_kind_name[c->kind] : "?");
  bl_cu(l, c->batch); bl_cu(l, c->in_dim); bl_cu(l, c->in_ch); bl_cu(l, c->out_ch);
  bl_ci(l, conv_ok(c) ? conv_out_dim(c) : 0);
  bl_cu(l, c->kernel); bl_cu(l, c->stride); bl_cu(l, c->padding);
  bl_cu(l, c->pool_stride ? c->pool_size : 1);
  bl_cu(l, conv_ok(c) ? conv_macs(c) : 0);
  bl_cu(l, issue);
  bl_cu(l, ticks);
}

static void conv_call(const conv_cfg_t *c, const elem_t *in, const elem_t *w, const acc_t *bias,
                      elem_t *out, enum tiled_matmul_type_t type) {
  const int o = conv_out_dim(c);
  if (c->kind == CONV_DW) {
    tiled_conv_dw_auto(c->batch, c->in_dim, c->in_dim, c->in_ch, o, o, c->stride, c->padding,
                       c->kernel, (elem_t *)in, (elem_t *)w, (acc_t *)bias, out,
                       NO_ACTIVATION, ACC_SCALE_IDENTITY, 1, 0, 0, type);
  } else if (c->kind == CONV_ST) {
    tiled_conv_auto(c->batch, c->in_dim, c->in_dim, c->in_ch, c->out_ch, o, o, c->stride, 1, 1,
                    c->padding, c->kernel, false, false, false, false, false,
                    in, w, bias, out, NO_ACTIVATION, ACC_SCALE_IDENTITY,
                    c->pool_size, c->pool_stride, c->pool_padding, type);
  } else if (c->kind == CONV_DS) {
    tiled_conv_downsample(c->batch, c->in_dim, c->in_dim, c->in_ch, c->out_ch, o, o,
                          c->in_ch, c->out_ch, c->out_ch, in, w, bias, out,
                          NO_ACTIVATION, ACC_SCALE_IDENTITY, type);
  } else {
    tiled_resadd_auto((size_t)c->batch * c->in_dim * c->in_dim, c->in_ch, MVIN_SCALE_IDENTITY,
                      MVIN_SCALE_IDENTITY, ACC_SCALE_IDENTITY, in, w, out, false, type);
  }
}

static void conv_run(int idx, const conv_cfg_t *c) {
  bench_line_t l;
  if (!conv_ok(c)) {
    conv_head(&l, idx, c, 0, 0);
    bench_row_tail(&l, c->group, 0, BENCH_SKIPPED, NULL);
    return;
  }
  const int g = c->group;
  bench_mem_reset();
  elem_t *in = (elem_t *)bench_alloc(conv_in_bytes(c));
  elem_t *w = (elem_t *)bench_alloc(conv_w_bytes(c));
  acc_t *bias = (acc_t *)bench_alloc(c->out_ch * sizeof(acc_t));
  elem_t *out = (elem_t *)bench_alloc(conv_out_bytes(c));
  elem_t *gold = (elem_t *)bench_alloc(conv_out_bytes(c));

  bench_srand(0xC0A7u ^ (uint32_t)(c->in_dim * 2654435761u) ^ ((uint32_t)c->in_ch << 8) ^ c->kind);
  for (size_t x = 0; x < conv_in_bytes(c); x++) in[x] = bench_rand_elem();
  for (size_t x = 0; x < conv_w_bytes(c); x++) w[x] = bench_rand_elem();
  for (size_t x = 0; x < c->out_ch; x++) bias[x] = (acc_t)bench_rand_elem();
  if (c->check) conv_call(c, in, w, bias, gold, CPU);

  gemmini_flush(0);
  bench_counters_config(g);
  for (int rep = 0; rep < c->reps; rep++) {
    bench_sample_t s;
    memset(out, 0x55, conv_out_bytes(c));  /* stale data must not pass the check */
    bench_begin(g, &s);
    const uint64_t t0 = read_cycles();
    conv_call(c, in, w, bias, out, WS);
    const uint64_t t1 = read_cycles();
    bench_end(g, &s);

    int pass = BENCH_UNCHECKED;
    if (c->check && rep == 0) {
      pass = bench_equal(out, gold, conv_out_bytes(c)) ? BENCH_PASS : BENCH_FAIL;
    }
    conv_head(&l, idx, c, t1 - t0, s.time);
    bench_row_tail(&l, g, rep, pass, &s);
  }
}

int main(int argc, char **argv) {
  conv_cfg_t one;
  const conv_cfg_t *tab = CONV_TABLE;
  size_t n = CONV_TABLE_N;

#ifndef BAREMETAL
  if (argc > 1) {
    if (argc < 12) {
      fprintf(stderr, "usage: %s {dw|st|ds|ra} batch in_dim in_ch out_ch kernel stride padding group reps check [tag]\n",
              argv[0]);
      return 2;
    }
    one.kind = CONV_ST;
    for (int k = 0; k <= CONV_RA; k++)
      if (strcmp(argv[1], conv_kind_name[k]) == 0) one.kind = (uint8_t)k;
    one.pool_size = 1; one.pool_stride = 0; one.pool_padding = 0;
    one.batch = (uint16_t)atoi(argv[2]); one.in_dim = (uint16_t)atoi(argv[3]);
    one.in_ch = (uint16_t)atoi(argv[4]); one.out_ch = (uint16_t)atoi(argv[5]);
    one.kernel = (uint8_t)atoi(argv[6]); one.stride = (uint8_t)atoi(argv[7]);
    one.padding = (uint8_t)atoi(argv[8]); one.group = (uint8_t)atoi(argv[9]);
    one.reps = (uint8_t)atoi(argv[10]); one.check = (uint8_t)atoi(argv[11]);
    one.tag = argc > 12 ? argv[12] : "argv";
    tab = &one;
    n = 1;
  }
#else
  (void)argc; (void)argv; (void)one;
#endif

  size_t need = 0;
  for (size_t i = 0; i < n; i++)
    if (conv_bytes(&tab[i]) > need) need = conv_bytes(&tab[i]);
  bench_mem_init(need);

  bench_print_preamble("conv");
  bench_print_header("conv", CONV_COLS);
  BENCH_RUN_TABLE(conv_cfg_t, tab, n, conv_run);
  return bench_finish("conv");
}
