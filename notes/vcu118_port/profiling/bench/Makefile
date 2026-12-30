# Build the profiling drivers with gemmini-rocc-tests' own bareMetalC/Makefile
# (same compiler flags, crt and linker script as the official tests).
#
#   source env.sh                            # from the Chipyard root, first
#   make setup                               # once: apply the gemmini.h hook patch
#   make TABLE=smoke                         # all drivers, bare-metal + Linux
#   make TABLE=release TARGETS=linux
#   make TABLE=release BENCHES=gemm_bench EXTRA_CFLAGS=-DBENCH_GEMM_NOP=1 OUT=$PWD/prof-build/release_nop
#
# Output: $(OUT)/<bench>-<target>, default prof-build/<TABLE>/ at the Chipyard
# root.  Measurement options (bench_flags.h) go in EXTRA_CFLAGS, not CFLAGS: a
# CFLAGS on the make command line would replace the official flags.
#
# The build needs the profiling hook in gemmini-rocc-tests' include/gemmini.h
# (GEMMINI_HOOK_FIRST_ISSUE, a no-op unless a program defines it; patch:
# notes/vcu118_port/patches/gemmini-rocc-tests-prof-hook.patch).  Without it
# gemm_bench's first_issue_cycles would silently read 0, so the build stops
# until `make setup` has applied it.
#
# After the build, tools/verify_build.sh checks the timed region of every
# binary (order of the timestamp reads, work inside the region; see
# tools/check_timed_region.py) and writes $(OUT)/verify.txt.  A failed check
# fails the make.  VERIFY=0 skips it.

BENCH_DIR  := $(abspath $(dir $(lastword $(MAKEFILE_LIST))))
CHIPYARD   ?= $(abspath $(BENCH_DIR)/../../../..)
ROCC_TESTS := $(CHIPYARD)/generators/gemmini/software/gemmini-rocc-tests
HOOK_PATCH := $(CHIPYARD)/notes/vcu118_port/patches/gemmini-rocc-tests-prof-hook.patch
GEMMINI_H  := $(ROCC_TESTS)/include/gemmini.h

TABLE        ?= smoke
TARGETS      ?= baremetal linux
BENCHES      ?= gemm_bench conv_bench dma_bench
OUT          ?= $(CHIPYARD)/prof-build/$(TABLE)
EXTRA_CFLAGS ?=
VERIFY       ?= 1

.PHONY: all setup check-hook clean
all: check-hook
	@test -f $(BENCH_DIR)/tables/$(TABLE).h || { echo "no such table: tables/$(TABLE).h"; exit 1; }
	mkdir -p $(OUT)
	env CFLAGS='-I$(BENCH_DIR) -DBENCH_TABLE=$(TABLE) $(EXTRA_CFLAGS)' \
	  $(MAKE) -B -C $(OUT) -f $(ROCC_TESTS)/bareMetalC/Makefile \
	    abs_top_srcdir=$(ROCC_TESTS) src_dir=$(BENCH_DIR) LFLAGS= \
	    $(foreach t,$(TARGETS),$(addsuffix -$(t),$(BENCHES)))
ifeq ($(VERIFY),1)
	env EXTRA_CFLAGS='$(EXTRA_CFLAGS)' \
	  $(BENCH_DIR)/../tools/verify_build.sh $(OUT) $(TABLE)
endif

check-hook:
	@grep -q 'GEMMINI_HOOK_FIRST_ISSUE();' $(GEMMINI_H) || { \
	  echo "gemmini.h has no GEMMINI_HOOK_FIRST_ISSUE hook: run 'make setup' first"; \
	  echo "  (applies $(HOOK_PATCH))"; exit 1; }

setup:
	@if grep -q 'GEMMINI_HOOK_FIRST_ISSUE();' $(GEMMINI_H); then \
	  echo "hook already in $(GEMMINI_H)"; \
	else \
	  git -C $(ROCC_TESTS) apply --check $(HOOK_PATCH) && \
	  git -C $(ROCC_TESTS) apply $(HOOK_PATCH) && \
	  echo "applied $(HOOK_PATCH)"; \
	fi

clean:
	rm -rf $(OUT)
