# ROM Harness — headless JIT exerciser for SheepShaver AArch64 JIT
#
# Compiles the rom-harness standalone against the JIT backend,
# without any SheepShaver runtime dependencies.

NS_CCACHE := $(wildcard ../tools/core/ns-ccache)
ifeq ($(origin CXX),default)
CXX      = $(if $(NS_CCACHE),$(NS_CCACHE) g++,g++)
endif
CXXFLAGS = -g -O2 -std=c++11 -Wall -Wno-unused-function
LDFLAGS  =

JITDIR   = ../src/kpx_cpu/src/cpu/jit/aarch64

# ppc-jit.cpp includes the configured Unix sysdeps/config headers.  An existing
# checkout used to hide this omission behind a stale ppc-jit.o; a clean worktree
# could build SheepShaver and then fail here with "sysdeps.h file not found".
INCLUDES = -I$(JITDIR) -I../src/kpx_cpu/src -I../src/kpx_cpu \
	-I../src/include -I../src/Unix -I../src/CrossPlatform

# The raw 4 MiB OldWorld TNT ROM comes from the asset registry (rom-copland-tnt in
# ../tools/assets.toml), the same source `make test-rom` uses; ROM=/path overrides it.
# `?=` is recursively expanded, so the resolver runs only when a ROM recipe needs it,
# never for a plain `make -C rom-harness` build. The old default was a Raspberry Pi CI
# host path that no supported machine has (#3646 D14).
ROM      ?= $(shell ../tools/sheep resolve rom-copland-tnt 2>/dev/null)

JIT_SRCS = $(JITDIR)/ppc-jit.cpp $(JITDIR)/ppc-jit-ra.cpp \
	$(JITDIR)/ppc-jit-fp-vec.cpp $(JITDIR)/ppc-jit-mem.cpp \
	$(JITDIR)/ppc-jit-branches.cpp $(JITDIR)/ppc-jit-alu.cpp \
	$(JITDIR)/ppc-jit-canonical.cpp
JIT_OBJS = ppc-jit.o ppc-jit-ra.o ppc-jit-fp-vec.o ppc-jit-mem.o \
	ppc-jit-branches.o ppc-jit-alu.o ppc-jit-canonical.o

SRCS     = rom-harness.cpp $(JIT_SRCS) dispatch-model-aarch64.S \
	../src/machine/edp_redirect.cpp
OBJS     = rom-harness.o $(JIT_OBJS) dispatch-model-aarch64.o edp_redirect.o

.PHONY: all clean run test quick bench dispatch-bench require-rom

all: rom-harness

rom-harness.o: rom-harness.cpp bench-guard.h $(JITDIR)/ppc-jit.h \
	../src/kpx_cpu/guest_dsi_live.h ../src/include/guest_data_mmu.hpp \
	../src/include/guest_address.hpp ../src/include/nk_dr_boundary_observer.h
	$(CXX) $(CXXFLAGS) $(INCLUDES) -c -o $@ rom-harness.cpp

# ppc-jit*.cpp consumes the default-off scalar DSI gate.  Keep the private gate
# and its typed request vocabulary explicit here because this Makefile has no
# automatic dependency generation; otherwise a header-only authority change
# can leave the standalone harness linked against a stale object.
$(JIT_OBJS): %.o: $(JITDIR)/%.cpp $(JITDIR)/ppc-jit.h $(JITDIR)/ppc-jit-internal.h \
	$(JITDIR)/ppc-codegen-aarch64.h \
	../src/kpx_cpu/guest_dsi_live.h ../src/include/guest_data_mmu.hpp \
	../src/include/guest_address.hpp ../src/include/core99_native_route.hpp \
	../src/include/wp4_context_native.h ../src/include/wp4_context_return.h \
	../src/include/wp4_ext_trial.h
	$(CXX) $(CXXFLAGS) $(INCLUDES) -DHAVE_CONFIG_H \
		-DPPC_JIT_STANDALONE_HARNESS -c -o $@ $<

# ppc-jit.cpp's vm_read_memory_4/vm_write_memory_4 inline the W-D EDP redirect
# check from vm.hpp (#1642), which references ns_edp_redirect_live_edp/_count/
# _straddle even under PPC_JIT_STANDALONE_HARNESS.  Link the real definitions
# rather than stubs: edp_redirect.cpp is self-contained (libc + a mach region
# probe) and its gate state is zero-initialised, so the harness stays on the
# unredirected path (NS_M18_EDP_REDIRECT is never armed here).  Without this
# object `make build` fails to link rom-harness while build-ss still succeeds.
edp_redirect.o: ../src/machine/edp_redirect.cpp ../src/include/edp_redirect.h \
	../src/include/host_mapping_probe.h
	$(CXX) $(CXXFLAGS) -I../src/include -c -o $@ $<

dispatch-model-aarch64.o: dispatch-model-aarch64.S
	$(CXX) -c -o $@ $<

rom-harness: $(OBJS)
	$(CXX) $(CXXFLAGS) -o $@ $(OBJS) $(LDFLAGS)

# Fail with the remedy instead of handing the harness an empty or missing path.
require-rom:
	@test -n "$(ROM)" && test -f "$(ROM)" || { \
	  echo "rom-harness: no raw OldWorld ROM (ROM='$(ROM)'). Pass ROM=/path/to/raw-oldworld.rom," >&2; \
	  echo "  or stage the rom-copland-tnt asset declared in SheepShaver/tools/assets.toml" >&2; \
	  echo "  (tools/sheep resolve rom-copland-tnt explains how; media guide: docs/INSTALLER-MEDIA.md)." >&2; \
	  exit 2; }

run: rom-harness require-rom
	./rom-harness "$(ROM)" --verbose --count=100

test: rom-harness require-rom
	./rom-harness "$(ROM)" --count=0 --min-insns=1 --max-insns=64

quick: rom-harness require-rom
	./rom-harness "$(ROM)" --count=500 --min-insns=2 --max-insns=16 --verbose --stop-on-fail

# Microbenchmark: per-instruction ns for the codegen kernels (no ROM needed).
# A/B an optimization: `make bench BARGS=--save-baseline=/tmp/bb.txt` before, then
# `make bench BARGS=--compare=/tmp/bb.txt` after. Baselines are per-machine — do
# not commit them; the tool warns if a baseline predates ppc-jit.cpp.
#
# stderr (the JIT engine's PPC-JIT-A64:/[JIT ...] chatter) is shown by default;
# masking is opt-in via `make bench BENCH_QUIET=1`. The bench's own warnings and
# errors (baseline-stale, init-fail, compile-fail) are deliberately on STDOUT, so
# they stay visible even under BENCH_QUIET=1 — do not "simplify" them back onto
# stderr (that's the masking-hides-errors bug this guards against).
bench: rom-harness
	@./rom-harness --bench $(BARGS) $(if $(BENCH_QUIET),2>/dev/null,)

# Threaded-dispatch boundary cost (#374): holds guest work constant and varies
# the number of BLOCK BOUNDARIES, which is the opposite differential from
# `make bench` (that one cancels the per-call cost this mode is trying to price).
# Deterministic, asset-free, ~7 s. See README "Threaded-dispatch microkernel".
dispatch-bench: rom-harness
	@./rom-harness --dispatch-bench $(BARGS) $(if $(BENCH_QUIET),2>/dev/null,)

clean:
	rm -f rom-harness $(OBJS)

# Asset-free invocation recovery controls and classification mutants; no JIT.
.PHONY: test-bench-guard
test-bench-guard:
	python3 test-bench-guard.py
	python3 test-bench-aggregate.py
