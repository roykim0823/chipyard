/* bench_flags.h - compile-time measurement options of the profiling drivers.
 *
 * With every option 0 (the default) the drivers build to the reference
 * measurement code.  Pass options with the bench Makefile's EXTRA_CFLAGS, e.g.
 *   make TABLE=release BENCHES=gemm_bench EXTRA_CFLAGS='-DBENCH_GEMM_NOP=1'
 *
 *   BENCH_GEMM_NOP   gemm_bench: the timed region is left empty (no
 *                    tiled_matmul_auto call); setup, A/B init, flush and CSV
 *                    output are unchanged.  For `time ./gemm_bench-linux ...`
 *                    runs that measure the program time outside the region.
 *                    Run with check=0 (the output is never written, so a
 *                    check fails).  The build check accepts the empty region
 *                    (tools/verify_build.sh passes --allow-empty).
 */
#ifndef BENCH_FLAGS_H
#define BENCH_FLAGS_H

#ifndef BENCH_GEMM_NOP
#define BENCH_GEMM_NOP 0
#endif

#endif /* BENCH_FLAGS_H */
