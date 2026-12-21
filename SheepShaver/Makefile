# SheepShaver AArch64 JIT — Master Makefile
SHELL       := /bin/bash
NS_DIR      := src/Unix
NS_BIN      := $(NS_DIR)/SheepShaver
JIT_DIR     := src/kpx_cpu/src/cpu/jit/aarch64
ROM_HARNESS := rom-harness/rom-harness

# ROM has no default here (#1893). `make test-rom` resolves its own raw OldWorld ROM in
# tools/test-rom.sh (ROM= override > assets.toml rom-copland-tnt, else a named refusal);
# a Makefile-level literal would shadow the registry and was the reason the target could not
# run on macOS. `make inspect-rom` still takes ROM=... as before. The Linux-only
# `run`/`ensure-prefs` recipes resolve the same raw OldWorld TNT ROM through the registry;
# they used to default to a Raspberry Pi CI host path (#3646 D14). Recursive `=` keeps the
# resolver out of every other target's parse.
LEGACY_OLDWORLD_ROM = $(shell tools/sheep resolve rom-copland-tnt 2>/dev/null)
# Resolved through the asset registry (#361) so this works on any machine; falls back to the
# historical literal if resolution fails, and `?=` still lets the caller override.
NW_ROM_PATH ?= $(shell tools/sheep resolve rom-newworld 2>/dev/null || echo "/Users/Shared/macemu/2001-12-19 - Mac OS ROM 9.0.1.rom")
DISK        := /workspace/tmp/ss-test-disk.img
BENCH_DISK  := /workspace/tmp/Benchmark.hda
PREFS_DIR   := /tmp/ss-desktop
PREFS_FILE  := $(PREFS_DIR)/.sheepshaver_prefs
VNC_PORT    := 5999
TMUX_SESSION ?= ss-repro
TMUX_LOG     ?= /tmp/$(TMUX_SESSION).log

JIT_CXX     := g++
JIT_CXXFLAGS := -g -O2 -std=c++11 -DHAVE_CONFIG_H
JIT_INCLUDES := -I$(JIT_DIR)
HEARTBEAT_TEST := tools/hb-test
HEARTBEAT_CXXFLAGS := $(filter-out -g,$(JIT_CXXFLAGS))
HOST_TEST_BIN_DIR := build/host-tests

.PHONY: all build build-ss test-sdl2-link test-sdl2-link-vosf test-sdl2-link-freshness video-ndrv-check ijit-runtime-link-audit build-rom-harness build-rom-inspect inspect-rom \
        test test-opcodes test-powerpc test-jit test-heartbeat test-instrument-liveness test-boot-ladder-state test-extfs-unit62-state test-boot3-tail-reach test-boot3-transaction-receipt test-c5-structural-call-receipt test-nw-vm-range-adapter test-vm-first-interp-shadow-scalar-load-receipt test-c5-return-trajectory-latch test-c5-payload-landmark-census test-vm-selector-census test-vm-walk-segments test-vm-return-values test-vm-postret-trail test-c5-inner-jsr-latch test-c5-descriptor-lookup-receipt test-jit-chain-invalidation test-jit-guest-codegen test-jit-content-reuse test-jit-xl-cross-chain test-jit-xlate-fast-hit test-jit-xlate-stwcx test-exc-ring test-jit-nk-kdp-identity test-jit-host-tail-foreign test-jit-guest-vectors test-jit-content-reuse-mutations test-jit-chrp-chain-entry test-jit-invalidation-profile test-phase-ledger-state test-fe06-segment-digest-state test-post-makeready-join-state test-jit-phase-work-state test-jit-phase-span-state test-jit-native-phase-map test-jit-phase-requested-state test-jit-interp-ranges test-jit-sfx-queue-probe test-jit-sfx-queue-capsule-state test-jit-indirect-profile-native test-jit-dispatch-profile-native test-jit-fres-delegated test-jit-fsqrt-delegated test-jit-native-sysreg test-jit-vector-memory-native test-exc-vectors test-data-mmu-vectors test-instruction-mmu-vectors test-authority-dispatch test-nw-init test-rom test-rom-oracle test-rom-compat-plan test-rom-patch-parity harness-count check-addresses-tsv check-docs-safety env-audit ui-introspect-test ui-introspect-serialize-test disk-repair-test guest-ptr-bounds-test ptch420-vm-off-test rsrc-thng-patch-test guest-fetch-fault-test past-ram-unassigned-test test-past-ram-unassigned-live audio-dispatch-locator-test audio-awacs-dispatch-test test-nk-copy-dsisr-trace test-nk-copy-access cfm-contract-gate test-sdl-mainthread test-sdl2-mainthread-contract \
		e2e e2e-oldworld e2e-smoke e2e-golden-path e2e-test e2e-setup e2e-clean ui-dump \
		test-phase-attempt-e2e \
        of-audit bootstate-diff disk-substrate-test disk-substrate-audit disk-substrate-mountseq \
        test-source-shape test-all-offline test-all gate-of-audit gate-poke-lint gate-model-tests gate-rom-support-table \
        run run-jit run-tmux run-jit-tmux test-restart-contract \
        tmux-attach tmux-log tmux-stop \
        screenshot kill clean help \
        sheep doctor setup boot test-sheep test-tools-ci test-tools-ci-strict test-configure-addressing test-tool-runner-inventory test-nk-dr-seam-manifest test-mac-trap-name \
        test-siliconsheep-unit test-siliconsheep-unit-if-installed test-siliconsheep-check test-siliconsheep-check-if-installed test-siliconsheep-tour-if-installed test-siliconsheep-private-storage \
        ensure-xvfb ensure-prefs

all: build

help:
	@echo "SheepShaver AArch64 JIT — all targets (run from SheepShaver/)"
	@echo ""
	@echo "  START HERE:"
	@echo "    make doctor         Am I ready? THE readiness report (build, assets, prefs, e2e),"
	@echo "                        every finding tagged with what it is needed FOR + its remedy"
	@echo "    make setup          Stage assets + write a working prefs file"
	@echo "    make boot           One command to a Mac OS 9.2.2 Finder desktop"
	@echo "                        (= tools/sheep boot; SHEEP_ARGS='--profile ...' overrides)"
	@echo "    tools/sheep baseline  Measure the committed #381 release contract"
	@echo ""
	@echo "  Build:"
	@echo "    make build          Build SheepShaver + rom-harness"
	@echo "    make build-ss       Build SheepShaver only"
	@echo "    make test-sdl2-link Regenerate/configure and link the real SDL2 executable"
	@echo "    make test-sdl2-link-vosf  Same gate in a separate ENABLE_VOSF configuration"
	@echo "    make test-sdl2-link-freshness  Reject both opposite-polarity stale-object controls"
	@echo "    make video-ndrv-check  Verify generated native display NDRV artifacts"
	@echo "    make build-rom-harness / build-rom-inspect"
	@echo "    make clean          Remove configured build products (does not kill instances)"
	@echo "    NOTE first time only: src/Unix needs a one-time ./configure — see README.md"
	@echo "                         'Build', or just run 'make doctor', which says so."
	@echo ""
	@echo "  Test — the gates (run after every ppc-jit.cpp change):"
	@echo "    make test-jit       JIT codegen gate — interp vs JIT diff (USE THIS)"
	@echo "    make test-powerpc   G4 hardware oracle (2.24M ALU+VMX tests, Stage A interp + Stage B JIT)"
	@echo "    make test-jit-chain-invalidation  Native arm64 chaining/SMC lifecycle"
	@echo "    make test-jit-guest-codegen  Guest-generated code via icbi/isync through the JIT"
	@echo "    make test-jit-invalidation-profile  Native invalidation observer semantics"
	@echo "    make test-phase-ledger-state  Native platform phase-delta/report semantics"
	@echo "    make test-post-makeready-join-state  Post-VM scheduler transaction join semantics"
	@echo "    make test-jit-phase-work-state  Native JIT phase-work interval semantics"
	@echo "    make test-jit-phase-span-state  Native inclusive phase-span semantics"
	@echo "    make test-jit-phase-requested-state  Native requested-block snapshot semantics"
	@echo "    make test-jit-interp-ranges  Static interpreter-range parser semantics"
	@echo "    make test-jit-sfx-queue-probe  Exact Deus Ex SFX queue probe selectors/math"
	@echo "    make test-jit-sfx-queue-capsule-state  Deus Ex capsule epochs/queue serialization"
	@echo "    make test-jit-dispatch-profile-native  Native ABI-vs-chain accounting"
	@echo "    make test-jit-vector-memory-native  Native vector MMIO/backpatch/trace seams"
	@echo "    make test-opcodes   Interpreter determinism only (not a JIT test)"
	@echo "    make test-exc-vectors  Exception-delivery lane (W2-1 H1-H5; env-dependent)"
	@echo "    make test-exc-ring  NS_EXC_RING core unit + live ISI/DSI/sc/DEC/EXT rows"
	@echo "    make test-data-mmu-vectors  Canonical lwz/stw + restartable DSI, interpreter/A64"
	@echo "    make test-instruction-mmu-vectors  Canonical fetch/ISI + uncached A64 prefix lane"
	@echo "    make test-rom [ROM=<raw 4 MiB OldWorld ROM>]  ROM harness; default ROM = asset rom-copland-tnt"
	@echo "    make test-rom-oracle  ROM-harness oracle self-test: branch LR/target, CR-logical, OE (no ROM)"
	@echo "    make test           opcodes + jit + rom"
	@echo "    make test-all-offline  test-jit + e2e-test + the offline gates (no GUI needed)"
	@echo "    make test-all       everything, including the live/GUI gates"
	@echo "    make harness-count  Authoritative vector count (never trust a hardcoded one)"
	@echo ""
	@echo "  Test — tooling + models (offline, fast, no assets):"
	@echo "    make test-heartbeat Heartbeat warning and line-format regression"
	@echo "    make test-boot-ladder-state  NewWorld low-memory boot-ladder semantics"
	@echo "    make test-boot3-tail-reach  Boot3 tail signature/stage observer contract"
	@echo "    make test-c5-structural-call-receipt  C5 provider/nested return contract"
	@echo "    make test-sheep     The sheep substrate: assets, profiles, preflight, apm-tool"
	@echo "    make test-nk-dr-seam-manifest  Versioned NanoKernel/DR adapter, oracle, and r1 inventory"
	@echo "    make test-mac-trap-name  Classic Mac OS A-trap resolver self-test"
	@echo "    make test-siliconsheep-unit  SheepStation frontend unit tests (needs pnpm install)"
	@echo "    make e2e-smoke      Assets-free product smoke: SheepStation check + all-state surface tour"
	@echo "                        (~1 min after pnpm install + one-time pnpm build:ui-test)"
	@echo "    make e2e-webview-variations  List the 13 named packaged-WebView variation phases"
	@echo "    make test-rom-compat-plan  #391 ROM planner + atomic private-apply unit gate"
	@echo "    make test-rom-patch-parity #391 live pinned-ROM production/private oracle (needs asset + GUI)"
	@echo "    make gate-model-tests / gate-of-audit / gate-poke-lint"
	@echo "    make test-nw-init   NewWorld init unit lane"
	@echo "    make disk-substrate-test / disk-substrate-audit / disk-substrate-mountseq"
	@echo "    make ui-introspect-test / ui-introspect-serialize-test"
	@echo "    make disk-repair-test"
	@echo "    make guest-ptr-bounds-test"
	@echo "    make guest-fetch-fault-test  #1884 fatal-fault attribution of an unbacked interpreter fetch"
	@echo "    make past-ram-unassigned-test #2620 classifier for unbacked past-RAM JIT accesses"
	@echo "    make audio-dispatch-locator-test  Native AWACS semantic-locator/fail-closed cases"
	@echo "    make audio-awacs-dispatch-test  Native AWACS callback/VM-on dispatch unit cases"
	@echo "    make check-addresses-tsv  Validate docs/newworld-boot/addresses.tsv + the generated symbolizer"
	@echo "    make check-docs-safety  Lint tracked docs for forbidden kill-by-name instructions"
	@echo "    make env-audit      Offline NameRegistry demand report"
	@echo ""
	@echo "  E2E (system-level; needs a logged-in GUI session + assets):"
	@echo "    make e2e-setup      = make doctor in SETUP mode: same checks, plus interactive"
	@echo "                        asset linking, and the e2e findings gate the exit code"
	@echo "    make e2e            Mac OS 9.2.2 ISO -> Finder -> authentic Cuda powerdown (~1 min)"
	@echo "    make e2e-newworld [RUNS=N]  Mac OS 9.2 Finder lifecycle (successor to #21 smoke)"
	@echo "    make e2e-sdl2-finder  fresh SDL2 build + retained NewWorld Finder presentation receipt"
	@echo "    make e2e-sdl2-audio   fresh SDL2 (+SDL3 control) build + audio play/mute/unmute receipt"
	@echo "    make e2e-sound-panel-922  9.2.2 Sound control panel sound reaches host output (#2087)"
	@echo "    make e2e-simpletext-922   9.2.2 SimpleText launch, type, save, Quit, Shut Down (default VM policy)"
	@echo "    make e2e-clipboard-922    9.2.2 long, styled, image host copies -> SimpleText Paste + Copy back, sharing ON (#3741; private named pasteboard)"
	@echo "    make e2e-audio-922    9.2.2 guest alert sound reaches host output ([AUDIO-OUT] + PCM)"
	@echo "    make e2e-newworld-coherent-vmon [SYSTEM=disk.dsk]  Coherent VM-on Memory CP + Restart + VM Storage (#2871)"
	@echo "    make e2e-ati-video [SYSTEM=disk.dsk]      native ATI display + hw cursor"
	@echo "    make e2e-rage128ps-metal-aa  3+3 quiet-host renderer + viewport-pacing calibration"
	@echo "    make e2e-rage128ps-defer-aa  3+3 quiet-host combined-queue + viewport calibration"
	@echo "    make e2e-rage128ps-metal-ab BASELINE_SUMMARY=...  cache treatment; requires A/A"
	@echo "    make e2e-rage128ps-defer-ab BASELINE_SUMMARY=...  queue treatment; requires A/A"
	@echo "    make e2e-rage128ps-async-busy-aa  3+3 busy-host submit/retire calibration"
	@echo "    make e2e-rage128ps-async-busy-ab BASELINE_SUMMARY=...  async treatment; requires A/A"
	@echo "    make e2e-rage128ps-chain-busy-aa  3+3 busy-host ordered-chain calibration"
	@echo "    make e2e-rage128ps-chain-busy-ab BASELINE_SUMMARY=...  chain treatment; requires A/A"
	@echo "    make sacrifice-lifecycle-gate  Sacrifice launch -> Finder -> authentic shutdown"
	@echo "    make sacrifice-fatal-frontier-gate  authenticate/extract the pre-3D MacPlay fatal"
	@echo "    make e2e-newworld-workload WORKLOAD=pinball-smoke [RUNS=N]  9.2.2 app/A-A"
	@echo "    make e2e-newworld-photoshop  Photoshop 9.2.2 v02.28 Coherent VM-on: launch, edit, Quit, shutdown"
	@echo "                        (native NVRAM on by default; NATIVE_NVRAM=off selects wire-off)"
	@echo "    make e2e-newworld-photoshop-vmoff  v02.28 VM-off first-launch smoke"
	@echo "                        (EXPECTED TO FAIL; #1882/#1897 framing superseded, legacy arm closed #1898)"
	@echo "    make e2e-newworld-jit-profile  bound host-exclusive NS_JIT_PROFILE A/A + A/B campaign"
	@echo "    make e2e-newworld-photoshop-aa RUNS=3  A-A: same treatment on BOTH runs (calibration/"
	@echo "                        noise-floor check) -- NOT a real A/B; see -ab below for that"
	@echo "    make e2e-newworld-appleworks private AppleWorks 6.2 word-processing workload"
	@echo "    make e2e-newworld-appleworks-aa RUNS=3  A-A calibration (see -photoshop-aa note above)"
	@echo "    make e2e-newworld-appleworks-ab AB_ENV=... AB_A=... AB_B=... RUNS=3"
	@echo "                        A-B: AB_ENV toggles between AB_A and AB_B across runs -- the actual"
	@echo "                        comparison; -aa above deliberately does NOT vary the env"
	@echo "    make e2e-newworld-workload-ab WORKLOAD=... AB_ENV=... AB_A=0 AB_B=1 RUNS=3  (A-B, see above)"
	@echo "    make e2e-newworld-restart  Repeated same-PID Finder Restart gate (--cycles=2,"
	@echo "                        9.2.1-era v02.27 newworld-e2e profile; outside v02.28 native-NVRAM gates)"
	@echo "    make e2e-newworld-persistence  Guest file survives shutdown + same-disk reboot"
	@echo "    make e2e-newworld-native-install  UNPACKAGED native 9.2.2 ISO install, direct SheepShaver"
	@echo "                        binary -- no SheepStation involved. See e2e-siliconsheep-install below"
	@echo "                        for the packaged app's own install gate; the two are different targets"
	@echo "                        testing different binaries, despite the similar names."
	@echo "    make e2e-installed-target SYSTEM=<disk>  Boot an INSTALLED 9.2.2 disk on its own (headless,"
	@echo "                        product profile + default VM policy): READY, matching [VM-STATE], \$$AF0 clean, no alert."
	@echo "                        The supported second half of install-then-boot; never a copied rig (#2642)"
	@echo "    make e2e-hilite-persistence SYSTEM=<disk>  Appearance Highlight Color -> Restart -> fresh"
	@echo "                        launch, reading HiliteRGB each step (#2681; wire-OFF: --negative-control)"
	@echo "    make e2e-siliconsheep-install  THE packaged install gate: SheepStation .app native install"
	@echo "                        + restart + recovery lifecycle"
	@echo "    make e2e-siliconsheep-native-install  Alias for e2e-siliconsheep-install (same target,"
	@echo "                        same recipe) -- NOT the same as e2e-newworld-native-install above,"
	@echo "                        which builds no SheepStation app at all"
	@echo "    make e2e-siliconsheep-import  Packaged managed 9.2.2 disk import + restart lifecycle"
	@echo "    make e2e-siliconsheep-optical Packaged runtime CD insert/persist/eject lifecycle"
	@echo "    make e2e-software-stage       Live gate: staged catalogue software LAUNCHES in the guest"
	@echo "    make e2e-siliconsheep-shared-folder  Packaged ExtFS file round trip + Restart"
	@echo "    make e2e-siliconsheep-exchange-disk  Managed disk offline transfer + Restart"
	@echo "    make e2e-siliconsheep-removable-import  External ATA/APM image import + Restart"
	@echo "    make e2e-installer-canary INSTALLER_CANARY_SEED=<disk>  Packaged installer race A/B"
	@echo "    make e2e-golden-path           THE golden path: 9.2 through the Console (staged)"
	@echo "    make e2e-siliconsheep-webview  Packaged first-user WebView + 9.2.2 lifecycle"
	@echo "    make e2e-siliconsheep-combined-compat  Legacy combined-disk compatibility lifecycle"
	@echo "    make e2e-pram-roundtrip  PRAM survives shutdown+reboot (isolated NVRAM home)"
	@echo "      E2E_NEWWORLD_ARGS='--ab-env GATE --ab-kind timing' RUNS=3  Observer-free 3+3 A/B"
	@echo "      E2E_NEWWORLD_ARGS='--ab-pref PREF --ab-kind timing --host-exclusive' RUNS=3  Quiet-host preference A/B"
	@echo "      E2E_NEWWORLD_ARGS='--ab-env GATE --ab-kind control' RUNS=1 Diagnostic 1+1 (no timing claim)"
	@echo "    make e2e-bench      Speedometer benchmark + perf-history export"
	@echo "    make e2e-workload   Workload run"
	@echo "    make e2e-disk-repair  #840 auto-confirm Disk First Aid completed-alert gate"
	@echo "    make e2e-hle-disk   #1010 HLE .Disk volume: mount + icon + Desktop DB + ExtFS"
	@echo "    make e2e-writable-volumes  #1012 runtime attach + disc coexistence + coherence window"
	@echo "    make e2e-test       Offline harness tests (fast lane on macOS)"
	@echo "    make e2e-test-host-integration  Run the separate native host fixtures"
	@echo "                        (no emulator/GUI/assets needed, ~5s). For an actual boot use"
	@echo "                        e2e (smoke) or e2e-golden-path above."
	@echo "    make e2e-clean      Remove the harness venv"
	@echo ""
	@echo "  NewWorld / NewSheep boots + frontier:"
	@echo "    tools/sheep profiles          What launch bundles exist and what each needs"
	@echo "    tools/sheep boot --profile P  Preflighted boot through the slot protocol"
	@echo "    tools/sheep reap [--list]     Release stale slots (--list for read-only census)"
	@echo "    make frontier-check  Boot heavy-baseline + heavy-frontier, assert the checkpoint"
	@echo "    make nw-northstar    NewWorld north-star assertion"
	@echo "    make cfm-contract-gate     CFM publish-contract gate"
	@echo "    make of-audit        OF-CI completeness + faithfulness vs a real-Apple OF dump"
	@echo "    make bootstate-diff  Boot-state divergence detector"
	@echo "    make inspect-rom ROM=\"/path/to/Mac OS ROM\"   Offline ROM inspection"
	@echo "    make ui-dump         Guest UI introspection snapshot"
	@echo ""
	@echo "  Benchmark:"
	@echo "    cd rom-harness && make bench                     Quick per-instruction ns"
	@echo "    cd rom-harness && make bench BARGS=--save-baseline=/tmp/b.txt   Save baseline"
	@echo "    cd rom-harness && make bench BARGS=--compare=/tmp/b.txt         Compare after change"
	@echo ""
	@echo "  Run directly:"
	@echo "    ./src/Unix/SheepShaver                           Normal boot (your own prefs)"
	@echo "    NS_JIT_VERIFY=1 ./src/Unix/SheepShaver           Differential JIT verification"
	@echo "    ./src/Unix/SheepShaver 2>/tmp/jit.log            Capture JIT miss report on exit"
	@echo "    make kill            Refuses kill-by-name (exit 2; use tools/ss-reap.sh for stale slots)"
	@echo ""
	@echo "  LINUX-ONLY (upstream's Xvfb dev harness — these do NOT work on macOS, and"
	@echo "  'ensure-prefs' would overwrite a prefs file with /workspace/tmp paths):"
	@echo "    make run / run-jit / run-tmux / run-jit-tmux / screenshot"
	@echo "    make tmux-attach / tmux-log / tmux-stop"
	@echo "    On macOS use 'make boot' (slot-isolated) or launch the binary directly."
	@echo ""
	@echo "  See also: CONTRIBUTING.md, SheepShaver/tools/README.md (the tooling index),"
	@echo "            docs/newworld-boot/HEAVY-BOOT-GUIDE.md, docs/TESTING.md"

# ---------------------------------------------------------------------------
# The `sheep` front door (#355). One entry point for setup + launch; it WRAPS
# ss-slot-boot.sh rather than replacing it, so the slot protocol stays authoritative.
# Pass extra args with SHEEP_ARGS=..., e.g. make boot SHEEP_ARGS='--profile heavy-baseline'.
# ---------------------------------------------------------------------------
sheep:
	@tools/sheep $(SHEEP_ARGS)

doctor:
	@tools/sheep doctor $(SHEEP_ARGS)

setup:
	@tools/sheep setup $(SHEEP_ARGS)

boot:
	@tools/sheep boot $(SHEEP_ARGS)

# Offline tests for the launch substrate, plus test_apm_tool.py -- which existed but was
# wired into NOTHING, so nobody ever ran it. Stdlib unittest: no venv, no assets, no GUI.
test-nk-dr-seam-manifest:
	@cd tools && python3 -m unittest test_nk_dr_seam_manifest \
	    test_nk_dr_rac_scheduler_save_manifest \
	    test_nk_dr_stack_transition_inventory test_nk_dr_stack_transition_runtime_table \
	    test_nk_dr_stack_transition_observer

# Focused gate for the observer-only DR boundary state (#1081): the pure state
# machine plus the source firewall that keeps it out of production paths.
test-nk-dr-boundary-state:
	@$(MAKE) -C src/machine test_nk_dr_boundary_state
	@./src/machine/test_nk_dr_boundary_state
	@cd tools && python3 -m unittest test_nk_dr_boundary_state_scope

# ---------------------------------------------------------------------------
# THE tool-tests CI lane (#1326). This target IS the list; .github/workflows/
# tool-tests.yml calls it and names no modules of its own.
#
# WHY: the workflow used to carry a hand-written copy of the module names, and
# a hand-written copy drifts in BOTH directions without anyone noticing. Both
# directions were measured on c8617a3c6: test_jit_chain_site_safety was in this
# Makefile and in NO workflow, so it stayed RED from 4919cd5ba until #1332 with
# no job that could ever have run it; and eleven modules were in the workflow
# and in no Makefile target, so a dev-machine run could not reproduce CI. One
# list cannot drift from itself.
#
# NOT the same set as test-sheep: this lane runs on a Linux x86_64 self-hosted
# runner with no proprietary assets and no GUI, so it is the assets-free subset
# plus the QEMU-rig and slot suites that test-sheep does not carry. The gap
# between the two is policed by test_tool_test_runner_inventory.py, not by
# anyone remembering.
#
# NO KNOWN REDS, and nothing here is masked (no `-` prefix, no
# continue-on-error). test_c5_ptch_observer's five source-contract seams were
# adjudicated in #1328 -- all five verdict (a), the seams moved in branch-local
# commit 5908b9b89 and this was the one module whose assertions were not moved
# with them -- and now name the successor seams. Any red in this lane is a new
# regression; do not add a mask, add an adjudication.
#
# #1675: no tool unit may queue on the REAL machine-wide boot lease. Several
# modules here shell out to ss-slot-boot.sh with a fake emulator; they arbitrate
# nothing on this host, but the wrapper still waits on
# $$NS_HOST_EXCLUSIVE_ROOT/lock, so another agent's --exclusive boot made them
# time out and the tier scored a contention stall as a code regression (6 cases).
# NS_HOST_EXCLUSIVE_ROOT points the lane at a path nothing creates --
# wait_for_host_exclusive returns immediately when the lock directory is absent --
# and the empty token stops an inherited parent token pulling a test back onto the
# host lease. NS_BOOT_SHARED_ROOT (with a high NS_BOOT_SHARED_MAX, so parallel modules never
# queue on each other) keeps `sheep boot`'s shared token (2026-11-08) off the real pool.
# NS_GATES_LOCK_ROOT keeps a measurement's gate-hold (ns-host-lease) off the real gate lock.
# NS_BOOT_LOCK_ROOT does the same for the ns-boot-lock.sh exclusive lock,
# which `ss-slot-boot.sh --exclusive` also waits on since the #2269 follow-up. This is NOT a mask: it removes a false dependency, it does not
# suppress a result. A module that means to test the lease itself
# (test_slot_boot_dry_run) sets its own root and overrides this.
#
# TOOL_UNITTEST_RUNNER is empty by default, so plain `make` stays serial.
# PR and main-push CI select four-worker fanout; nightly scheduled CI and manual
# `tool-workers=1` stay serial for cross-module state coverage. tools/gates.sh also sets this prefix to tools/unittest_fanout.py
# for its local observer-tools gate: the same module list, one process per module,
# N at a time, output kept in list order. It sits AFTER the environment
# assignments so every module inherits them, and the literal
# `python3 -m unittest -v` text stays on the line for the parsers that read it
# (test_env_catalogue_parity, test_tool_test_runner_inventory,
# tools/makefile_list_edit.py). It does not change WHICH modules run; it gives up
# only the one-interpreter, list-order execution retained by serial routes.
TOOL_UNITTEST_RUNNER ?=

# These MUST stay on the recipe line rather than becoming `test-tools-ci: export`
# lines above the target: test_env_catalogue_parity.target_recipe() keys on the
# FIRST line matching `^test-tools-ci:`, so a target-specific variable line makes
# it read an empty recipe and the catalogue-parity route silently stops being
# checked. That regression was caught here on this very change.
test-tools-ci: test-addresses-tsv test-claim-references test-handoff-freshness test-pragmatic-controls
	@tmp="$$(mktemp -d "$${TMPDIR:-/tmp}/ns-tool-units.XXXXXX")"; trap 'rm -rf "$$tmp"' EXIT; cd tools && NS_HOST_EXCLUSIVE_ROOT="$$tmp/no-host-lease" NS_HOST_EXCLUSIVE_TOKEN= NS_BOOT_LOCK_ROOT="$$tmp/no-boot-lock" NS_BOOT_FLOCK_ROOT="$$tmp/boot-flock" NS_BOOT_SHARED_ROOT="$$tmp/boot-shared" NS_BOOT_SHARED_MAX=64 NS_GATES_LOCK_ROOT="$$tmp/gates-lock" NS_GUI_LOCK_ROOT="$$tmp/gui-lock" $(TOOL_UNITTEST_RUNNER) python3 -m unittest -v \
	    test_ss_screen_verdict test_ss_visual_capture_region \
	    test_input_phase test_input_phase_sdl test_input_lockout_sdl test_env_catalogue_parity test_paged_read_phase test_vm_verify_exit_contract test_cursor_lowmem_exit_contract test_exit_ramdump_order test_exit_dump_guest_reads test_usb_absolute_observation test_native_input_observer test_timed_ram_dump test_exc_range_receipt test_decode_trace test_cfm_contract_launch_owner test_sdl2_mainthread_contract test_sdl3_main_sync test_sdl2_finder_handoff \
	    test_sheep_assets test_sheep_profiles test_sheep_preflight test_sheep_boot_argv test_sheep_doctor_remedies test_sheep_media test_sheep_preformat test_sheep_runs test_rom_media test_rom_media_overflow test_rom_media_partitions test_ss_determinism_diff test_ns_load_ab \
	    test_display_gate_consistency test_native_display_modes test_video_call_context test_graduated_gate_consistency test_jit_observer_gate_consistency test_jit_blr_fp_cache test_dispatch_observe_mask_source test_ss_fastpath \
	    test_interp_trace_gate_consistency test_cpu_state_snapshot test_native_transition_producer test_passive_caller_observer passive-caller-native-fixture.test_native_fixture passive-caller-chain-fixture.test_chain_core passive-caller-chain-fixture.test_native_chain test_actual_tail_scalar test_wp4_dec_frame test_wp4_program_witness test_lodr_value_journal test_wp4_follow_observer test_fatal_exit_dumps test_guest_instruction_mmu_scope test_nk_dr_boundary_state_scope \
	    test_jit_chain_site_safety test_jit_target_entry_ring test_wdef_native_observer_codegen test_loader_read_observer test_wdef_resource_observer_codegen test_rlwimi_bfi test_wp4_program_stimulus \
	    test_rage128ps_census_guest_exit test_rage128_3d_caps_contract test_rage128_prim_reject_contract test_rage128_pixel_ledger test_runtime_pc_probe \
	    test_test_rom test_file_mapping_first_failure test_disk_repair_memory test_fast_appletalk test_installer_psn_fix \
	    test_boot_progress test_r24_capture test_vm_trail_report test_ss_phase_score test_vmon_census test_apm_driver test_synthetic_ata_driver test_ns_hfs_disk_receipt test_ns_hfs_vm_off_delta \
	    test_craft_bootable_ata_disk test_apm_tool test_ddmin test_nk_dr_seam_manifest test_make_guest_tools_disc test_extension_copy test_guest_report_capacity \
	    test_nk_dr_stack_transition_inventory \
	    test_nk_dr_stack_transition_runtime_table \
	    test_nk_dr_stack_transition_observer \
	    test_vm_movem_fatal_bounds test_vm_census_arming \
	    test_packed_geometry_trace_snapshot \
	    test_c5_ptch_observer \
	    test_slot_verdict_retention test_slot_crash_report_retention test_slot_crash_class test_slot_term_route test_term_route_spawn_sites test_slot_dumpdone_wait test_slot_stop_after test_nvram_launch_fd test_arming_receipts test_gates_task_portable test_golden_path_gate test_golden_path_readiness test_external_control_receipt test_autogen \
	    test_qemu_rig_derive test_qemu_922_installer_media test_dumps_trim test_dumps_root \
	    test_qemu_supervise \
	    test_qemu_rig_probe_policy \
	    test_chrp_client_msr \
	    test_qemu_nk_dsi_census_match \
	    test_ss_ram_corruption_scan test_qemu_ladder922 test_qemu_wp4_program test_qemu_dec_api_shape test_qemu_wp4_program3 test_wp4_callback_order test_wp4_program_compare \
	    test_chrp_transition_custody test_chrp_transition_preexec test_ss_slot_retain \
	    test_qemu_postret_wiring test_vm_caller_continuation test_vm_execution_map \
	    test_vm_execution_map_sheep_wiring test_ui_auth test_selection_auth test_bridge_operands test_checkload_emulop_guard test_mem_scan_safe test_process_census test_jit_exit_census \
	    test_hle_guest_span test_clip_font_map test_clip_import_queue test_product_hle_buffers test_extfs_metadata_apfs test_extfs_save_trace test_extfs_probe_closes test_disk_probe_forks test_extfs_delete_open test_extfs_pb_safety test_shared_disk_owner test_native_pointer_trace test_sdl3_audio_guest_blocks test_shutdown_dialog_ready test_quiet_shutdown test_power_request_retry \
	    test_fmc_lanes_core test_saverec_return \
	    test_sigsegv_fault_path test_cpu_fault_null_snapshot \
	    test_ramtop_band_guard \
	    test_s1_lowmem_core test_pic_vwin_physical_shadow test_xlate_s3_pr1_wiring test_contract_tripwire test_wp3_arena_census test_wp3_stage1 test_wp3_rfi_notify_parity test_nk_kdp_identity_wiring \
	    test_boot_signature_provenance test_build_identity \
	    test_ns_loadgate test_ss_measurement_lease test_ns_flock test_ns_boot_lock test_host_subprocess_timeouts test_ns_host_lease test_siliconsheep_bundle_resources test_software_stage_unar test_ns_nvram_creator_cache \
	    test_slot_stale_profile_guard test_isa_fp_oracles \
	    test_slot_boot_dry_run test_rpc_optional_arg test_ati_metadata_read test_rpc_server_mem test_app_exception_trail test_sysinfo_physical_source test_rpc_multipeer_events test_rpc_hardening test_sdl3_managed_controls test_clip_utxt test_clip_sdl3 test_jit_conformance_pool test_check_jit_codegen test_format_versions test_audio_pause_bleed test_audio_cmfa test_mach_timer test_timer_rmvtime_uaf test_slirp_egress_and_dns test_slirp_reass_asan test_slot_testbench_verdict test_guest_tools_host_guard test_testbench_io test_multi_family_fuzz test_extfs_catalog test_extfs_multiroot test_extfs_dates test_extfs_security test_pef_traceback_scan test_ether_teardown test_sdl3_jis_iso_keycodes test_hw_cursor_color test_packaging_recipes test_l5_iosurface_frame test_seamless_live_toggle test_sound_input test_webcam_vdig

# The two suites that hold QMP sockets and open frame files, run with
# ResourceWarning fatal: a leaked descriptor there is a real defect in the
# campaign harness, not noise. Separate target because the flag must not apply
# to the rest, and because the workflow runs it BEFORE test-tools-ci. That
# lane carried #1328's red until it was adjudicated, and a step placed after it
# would never have run; keep the ordering so the next red cannot hide this one.
test-tools-ci-strict:
	@cd tools && python3 -W error::ResourceWarning -m unittest -v \
	    test_qemu_memory_persistence \
	    test_classic_ui_visual

# Generated-configure direct-addressing probes (27 autoconf/configure runs).
# Isolated from test-tools-ci so .github/workflows/configure-addressing.yml
# runs it only when autotools/addressing inputs change instead of on every PR
# and main push; keeping the dedicated target preserves CI/local parity.
test-configure-addressing:
	@cd tools && python3 -m unittest -v test_configure_addressing

# Every test_*.py in tools/ must be reachable from some runner. See the module
# header for why a shrink-only backlog rather than a one-shot cleanup.
test-tool-runner-inventory:
	@python3 tools/test_tool_test_runner_inventory.py

test-sheep: test-mac-trap-name
	@cd tools && python3 -m unittest \
	    test_sheep_assets test_sheep_profiles test_sheep_preflight test_sheep_boot_argv test_sheep_doctor_remedies test_sheep_media test_sheep_runs test_rom_media test_rom_media_overflow test_rom_media_partitions test_sheep_hfs test_sheep_preformat test_sheep_baseline test_sheep_lifecycle test_nvram_launch_fd test_golden_path_gate test_golden_path_readiness \
	    test_ss_screen_verdict test_ss_visual_capture_region \
	    test_display_gate_consistency test_video_call_context test_graduated_gate_consistency test_jit_observer_gate_consistency test_dispatch_observe_mask_source test_interp_trace_gate_consistency test_jit_chain_site_safety \
	    test_source_audit test_cpu_state_snapshot test_fatal_exit_dumps test_guest_instruction_mmu_scope test_nk_dr_boundary_state_scope test_newworld_machine_ownership \
	    test_host_force_quit_contract \
	    test_video_mode_policy test_native_display_modes test_heartbeat_site_consistency test_window_title test_sdl2_mainthread_contract \
	    test_ati_resolution_chain_probe \
	    test_jit_indirect_profile test_jit_invalidation_profile test_jit_dispatch_profile test_jit_phase_semantic_ledger test_jit_target_entry_ring test_wdef_native_observer_codegen test_loader_read_observer test_wdef_resource_observer_codegen \
	    test_apm_driver test_synthetic_ata_driver test_craft_bootable_ata_disk \
	    test_boot_progress test_apm_tool test_workload_inventory \
	    test_ss_trajdiff_store_predicate test_ss_tracedb_capture_qemu \
	    test_bundle_resources test_software_stage_unar test_nk_dr_seam_manifest test_nk_dr_rac_scheduler_save_manifest test_nk_dr_stack_transition_inventory \
	    test_nk_dr_stack_transition_runtime_table test_nk_dr_stack_transition_observer \
	    test_ss_reap_spare_live \
	    test_boot_signature_provenance test_slot_boot_dry_run test_slot_stale_profile_guard

# Keep the resolver's curated ABI names mechanically checked without requiring
# proprietary assets, a configured emulator, or the e2e Python environment.
test-mac-trap-name:
	@python3 tools/mac-trap-name.py --self-test

# SheepStation frontend unit tests (vitest) -- the behavioural half of the settings-policy gate
# whose source-text half lives in tools/test_video_mode_policy.py.
#
# NOT stdlib-only: this needs `pnpm install` in SheepStation/, which is why it is its own target
# rather than part of test-sheep. The repository-wide target below runs the broader `pnpm check`
# (typecheck, production UI build, Vitest, and Rust) when dependencies are installed and SAYS SO
# LOUDLY when they are not. A fresh clone must never be told a gate passed when it never executed.
SILICONSHEEP_DIR := $(CURDIR)/../SheepStation

test-siliconsheep-unit:
	@cd $(SILICONSHEEP_DIR) && pnpm test:unit

test-siliconsheep-unit-if-installed:
	@if [ -d "$(SILICONSHEEP_DIR)/node_modules/vitest" ]; then \
	    cd $(SILICONSHEEP_DIR) && pnpm test:unit; \
	else \
	    echo ""; \
	    echo "  !! SKIPPED: test-siliconsheep-unit (SheepStation/node_modules not installed)"; \
	    echo "  !! This gate did NOT run. To run it:  cd SheepStation && pnpm install"; \
	    echo "  !! then:  make -C SheepShaver test-siliconsheep-unit"; \
	    echo ""; \
	fi

# The named product smoke runs the complete frontend/Rust check, not only Vitest. Keep a direct
# target as well as the conditional wrapper: a maintainer can require it explicitly, while the
# repository-wide offline tier can still explain a fresh clone's missing one-time prerequisites.
test-siliconsheep-check:
	@cd $(SILICONSHEEP_DIR) && pnpm check

# Private Mac OS media makes these integration checks a variation, not part of the assets-free
# smoke. Naming the runner prevents #[ignore] from turning into forgotten or hand-only coverage.
test-siliconsheep-private-storage:
	@cd $(SILICONSHEEP_DIR) && pnpm test:private-storage

test-siliconsheep-check-if-installed:
	@if [ -d "$(SILICONSHEEP_DIR)/node_modules/vitest" ]; then \
	    cd $(SILICONSHEEP_DIR) && pnpm check; \
	else \
	    echo ""; \
	    echo "  !! SKIPPED: test-siliconsheep-check (SheepStation/node_modules not installed)"; \
	    echo "  !! This gate did NOT run. To run it:  cd SheepStation && pnpm install"; \
	    echo ""; \
	fi

test-siliconsheep-tour-if-installed:
	@if [ -d "$(SILICONSHEEP_DIR)/node_modules/vitest" ]; then \
	    cd $(SILICONSHEEP_DIR) && pnpm build:ui-test:app \
	        && ./test/webview/run-tour.sh --all-states; \
	else \
	    echo ""; \
	    echo "  !! SKIPPED: test-siliconsheep-tour (SheepStation/node_modules not installed)"; \
	    echo "  !! This gate did NOT run. To run it:  cd SheepStation && pnpm install"; \
	    echo ""; \
	fi

build: build-ss build-rom-harness

test-sdl2-link:
	@tools/sdl2-link-gate.sh

test-sdl2-link-vosf:
	@tools/sdl2-link-gate.sh --enable-vosf

test-sdl2-link-freshness:
	@tools/sdl2-link-freshness-test.sh

# --- build-ss: configure owns sources and libraries on every host ------------
# configure.ac now selects the AArch64 JIT on ARM64 Linux and macOS. Delegating
# to its generated Makefile prevents the old Linux fallback from hiding compile
# failures and then hand-linking an unrelated GTK/X11 library set.
BUILD_JOBS ?= $(shell getconf _NPROCESSORS_ONLN 2>/dev/null || echo 1)

video-ndrv-check:
	@python3 tools/gen_video_ndrv.py --check

ijit-runtime-link-audit:
	@grep -q '^IJIT_OWNER_SRCS = .*ijit_68k_owner_runtime.cpp' src/Unix/Makefile.in
	@grep -q '\$$(IJIT_OWNER_SRCS)' src/Unix/Makefile.in
	@test ! -f src/Unix/Makefile || { \
		grep -q '^IJIT_OWNER_SRCS = .*ijit_68k_owner_runtime.cpp' src/Unix/Makefile && \
		$(MAKE) -C src/Unix -pn | grep 'obj/ijit_68k_owner_runtime.o' >/dev/null; \
	} || { echo 'ERROR: configured Unix Makefile omits IJIT runtime; rerun autogen/configure' >&2; exit 1; }

# Separate build/gate measurement-lease hold was retired in #39; builds run without
# waiting on timing benchmarks (ns-load-ab's compiler census voids contaminated cells).
build-ss: video-ndrv-check ijit-runtime-link-audit

# Faster rebuilds (optional): configure once with the compiler drivers wrapped in
# tools/ns-ccache, using the configure block in the root README.md ("Standalone SheepShaver"),
# whose CC="$PWD/../../tools/ns-ccache gcc" CXX="$PWD/../../tools/ns-ccache g++" lets every
# checkout and worktree share one ccache. Plain CC="ccache gcc" does NOT share across worktrees:
# the build uses -g, so ccache hashes each checkout's directory (#2571). `brew install ccache`
# first; `sheep doctor` reports the configured compiler as `compile-cache`. This is per-checkout
# config state (not committed); a clean-tree rebuild drops from ~6s to ~0.5s once the cache is warm.
build-ss:
	@echo "=== Building SheepShaver (autoconf build owns the JIT) ==="
	@cd $(NS_DIR) && $(MAKE) -j$(BUILD_JOBS)
	@echo "Built: $(NS_BIN)"
	@echo ""
	@echo "TIP: Run tests with:  make test-jit    (JIT codegen gate)"
	@echo "     Quick benchmark:  cd rom-harness && make bench"
	@echo "     Boot emulator:    ./src/Unix/SheepShaver"

build-rom-harness:
	@echo "=== Building ROM harness ==="
	@cd rom-harness && $(MAKE)

build-rom-inspect:
	@echo "=== Building ROM inspector ==="
	@cd rom-inspect && $(MAKE)

# Inspect a ROM file: decode/type-detection by default. For #391's current
# ROM/ELF/allocation plan and ephemeral private-apply check, use --compat-plan.
#   make inspect-rom ROM="/path/to/Mac OS ROM"
inspect-rom: build-rom-inspect
	@./rom-inspect/rom-inspect "$(ROM)"

test-rom-compat-plan:
	@$(MAKE) -C rom-inspect test

# Slice 8's live, pre-guest production oracle. This is intentionally not part of
# test-all-offline: it needs the pinned NewWorld ROM and a logged-in GUI session.
test-rom-patch-parity: build-ss
	@tools/test-rom-patch-parity.sh "$(NW_ROM_PATH)"

test: test-opcodes test-jit test-rom
	@echo ""
	@echo "=== All tests complete ==="
	@echo ""
	@echo "TIP: For quick perf A/B, run:  cd rom-harness && make bench"
	@echo "     For differential JIT verify:  NS_JIT_VERIFY=1 ./src/Unix/SheepShaver"

# test-opcodes: DEFAULT mode = interpreter determinism (each vector run twice
# through the interpreter, REGDUMPs diffed).  This validates the interpreter, NOT
# the JIT codegen.  For codegen changes, use `make test-jit` (the real gate).
test-opcodes: build-ss
	@echo ""
	@echo "=== Interpreter Determinism Harness (does NOT exercise JIT codegen) ==="
	@cd jit-test && bash run.sh 2>&1 | grep "METRIC\|FAIL\|ERROR" | head -20
	@echo ""
	@echo "TIP: This only tests the interpreter. To test JIT codegen, run:"
	@echo "     make test-jit"

# G4 Hardware CPU Oracle (ppc-testresults.dat.bz2, MD5 3e29432abb6e21e625a2eef8cf2f0840):
# Stage A (interpreter) and Stage B (AArch64 JIT when enabled) against Gwenole Beauchesne's
# real PowerBook G4 (PPC 7410) ALU + VMX oracle (2,240,022 test cases).
test-powerpc:
	@$(MAKE) -C $(NS_DIR) test-powerpc
	@tmpdat="$$(mktemp "$${TMPDIR:-/tmp}/ppc-testresults.XXXXXX")"; \
	trap 'rm -f "$$tmpdat"' EXIT; \
	bunzip2 -c src/kpx_cpu/src/test/ppc-testresults.dat.bz2 > "$$tmpdat"; \
	if command -v md5sum >/dev/null 2>&1; then \
	    got_md5="$$(md5sum "$$tmpdat" | awk '{print $$1}')"; \
	else \
	    got_md5="$$(md5 -q "$$tmpdat")"; \
	fi; \
	if [ "$$got_md5" != "3e29432abb6e21e625a2eef8cf2f0840" ]; then \
	    echo "ERROR: decompressed ppc-testresults.dat MD5 mismatch: $$got_md5 (expected 3e29432abb6e21e625a2eef8cf2f0840)" >&2; \
	    exit 1; \
	fi; \
	echo "=== test-powerpc Stage A (interpreter, MD5=$$got_md5) ==="; \
	./$(NS_DIR)/test-powerpc "$$tmpdat" || exit $$?; \
	if grep -Eq '(-DUSE_AARCH64_JIT|-DUSE_JIT)' $(NS_DIR)/Makefile || grep -Eq '^#define (USE_AARCH64_JIT|PPC_ENABLE_JIT) 1' $(NS_DIR)/config.h; then \
	    echo "=== test-powerpc Stage B (JIT, MD5=$$got_md5) ==="; \
	    ./$(NS_DIR)/test-powerpc --jit "$$tmpdat"; \
	else \
	    echo "=== test-powerpc Stage B (JIT): SKIPPED (JIT disabled in $(NS_DIR)/Makefile) ==="; \
	fi

# hb_tick has no return-value API because its diagnostic text is the product.
# Exercise the real stderr boundary so formatting or rule drift cannot leave a
# print-only demo looking green while its promised warning has disappeared.
$(HEARTBEAT_TEST): tools/hb-test.cpp $(JIT_DIR)/jit-heartbeat.hpp
	@$(JIT_CXX) $(HEARTBEAT_CXXFLAGS) $(JIT_INCLUDES) -o $@ $<

test-heartbeat: $(HEARTBEAT_TEST)
	@./$(HEARTBEAT_TEST)

# test-instrument-liveness: #1256 + #1317 regression gate. NS_M18_REACH,
# NS_M18_TRACE_68K and NS_PROBE_PC must SAY SO when their own host lane never ran,
# must stay completely silent when unset, and must refuse NS_M18_REACH=0 instead of
# silently arming the block-observer bank. Runs the real binary through the
# NS_TEST_HEX harness (no ROM, no disk, no GUI, ~1s) and reads its stderr --
# deliberately NOT a source-text assertion, which would pass with the printing branch
# deleted. TWO vehicles: NS_TEST_JIT=0 (interpreter lane, #1256) and NS_TEST_JIT=1
# (direct-drive JIT lane, #1317 -- that one never calls execute() at all, so it needs
# its own arm site and was totally silent before).
test-instrument-liveness: build-ss
	@python3 tools/test_instrument_liveness_verdicts.py

# test-jit: the JIT correctness gate.  Runs every vector through BOTH the
# interpreter (reference) and the aarch64 JIT, and diffs the REGDUMPs
# (NS_HARNESS_MODE=jit).  THIS is what proves a codegen change is correct —
# run it on every change to ppc-jit.cpp.  Includes the RA register-pressure /
# eviction stress vector (lmw_stmw_wide).
# cfm-contract-gate: #101 CFM-publish contract ACCEPTANCE gate (TDD-for-the-fix).
# Asserts the FAITHFUL producer-side outcome — NameRegistryLib present in the
# producer's CFM ROM-registry store S — which is POKE-IMMUNE (NS_M18_CFM_CONNECT
# forges $ABE9 downstream and cannot green this). RED until the faithful trigger
# lands; the merge gate for the faithful-fix slice + the regression guard.
# See tools/cfm-contract-gate.sh + docs/archive/2026-07/planning/newsheep/2026-07-01-cfm-publish-contract.md.
cfm-contract-gate: build-ss
	@bash tools/cfm-contract-gate.sh

.PHONY: test-jit-retry-sc-reuse
test-jit-retry-sc-reuse: build-ss
	@python3 jit-test/run-retry-sc-reuse.py --binary src/Unix/SheepShaver

# Every arm pins NS_JIT_CONTENT_REUSE=0 (#2601, default on since 2026-10-25).
# Why: the stale-owner phases assert the reuse-OFF chain-owner mechanisms, i.e.
# that a dead source's outgoing site is re-patched (legacy control arm) or
# reclaimed by stale-owner recycling (sites_stale_recycled > 0). With reuse on,
# retire already reverts and releases that site, so the guest-visible result is
# the same but those mechanism counters stay 0 and the control arm cannot be
# expressed. Reuse-on chain lifecycle (revert/release/re-register, retarget) is
# covered by test-jit-content-reuse, not here; this pin does not establish that.
test-jit-chain-invalidation: build-ss
	@case "$$(uname -m)" in \
		arm64|aarch64) \
			chain_log="$$(mktemp -t ss-jit-chain.XXXXXX)"; \
			chain_ok=1; \
			for skip_stale in 0 default 1 no-recycle no-recycle-mode2 recycle recycle-mode2 index-mode0 index-mode2 front-off retry-line-unset retry-line-off retry-line-on; do \
				case "$$skip_stale" in \
					default) skip_stale_arg= ;; \
					front-off) skip_stale_arg='NS_JIT_BLOCK_FRONT_CACHE=0' ;; \
					no-recycle) skip_stale_arg='NS_JIT_CHAIN_SKIP_STALE_OWNER=1 NS_JIT_CHAIN_RECYCLE_STALE_OWNER=0' ;; \
					no-recycle-mode2) skip_stale_arg='NS_JIT_CHAIN_SKIP_STALE_OWNER=1 NS_JIT_CHAIN_RECYCLE_STALE_OWNER=0 NS_JIT_INVALIDATION_INDEXED=2' ;; \
					recycle) skip_stale_arg='NS_JIT_CHAIN_SKIP_STALE_OWNER=1 NS_JIT_CHAIN_RECYCLE_STALE_OWNER=1 NS_JIT_CHAIN_OWNER_PROFILE=1' ;; \
					recycle-mode2) skip_stale_arg='NS_JIT_CHAIN_SKIP_STALE_OWNER=1 NS_JIT_CHAIN_RECYCLE_STALE_OWNER=1 NS_JIT_CHAIN_OWNER_PROFILE=1 NS_JIT_INVALIDATION_INDEXED=2' ;; \
					index-mode0) skip_stale_arg='NS_TEST_JIT_INDEX_PARITY=1 NS_JIT_INVALIDATION_INDEXED=0' ;; \
					index-mode2) skip_stale_arg='NS_TEST_JIT_INDEX_PARITY=1 NS_JIT_INVALIDATION_INDEXED=2' ;; \
					retry-line-unset) skip_stale_arg='NS_TEST_JIT_RETRY_LINE_INDEX=1 NS_JIT_INVALIDATION_INDEXED=2 NS_JIT_INVALIDATION_SHADOW_AUDIT=1' ;; \
					retry-line-off) skip_stale_arg='NS_TEST_JIT_RETRY_LINE_INDEX=1 NS_JIT_RETRY_LINE_INDEX=0 NS_JIT_INVALIDATION_INDEXED=2 NS_JIT_INVALIDATION_SHADOW_AUDIT=1' ;; \
					retry-line-on) skip_stale_arg='NS_TEST_JIT_RETRY_LINE_INDEX=1 NS_JIT_RETRY_LINE_INDEX=1 NS_JIT_INVALIDATION_INDEXED=2 NS_JIT_INVALIDATION_SHADOW_AUDIT=1' ;; \
					*) skip_stale_arg=NS_JIT_CHAIN_SKIP_STALE_OWNER=$$skip_stale ;; \
				esac; \
				incoming_modes=unset; \
				case "$$skip_stale" in retry-line-*) incoming_modes='unset 0 1' ;; esac; \
				for incoming in $$incoming_modes; do \
					incoming_arg=; [ "$$incoming" = unset ] || incoming_arg=NS_JIT_RETRY_SC_INCOMING_DISPATCH=$$incoming; \
				env -u NS_JIT_CHAIN_SKIP_STALE_OWNER -u NS_JIT_CHAIN_RECYCLE_STALE_OWNER -u NS_JIT_RETRY_SC_INCOMING_DISPATCH -u NS_JIT_RETRY_LINE_INDEX $$incoming_arg $$skip_stale_arg NS_JIT_CONTENT_REUSE=0 NS_TEST_HEX=60000000 NS_TEST_DUMP=1 NS_TEST_JIT=1 \
				NS_TEST_JIT_CHAIN_INVALIDATION=1 \
				./src/Unix/SheepShaver --config e2e/config/test.prefs.template \
				>"$$chain_log" 2>&1; chain_status=$$?; \
				pass_count="$$(grep -c '^\[JIT-CHAIN-SELFTEST\] PASS$$' "$$chain_log" || true)"; \
				front_count="$$(grep -c '^\[JIT-BLOCK-FRONT\] validated RAM lookup cache enabled' "$$chain_log" || true)"; \
				front_ok=1; \
				case "$$skip_stale" in retry-line-unset|retry-line-off|retry-line-on) \
					[ "$$(grep -c '^\[JIT-RETRY-LINE-SELFTEST\] PASS ' "$$chain_log" || true)" -eq 1 ] || front_ok=0; \
					! grep -q '^\[JIT-INVALIDATION-SHADOW\] FAIL' "$$chain_log" || front_ok=0 ;; esac; \
				case "$$skip_stale" in default) [ "$$front_count" -eq 1 ] || front_ok=0 ;; front-off) [ "$$front_count" -eq 0 ] || front_ok=0 ;; esac; \
				if [ "$$chain_status" -ne 0 ] || [ "$$pass_count" -ne 1 ] || [ "$$front_ok" -ne 1 ]; then \
					echo "METRIC chain_invalidation=0 arm=$$skip_stale incoming=$$incoming exit=$$chain_status pass_markers=$$pass_count"; \
					cat "$$chain_log"; echo "CHAIN-FAILURE-LOG $$chain_log"; chain_ok=0; break 2; \
				fi; \
				done; \
			done; \
			if [ "$$chain_ok" -eq 1 ]; then \
				echo "METRIC chain_invalidation=1"; \
			else \
				exit 1; \
			fi; \
			rm -f "$$chain_log" ;; \
		*) echo "METRIC chain_invalidation=skipped (requires native arm64)" ;; \
	esac

test-jit-chrp-chain-entry: build-ss
	@case "$$(uname -m)" in \
		arm64|aarch64) \
			for mode in 1 0 unset invalid; do \
				log="$$(mktemp -t ss-chrp-chain.XXXXXX)"; \
				if [ "$$mode" = unset ]; then gate='-u NS_CHRP_TRANSITION_RECEIPT'; else gate="NS_CHRP_TRANSITION_RECEIPT=$$mode"; fi; \
				env $$gate NS_TEST_HEX=60000000 NS_TEST_DUMP=1 NS_TEST_JIT=1 NS_TEST_JIT_CHRP_CHAIN_ENTRY=1 \
					./src/Unix/SheepShaver --config e2e/config/test.prefs.template >"$$log" 2>&1; rc=$$?; \
				test "$$rc" -eq 0 && test "$$(grep -c '^\[JIT-CHRP-CHAIN-SELFTEST\] PASS$$' "$$log")" -eq 1 || { cat "$$log"; rm -f "$$log"; exit 1; }; \
				rm -f "$$log"; \
			done; \
			echo 'JIT CHRP chain-entry emitted-code controls: PASS (ON/OFF/unset/malformed)' ;; \
		*) echo 'JIT CHRP chain-entry emitted-code controls: SKIP (requires native arm64)' ;; \
	esac

# Builds three private worktrees and executes the generated chain-entry fixture
# against a clean parent revision plus two expected-red emitter mutations. This
# is deliberately opt-in: it is a native synthetic test, not the regular JIT
# differential gate and never launches a guest.
.PHONY: test-jit-chrp-chain-entry-mutations
test-jit-chrp-chain-entry-mutations:
	@test -n "$(JIT_CHRP_MUTATION_REVISION)" || { echo "REJECT: set JIT_CHRP_MUTATION_REVISION to the fixture commit"; exit 2; }
	@test -n "$(JIT_CHRP_MUTATION_ARTIFACTS)" || { echo "REJECT: set JIT_CHRP_MUTATION_ARTIFACTS to a fresh receipt directory"; exit 2; }
	@python3 tools/test_jit_chrp_chain_entry_mutations.py --source .. \
		--revision "$(JIT_CHRP_MUTATION_REVISION)" --artifacts "$(JIT_CHRP_MUTATION_ARTIFACTS)"

# #2601: one private worktree; baseline plus four expected-red mutants of the
# content-reuse key elements (memcmp, generation, retire-time outgoing revert,
# MMIO eligibility). Opt-in native synthetic test; never launches a guest.
.PHONY: test-jit-content-reuse-mutations
test-jit-content-reuse-mutations:
	@test -n "$(JIT_CONTENT_REUSE_MUTATION_ARTIFACTS)" || { echo "REJECT: set JIT_CONTENT_REUSE_MUTATION_ARTIFACTS to a fresh receipt directory"; exit 2; }
	@python3 tools/test_jit_content_reuse_mutations.py --source .. \
		--revision "$(or $(JIT_CONTENT_REUSE_MUTATION_REVISION),HEAD)" --artifacts "$(JIT_CONTENT_REUSE_MUTATION_ARTIFACTS)"

test-jit-invalidation-profile:
	@profile_test="$$(mktemp -t ss-jit-invalidation-profile.XXXXXX)"; \
	trap 'rm -f "$$profile_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -I src/include -o "$$profile_test" \
		src/jit_invalidation_profile_test.cpp && "$$profile_test"

# InterruptFlags RMW helpers (src/Unix/interrupt_flag_atomics.h): threads own
# disjoint bits and or/and them; a lost or revived bit is a lost interrupt.
# Built -O2 with the helpers forced out of line so each RMW stays a real call.
# A separate prerequisite line keeps the long test-jit list untouched.
.PHONY: test-interrupt-flag-atomics
test-jit: test-interrupt-flag-atomics
test-interrupt-flag-atomics:
	@ifa_test="$$(mktemp -t ss-interrupt-flag-atomics.XXXXXX)"; \
	trap 'rm -f "$$ifa_test"' EXIT; \
	c++ -std=c++17 -O2 -Wall -Wextra -Werror -pthread -I src -o "$$ifa_test" \
		src/interrupt_flag_atomics_test.cpp && "$$ifa_test"

test-phase-ledger-state:
	@phase_test="$$(mktemp -t ss-phase-ledger-state.XXXXXX)"; \
	trap 'rm -f "$$phase_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -I src -o "$$phase_test" \
		src/phase_ledger_state_test.cpp && "$$phase_test"

# #3646 D9: header-only FE06 segment digest state (src/Unix/fe06_segment_digest_state.h).
test-fe06-segment-digest-state:
	@fe06_test="$$(mktemp -t ss-fe06-segment-digest.XXXXXX)"; \
	trap 'rm -f "$$fe06_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -I src -o "$$fe06_test" \
		src/fe06_segment_digest_state_test.cpp && "$$fe06_test"

test-post-makeready-join-state:
	@join_test="$$(mktemp -t ss-post-makeready-join.XXXXXX)"; \
	trap 'rm -f "$$join_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -I src -o "$$join_test" \
		src/post_makeready_join_state_test.cpp && "$$join_test"
	@tail_test="$$(mktemp -t ss-vm-postinit-tail.XXXXXX)"; \
	trap 'rm -f "$$tail_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -I src -o "$$tail_test" \
		src/vm_postinit_semantic_tail_test.cpp && "$$tail_test"
	@payload_test="$$(mktemp -t ss-vm-payload-outcome.XXXXXX)"; \
	trap 'rm -f "$$payload_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -I src -o "$$payload_test" \
		src/vm_payload_outcome_state_test.cpp && "$$payload_test"
	@python3 tools/test_vm_payload_outcome_source.py
	@python3 tools/test_vm_payload_return_receipt.py
	@python3 tools/test_post_makeready_join_source.py
	@python3 tools/test_jit_fast_dispatch_canonical_handoff.py
	@$(MAKE) -C src/machine test_guest_instruction_jit_live >/dev/null
	@src/machine/test_guest_instruction_jit_live

.PHONY: test-bootstack-resource-contract
test-bootstack-resource-contract:
	@$(MAKE) -C src/machine test_bootstack_resource_contract test_bootstack_resource_runtime >/dev/null
	@src/machine/test_bootstack_resource_contract
	@src/machine/test_bootstack_resource_runtime 0 positive
	@src/machine/test_bootstack_resource_runtime 1 positive
	@src/machine/test_bootstack_resource_runtime 1 missing-writer
	@src/machine/test_bootstack_resource_runtime 1 mismatch
	@python3 tools/test_bootstack_resource_runtime_mutations.py
	@python3 tools/test_bootstack_resource_coupling.py

test-boot-ladder-state:
	@ladder_test="$$(mktemp -t ss-boot-ladder-state.XXXXXX)"; \
	trap 'rm -f "$$ladder_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -I src -o "$$ladder_test" \
		src/boot_ladder_state_test.cpp && "$$ladder_test"
	@python3 tools/test_boot_ladder_source.py

# #1650: NS_EXTFS_DISK_UNIT62 admission rules and the .Disk call census (header-only logic).
test-extfs-unit62-state:
	@u62_test="$$(mktemp -t ss-extfs-unit62-state.XXXXXX)"; \
	trap 'rm -f "$$u62_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -Werror -I src/include -o "$$u62_test" \
		src/extfs_unit62_state_test.cpp && "$$u62_test"

test-boot3-tail-reach:
	@tail_test="$$(mktemp -t ss-boot3-tail-reach.XXXXXX)"; \
	trap 'rm -f "$$tail_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -I src/kpx_cpu/src/cpu/ppc -o "$$tail_test" \
		src/kpx_cpu/src/cpu/ppc/boot3_tail_reach_test.cpp && "$$tail_test"
	@python3 tools/test_boot3_tail_reach_source.py

test-boot3-transaction-receipt:
	@tx_test="$$(mktemp -t ss-boot3-transaction.XXXXXX)"; \
	trap 'rm -f "$$tx_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -Werror -I src/kpx_cpu/src/cpu/ppc -o "$$tx_test" \
		src/kpx_cpu/src/cpu/ppc/boot3_transaction_receipt_test.cpp && "$$tx_test"
	@python3 tools/test_boot3_transaction_source.py

test-ijit-68k-owner:
	@owner_test="$$(mktemp -t ss-ijit-68k-owner.XXXXXX)"; \
	trap 'rm -f "$$owner_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -Werror -I src/kpx_cpu/src/cpu/ppc -o "$$owner_test" \
		src/kpx_cpu/src/cpu/ppc/ijit_68k_owner_test.cpp && "$$owner_test"

test-ijit-68k-owner-runtime:
	@runtime_test="$$(mktemp -t ss-ijit-68k-owner-runtime.XXXXXX)"; \
	trap 'rm -f "$$runtime_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -Werror -I src/kpx_cpu/src/cpu/ppc -o "$$runtime_test" \
		src/kpx_cpu/src/cpu/ppc/ijit_68k_owner_runtime.cpp \
		src/kpx_cpu/src/cpu/ppc/ijit_68k_owner_runtime_test.cpp && "$$runtime_test"
	@python3 tools/test_ijit_68k_owner_runtime_source.py

# ---------------------------------------------------------------------------
# SOURCE-SHAPE (STRUCTURAL) SUITES -- #1307 item 1.
#
# WHAT A GREEN RESULT HERE CERTIFIES: the named seams are still PRESENT in the
# source text, in the stated order, at the stated multiplicity. That is a real
# guard: it catches an accidental deletion or duplication of an observer seam.
#
# WHAT IT DOES NOT CERTIFY: that any seam executes, is reached on any arm
# (ROM x VM on/off x medium), or produces a correct value. A seam wrapped in
# `if (false)` passes every one of these. Never quote a green line from this
# target as evidence that a mechanism works -- that is the exact misreading
# #1307 was filed about.
#
# NOT part of test-all-offline, and deliberately so: two of its members already
# run inside that tier (test-c5-structural-call-receipt, test-nw-vm-range-adapter)
# and adding the rest would enlarge the share of the default gate that is
# structural rather than behavioural. This target exists so the category can be
# run, and read, as a category -- including the two members
# (test_c5_fetch_observer, test_file_mapping_gestalt_observer) that no tier runs.
test-source-shape:
	@cd tools && python3 -m unittest \
	    test_c5_fetch_observer \
	    test_c5_ptch_observer \
	    test_file_mapping_gestalt_observer \
	    test_memsize_c5_ordering \
	    test_nw_vm_range_adapter
	@python3 tools/test_c5_payload_landmark_census.py
	@python3 tools/test_c5_return_trajectory_latch.py
	@python3 tools/test_vm_activation_ledger_source.py
	@python3 tools/test_vm_activation_jit_boundaries.py

test-nw-vm-range-adapter:
	@# #1151 loose-ends: two source-contract suites that previously had NO runner.
	@# They pin the ptch420 range/provider OP_FIX_MEMTOP seams, including the
	@# `continuation != 0` symmetry between the two consumers (defence in depth --
	@# reachability of the unarmed match was never demonstrated).
	@python3 tools/test_nw_vm_range_adapter.py
	@python3 tools/test_memsize_c5_ordering.py

test-c5-structural-call-receipt:
	@receipt_test="$$(mktemp -t ss-c5-structural-receipt.XXXXXX)"; \
	trap 'rm -f "$$receipt_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -Werror -I src/kpx_cpu/src/cpu/ppc -o "$$receipt_test" \
		src/kpx_cpu/src/cpu/ppc/c5_structural_call_receipt_test.cpp && "$$receipt_test"
	@python3 tools/test_c5_ptch_observer.py

test-vm-activation-ledger:
	@ledger_test="$$(mktemp -t ss-vm-activation-ledger.XXXXXX)"; \
	trap 'rm -f "$$ledger_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -Werror -I src/kpx_cpu/src/cpu/ppc -o "$$ledger_test" \
		src/kpx_cpu/src/cpu/ppc/vm_activation_ledger_test.cpp && "$$ledger_test"
	@python3 tools/test_vm_activation_ledger_source.py
	@python3 tools/test_vm_activation_jit_boundaries.py

test-vm-first-interp-shadow-scalar-load-receipt:
	@receipt_test="$$(mktemp -t ss-vm-first-interp-shadow-scalar-load.XXXXXX)"; \
	trap 'rm -f "$$receipt_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -Werror -I src/kpx_cpu/src/cpu/ppc -I src/include -o "$$receipt_test" \
		src/kpx_cpu/src/cpu/ppc/vm_first_interp_shadow_scalar_load_receipt_test.cpp && "$$receipt_test"
	@python3 tools/test_vm_first_interp_shadow_scalar_load_source.py

test-c5-return-trajectory-latch:
	@latch_test="$$(mktemp -t ss-c5-return-latch.XXXXXX)"; \
	trap 'rm -f "$$latch_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -Werror -I src/kpx_cpu/src/cpu/ppc -o "$$latch_test" \
		src/kpx_cpu/src/cpu/ppc/c5_return_trajectory_latch_test.cpp && "$$latch_test"
	@python3 tools/test_c5_return_trajectory_latch.py

test-vm-selector-census:
	@python3 tools/test_vm_census_arming.py
	@census_test="$$(mktemp -t ss-vm-selector-census.XXXXXX)"; \
	trap 'rm -f "$$census_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -Werror -I src/kpx_cpu/src/cpu/ppc -o "$$census_test" \
		src/kpx_cpu/src/cpu/ppc/vm_selector_census_test.cpp && "$$census_test"

test-vm-walk-segments:
	@walk_test="$$(mktemp -t ss-vm-walk-segments.XXXXXX)"; \
	trap 'rm -f "$$walk_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -Werror -I src/kpx_cpu/src/cpu/ppc -o "$$walk_test" \
		src/kpx_cpu/src/cpu/ppc/vm_walk_segments_test.cpp && "$$walk_test"
	@c_test="$$(mktemp -t ss-vm-walk-segments-c.XXXXXX)"; \
	trap 'rm -f "$$c_test" "$$c_test.c"' EXIT; \
	printf '#include "vm_walk_segments.h"\nint main(void){struct NsVmWalkTrace w;ns_vm_walk_init(&w,3);ns_vm_walk_record(&w,3,0,1,0,0);ns_vm_walk_close(&w);return w.runs==1?0:1;}\n' > "$$c_test.c"; \
	cc -std=c99 -Wall -Wextra -Werror -I src/kpx_cpu/src/cpu/ppc -o "$$c_test" "$$c_test.c" && "$$c_test"

test-vm-return-values:
	@ret_test="$$(mktemp -t ss-vm-return-values.XXXXXX)"; \
	trap 'rm -f "$$ret_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -Werror -I src/kpx_cpu/src/cpu/ppc -o "$$ret_test" \
		src/kpx_cpu/src/cpu/ppc/vm_return_values_test.cpp && "$$ret_test"
	@c_test="$$(mktemp -t ss-vm-return-values-c.XXXXXX)"; \
	trap 'rm -f "$$c_test" "$$c_test.c"' EXIT; \
	printf '#include "vm_return_values.h"\nint main(void){struct NsVmRetCensus c;uint32_t s=3;ns_vm_ret_init(&c,&s,1);ns_vm_ret_arrival(&c,3,1,0);ns_vm_ret_return(&c,1);ns_vm_ret_finish(&c);return c.paired==1?0:1;}\n' > "$$c_test.c"; \
	cc -std=c99 -Wall -Wextra -Werror -I src/kpx_cpu/src/cpu/ppc -o "$$c_test" "$$c_test.c" && "$$c_test"

# WHY `ulimit -s 8192` (#1354 review, 2026-09-12): GNU make raises RLIMIT_STACK to the
# HARD limit for its recipes (64 MB on this host), so a test whose frame overflows an
# ordinary 8 MB stack passes here and SIGSEGVs for everyone who runs the binary directly
# or from a CI runner with a lower hard cap. That is exactly what this suite did until
# its census fixtures were moved to static storage. Pinning the ordinary limit makes the
# gate measure what a normal caller gets, so the regression cannot hide behind `make`.
test-vm-postret-trail:
	@ulimit -s 8192 2>/dev/null || true; \
	trail_test="$$(mktemp -t ss-vm-postret-trail.XXXXXX)"; \
	trap 'rm -f "$$trail_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -Werror -I src/kpx_cpu/src/cpu/ppc -o "$$trail_test" \
		src/kpx_cpu/src/cpu/ppc/vm_postret_trail_test.cpp && "$$trail_test"
	@c_test="$$(mktemp -t ss-vm-postret-trail-c.XXXXXX)"; \
	trap 'rm -f "$$c_test" "$$c_test.c"' EXIT; \
	printf '#include "vm_postret_trail.h"\nint main(void){struct NsTrailCensus t;uint32_t s=3,a=0xfffc;uint8_t y=0;ns_trail_init(&t,&s,&a,&y,1);ns_trail_arrival(&t,3,0xfffc,0x2d51b4,0x301000,1,1,0);ns_trail_return(&t,0);ns_trail_step(&t,0x301000);ns_trail_finish(&t);return (t.rts_match==1&&t.pred[0].occ[0].n==1)?0:1;}\n' > "$$c_test.c"; \
	cc -std=c99 -Wall -Wextra -Werror -I src/kpx_cpu/src/cpu/ppc -o "$$c_test" "$$c_test.c" && "$$c_test"

test-c5-payload-landmark-census:
	@census_test="$$(mktemp -t ss-c5-payload-landmarks.XXXXXX)"; \
	trap 'rm -f "$$census_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -Werror -I src/kpx_cpu/src/cpu/ppc -o "$$census_test" \
		src/kpx_cpu/src/cpu/ppc/c5_payload_landmark_census_test.cpp && "$$census_test"
	@python3 tools/test_c5_payload_landmark_census.py

test-c5-inner-jsr-latch:
	@inner_test="$$(mktemp -t ss-c5-inner-jsr.XXXXXX)"; \
	trap 'rm -f "$$inner_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -Werror -I src/kpx_cpu/src/cpu/ppc -o "$$inner_test" \
		src/kpx_cpu/src/cpu/ppc/c5_inner_jsr_latch_test.cpp && "$$inner_test"

test-c5-descriptor-lookup-receipt:
	@receipt_test="$$(mktemp -t ss-c5-descriptor-lookup.XXXXXX)"; \
	trap 'rm -f "$$receipt_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -Werror -I src/kpx_cpu/src/cpu/ppc -o "$$receipt_test" \
		src/kpx_cpu/src/cpu/ppc/c5_descriptor_lookup_receipt_test.cpp && "$$receipt_test"
	@python3 tools/test_c5_ptch_observer.py

test-jit-phase-work-state:
	@work_test="$$(mktemp -t ss-jit-phase-work.XXXXXX)"; \
	trap 'rm -f "$$work_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -I $(JIT_DIR) -o "$$work_test" \
		src/jit_phase_work_state_test.cpp && "$$work_test"

test-jit-phase-span-state:
	@span_test="$$(mktemp -t ss-jit-phase-span.XXXXXX)"; \
	trap 'rm -f "$$span_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -I $(JIT_DIR) -o "$$span_test" \
		src/jit_phase_span_state_test.cpp && "$$span_test"

test-jit-phase-requested-state:
	@requested_test="$$(mktemp -t ss-jit-phase-requested.XXXXXX)"; \
	trap 'rm -f "$$requested_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -I $(JIT_DIR) -o "$$requested_test" \
		src/jit_phase_requested_state_test.cpp && "$$requested_test"

test-jit-interp-ranges:
	@ranges_test="$$(mktemp -t ss-jit-interp-ranges.XXXXXX)"; \
	trap 'rm -f "$$ranges_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -I $(JIT_DIR) -o "$$ranges_test" \
		src/jit_interp_ranges_test.cpp && "$$ranges_test"

test-jit-sfx-queue-probe:
	@probe_test="$$(mktemp -t ss-jit-sfx-queue-probe.XXXXXX)"; \
	trap 'rm -f "$$probe_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -I $(JIT_DIR) -o "$$probe_test" \
		src/jit_sfx_queue_probe_test.cpp && "$$probe_test"
	@python3 tools/test_jit_sfx_queue_probe_codegen.py

test-jit-sfx-queue-capsule-state:
	@capsule_test="$$(mktemp -t ss-jit-sfx-queue-capsule.XXXXXX)"; \
	trap 'rm -f "$$capsule_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -I src/kpx_cpu/src/cpu/jit -o "$$capsule_test" \
		src/jit_sfx_queue_capsule_state_test.cpp && "$$capsule_test"

# Clear ambient batch/init knobs below because they can replace the named vector;
# a green report must belong to these exact native and bridged branch workloads.
test-jit-indirect-profile-native: build-ss
	@case "$$(uname -m)" in \
		arm64|aarch64) \
			control_log="$$(mktemp -t ss-jit-indirect-control.XXXXXX)"; \
			native_log="$$(mktemp -t ss-jit-indirect-native.XXXXXX)"; \
			bridge_log="$$(mktemp -t ss-jit-indirect-bridge.XXXXXX)"; \
			trap 'rm -f "$$control_log" "$$native_log" "$$bridge_log"' EXIT; \
			common_env='NS_TEST_DUMP=1 NS_TEST_JIT=1'; \
			clean_env='-u NS_TEST_HEX_FILE -u NS_TEST_INIT -u NS_TEST_JIT_CHAIN_INVALIDATION \
				-u NS_TEST_MSR -u NS_TEST_DEC_PENDING -u NS_TEST_EXT_PENDING \
				-u NS_TEST_EXC_STUB -u NS_TEST_EXC_STATS -u NS_TEST_HOST_IRQ \
				-u NS_JIT_MAX_INSNS -u NS_JIT_INTERP_RANGE -u NS_JIT_CHAIN_BREAK_PC \
				-u NS_JIT_SKIP_OPC -u NS_JIT_SKIP_XO -u NS_JIT_SKIP_XO19 \
				-u NS_JIT_SKIP_XO63 -u NS_JIT_SKIP_SPR -u NS_JIT_TARGET_WORDS_REPLACE'; \
			env $$clean_env $$common_env NS_JIT_INDIRECT_PROFILE=0 NS_TEST_HEX=4e800020 \
				./src/Unix/SheepShaver --config e2e/config/test.prefs.template \
				>"$$control_log" 2>&1 && \
			env $$clean_env $$common_env NS_JIT_INDIRECT_PROFILE=0x10004000,0x10004004 \
				NS_TEST_HEX=4e800020 ./src/Unix/SheepShaver \
				--config e2e/config/test.prefs.template >"$$native_log" 2>&1 && \
			env $$clean_env $$common_env NS_JIT_INDIRECT_PROFILE=0x10004008 \
				NS_TEST_HEX='7c6802a6 7c6903a6 4e800420' ./src/Unix/SheepShaver \
				--config e2e/config/test.prefs.template >"$$bridge_log" 2>&1 && \
			python3 tools/jit_indirect_profile_gate.py --control "$$control_log" \
				--native "$$native_log" --bridge "$$bridge_log" ;; \
		*) echo "METRIC indirect_profile_native=skipped (requires native arm64)" ;; \
	esac

# The wild-target witness must fire before the eventual fetch fault, and the
# benign/arena controls must stay silent. This executes actual PPC vectors
# through native bclr and the shared interpreter branch handler.
test-jit-gap-target-native: build-ss
	@case "$$(uname -m)" in \
		arm64|aarch64) python3 tools/jit_gap_target_live_gate.py ;; \
		*) echo "METRIC jit_gap_target_native=skipped (requires native arm64)" ;; \
	esac

# NS_JIT_CONTENT_REUSE=0 in both arms (#2601): the armed NS_JIT_PROFILE=1 run
# refuses reuse anyway, so pinning keeps the two arms matched on everything but
# the profiler, and the chain-invalidation fixture they drive asserts reuse-off
# chain-owner mechanisms (see test-jit-chain-invalidation).
test-jit-dispatch-profile-native: build-ss
	@case "$$(uname -m)" in \
		arm64|aarch64) \
			control_log="$$(mktemp -t ss-jit-dispatch-control.XXXXXX)"; \
			armed_log="$$(mktemp -t ss-jit-dispatch-armed.XXXXXX)"; \
			trap 'rm -f "$$control_log" "$$armed_log"' EXIT; \
			common_env='NS_JIT_CONTENT_REUSE=0 NS_TEST_HEX=60000000 NS_TEST_DUMP=1 NS_TEST_JIT=1 NS_TEST_JIT_CHAIN_INVALIDATION=1'; \
			clean_env='-u NS_JIT_PROFILE_PC -u NS_JIT_PROFILE_DISASM -u NS_JIT_PHASE_AUTO -u NS_JIT_PHASE_AUTO_OUT -u NS_JIT_PHASE_LEDGER -u NS_JIT_PHASE_PC -u NS_JIT_PHASE_SPAN'; \
			env $$clean_env $$common_env NS_JIT_PROFILE=0 ./src/Unix/SheepShaver \
				--config e2e/config/test.prefs.template \
				>"$$control_log" 2>&1 && \
			env $$clean_env $$common_env NS_JIT_PROFILE=1 ./src/Unix/SheepShaver \
				--config e2e/config/test.prefs.template >"$$armed_log" 2>&1 && \
			python3 tools/jit_dispatch_profile_gate.py \
				--control "$$control_log" --armed "$$armed_log" ;; \
		*) echo "METRIC dispatch_profile_native=skipped (requires native arm64)" ;; \
	esac

# Deus Ex's software path is the first real workload known to execute PPC fres.
# #889 deliberately delegates fres until native code publishes exact FPSCR/FPRF
# state. Keep the disposition explicit so a numeric-only implementation cannot be
# reintroduced without also passing the scored semantic vectors.
test-jit-fres-delegated: build-ss
	@case "$$(uname -m)" in \
		arm64|aarch64) \
			fres_log="$$(mktemp -t ss-jit-fres.XXXXXX)"; \
			if env -u NS_TEST_HEX_FILE -u NS_JIT_SKIP_OPC -u NS_JIT_SKIP_XO \
				-u NS_JIT_INTERP_RANGE NS_TEST_HEX=ec201030 NS_TEST_JIT=1 \
				NS_TEST_DUMP=1 NS_JIT_DEBUG_PC=10004000 \
				./src/Unix/SheepShaver --config e2e/config/test.prefs.template \
				>"$$fres_log" 2>&1 && grep -q '^REGDUMP:' "$$fres_log" && \
				grep -q 'FALLBACK->inline-interp.*op=ec201030' "$$fres_log"; then \
				echo "METRIC fres_delegated=1"; rm -f "$$fres_log"; \
			else \
				echo "METRIC fres_delegated=0"; cat "$$fres_log"; rm -f "$$fres_log"; exit 1; \
			fi ;; \
		*) echo "METRIC fres_delegated=skipped (requires native arm64)" ;; \
	esac

# #2927 WP5 C2: SRR0-1/mfmsr/mfsr/mfsrin compile natively and SPRG stays bridged; the
# kill switch and an armed SRR observer restore the bridge (jit-test/run-native-sysreg.sh).
test-jit-native-sysreg: build-ss
	@case "$$(uname -m)" in \
		arm64|aarch64) bash jit-test/run-native-sysreg.sh ;; \
		*) echo "METRIC native_sysreg=skipped (requires native arm64)" ;; \
	esac

# NanoKernel KDP identity vs a foreign SDR1 (Virtual PC 6.1's own HTAB): SDR1-write
# classification, foreign-SDR1 DSI/ISI round trips and the NS_NK_KDP_FROM_SDR1=1
# negative control, interpreter and JIT lanes (jit-test/run-nk-kdp-identity.sh).
test-jit-nk-kdp-identity: build-ss
	@bash jit-test/run-nk-kdp-identity.sh

# Host alias-tail accesses under a foreign SDR1: IR=0 low fetch without the host
# accessor, host-side reads resolved in the kernel's context, DR=1-handler lookups
# kept live (jit-test/run-host-tail-foreign.sh).
test-jit-host-tail-foreign: build-ss
	@bash jit-test/run-host-tail-foreign.sh

# Foreign-realm physical vector entry (guest_vec_route.h, NS_EXC_GUEST_VECTORS): the pure
# unit, then DEC/EXT/program/FP/AltiVec/sc/ISI/DSI, the kernel-realm and escape controls
# and stub refusals, interpreter and JIT lanes (jit-test/run-guest-vectors.sh).
test-jit-guest-vectors: build-ss
	@$(MAKE) -s -C src/machine test_guest_vec_route >/dev/null && ./src/machine/test_guest_vec_route
	@bash jit-test/run-guest-vectors.sh

# fsqrt is not implemented by the emulated 603/604/750 interpreter. The JIT must
# preserve that model-illegal disposition instead of executing a numeric-only host
# FSQRT with missing FPSCR state.
test-jit-fsqrt-delegated: build-ss
	@case "$$(uname -m)" in \
		arm64|aarch64) \
			fsqrt_log="$$(mktemp -t ss-jit-fsqrt.XXXXXX)"; \
			if env -u NS_TEST_HEX_FILE -u NS_JIT_SKIP_OPC -u NS_JIT_SKIP_XO \
				-u NS_JIT_INTERP_RANGE NS_TEST_HEX=fc20082c NS_TEST_JIT=1 \
				NS_TEST_DUMP=1 NS_JIT_DEBUG_PC=10004000 \
				./src/Unix/SheepShaver --config e2e/config/test.prefs.template \
				>"$$fsqrt_log" 2>&1 && grep -q '^REGDUMP:' "$$fsqrt_log" && \
				grep -q 'FALLBACK->inline-interp.*op=fc20082c' "$$fsqrt_log"; then \
				echo "METRIC fsqrt_delegated=1"; rm -f "$$fsqrt_log"; \
			else \
				echo "METRIC fsqrt_delegated=0"; cat "$$fsqrt_log"; rm -f "$$fsqrt_log"; exit 1; \
			fi ;; \
		*) echo "METRIC fsqrt_delegated=skipped (requires native arm64)" ;; \
	esac

test-jit-vector-memory-native: build-ss
	@jit-test/run-vector-memory-native.sh

# #1937/#1959 NS_FP_TBSTORE_WATCH step 3: one timestamp double through every lane native mode
# claims (cached, jit, jit_bridge, ijit, interp), plus NS_JIT_INTERP_RANGE composition and the
# decline mode's bridge attribution, each armed run REGDUMP-identical to its unarmed twin.
# ijit_bridge needs a published VM shadow and is not provable offline (see the script).
.PHONY: test-jit-fptb-native
test-jit-fptb-native: build-ss
	@python3 jit-test/run-fptb-native.py

# #2210 step 2: test-vector-unavailable, test-vector-restart and the run-native-cache.py
# runner exercised the retired NS_M18_VECTOR_LANE physical-F20 research route and were
# removed; their dispositions and lost coverage are in
# docs/newworld-boot/VECTOR-LANE-COMPATIBILITY.md. Step 3 deleted the research
# runtime and its pure-plan unit test_vector_unavailable.

# #1286 / #2051: NS_VEC_GATE (MSR[VEC] gate + F20 to the NK's own handler), and
# #2053: NS_FP_GATE (MSR[FP] gate + 0x800 to FPUnavailInt), same runner shape.
# The runner drives the verbatim ROM 9.0.1 BlockMove, NK lazy VR save and NK F20
# entry/restore through NS_TEST_HEX in both engines: gate off must reproduce the
# #1937 splat (else VOID), gate on must copy correctly. It needs the decoded ROM
# image (proprietary, not in CI); without it it prints UNMEASURED and exits 2.
.PHONY: test-vec-gate test-unavail-gate-jit-reuse
test-vec-gate: test-unavail-gate-jit-reuse
	@$(MAKE) -C src/machine test_vec_unavailable_nk
	@src/machine/test_vec_unavailable_nk
	@python3 jit-test/run-vec-gate-lazy-switch.py
	@python3 jit-test/run-fp-gate-lazy-switch.py

# ROM-free production F20 delivery, plus cached FP/vector block checks.
test-unavail-gate-jit-reuse: build-ss
	@python3 jit-test/run-unavail-gate-jit-reuse.py

test-jit: test-unavail-gate-jit-reuse

.PHONY: test-native-vector
test-native-vector: build-ss
	@python3 jit-test/run-native-vector.py

# Benchmark recovery/publication is host-only but part of the required JIT
# check: a manual target alone would leave unsafe guard mutants unobserved.
.PHONY: test-rom-bench-guard
test-rom-bench-guard:
	@$(MAKE) -C rom-harness test-bench-guard

test-jit: test-rom-bench-guard

test-jit: test-loader-read-hooks test-vrfin-rounding test-native-vector test-jit-harness-env test-madd-nan-matrix test-madd-nan-cwd test-addsub-nan-matrix test-addsub-nan-cwd test-vloge-snan-matrix

# #3089/#3091/#3094: exact target-route and independent literal/state oracles complement
# the ordinary interpreter/JIT vectors; matching shared failures cannot pass.
# WHY (NS_HARNESS_BATCH != 1 guard): NS_HARNESS_BATCH=1 (tools/gates.sh inner) is the
# fast ~1-2 min inner loop, so it omits the 32 per-spawn AltiVec (21) and Scalar-FP (11)
# conformance prerequisites while keeping every target defined unconditionally and
# plain authoritative `make test-jit` running all 32.
.PHONY: test-merge-unpack-alias test-permute-shift-alias test-pixel-modulo-alias
ifneq ($(NS_HARNESS_BATCH),1)
test-jit: test-merge-unpack-alias test-permute-shift-alias test-pixel-modulo-alias
endif
test-merge-unpack-alias: build-ss
	@python3 jit-test/run-merge-unpack-alias.py

test-permute-shift-alias: build-ss
	@python3 jit-test/run-merge-unpack-alias.py --family permute-shift

test-pixel-modulo-alias: build-ss
	@python3 jit-test/run-merge-unpack-alias.py --family pixel-modulo

# #3088: score every result lane alongside sticky SAT through both routes.
.PHONY: test-sat-add
ifneq ($(NS_HARNESS_BATCH),1)
test-jit: test-sat-add
endif
test-sat-add: build-ss
	@python3 jit-test/run-merge-unpack-alias.py --family sat-add

# #3088: distinguish exact zero from unsigned underflow and check all lanes.
.PHONY: test-sat-sub
ifneq ($(NS_HARNESS_BATCH),1)
test-jit: test-sat-sub
endif
test-sat-sub: build-ss
	@python3 jit-test/run-merge-unpack-alias.py --family sat-sub

# #3088: check grouped sums, zeroed words and final-sum saturation.
.PHONY: test-sat-sum
ifneq ($(NS_HARNESS_BATCH),1)
test-jit: test-sat-sum
endif
test-sat-sum: build-ss
	@python3 jit-test/run-merge-unpack-alias.py --family sat-sum

# #3088: verify rounding ties, wide pair sums and sticky saturation.
.PHONY: test-sat-mul
ifneq ($(NS_HARNESS_BATCH),1)
test-jit: test-sat-mul
endif
test-sat-mul: build-ss
	@python3 jit-test/run-merge-unpack-alias.py --family sat-mul

# #3088: verify comparison masks and the exact effect of Rc on CR6.
.PHONY: test-int-compare
ifneq ($(NS_HARNESS_BATCH),1)
test-jit: test-int-compare
endif
test-int-compare: build-ss
	@python3 jit-test/run-merge-unpack-alias.py --family int-compare

# #3088: check effective counts, lane/whole-vector shifts and rotates.
.PHONY: test-int-shift
ifneq ($(NS_HARNESS_BATCH),1)
test-jit: test-int-shift
endif
test-int-shift: build-ss
	@python3 jit-test/run-merge-unpack-alias.py --family int-shift

# #3088: check signed/unsigned lane arithmetic and word carry.
.PHONY: test-int-lane
ifneq ($(NS_HARNESS_BATCH),1)
test-jit: test-int-lane
endif
test-int-lane: build-ss
	@python3 jit-test/run-merge-unpack-alias.py --family int-lane

# #3088: check bitwise truth tables and all defined splat operands.
.PHONY: test-logical-splat
ifneq ($(NS_HARNESS_BATCH),1)
test-jit: test-logical-splat
endif
test-logical-splat: build-ss
	@python3 jit-test/run-merge-unpack-alias.py --family logical-splat

# #3088: check widening products and non-saturating multiply/accumulate.
.PHONY: test-int-multiply
ifneq ($(NS_HARNESS_BATCH),1)
test-jit: test-int-multiply
endif
test-int-multiply: build-ss
	@python3 jit-test/run-merge-unpack-alias.py --family int-multiply

.PHONY: test-madd-nan-matrix
test-madd-nan-matrix: build-ss
	@cd .. && python3 SheepShaver/jit-test/run-madd-nan-fourlane.py

# #3105: exact cancellation distinguishes post-round negation from sign-folded FMA.
.PHONY: test-vnmsubfp-fused
test-jit: test-vnmsubfp-fused
test-vnmsubfp-fused: build-ss
	@tmpdir="$$(mktemp -d "$${TMPDIR:-/tmp}/vnmsubfp-fused.XXXXXX")" || exit 2; \
		trap 'rm -rf "$$tmpdir"' EXIT HUP INT TERM; \
		$(CXX) -std=c++11 -O2 -I./src/kpx_cpu/include -I./src/kpx_cpu/src \
		-o "$$tmpdir/test-vnmsubfp-fused" jit-test/test-vnmsubfp-fused.cpp && \
		"$$tmpdir/test-vnmsubfp-fused"
	@python3 jit-test/run-vector-fp-native.py vnmsubfp

.PHONY: test-vcmpgtfp-native test-vrsqrtefp-native test-vr-ra test-altivec-fp-fast test-altivec-fp-rounding test-self-loop-persist test-altivec-sat-qc test-vmx-fft-parity bench-vmx-fft
test-jit: test-vcmpgtfp-native test-vrsqrtefp-native test-vr-ra test-altivec-fp-fast test-altivec-fp-rounding test-self-loop-persist test-altivec-sat-qc test-vmx-fft-parity
test-vcmpgtfp-native: build-ss
	@python3 jit-test/run-vector-fp-native.py vcmpgtfp
test-vrsqrtefp-native: build-ss
	@python3 jit-test/run-vector-fp-native.py vrsqrtefp
test-vr-ra: build-ss
	@python3 jit-test/run-vr-ra.py
test-altivec-fp-fast: build-ss
	@python3 jit-test/run-altivec-fp-fast.py
test-altivec-fp-rounding: build-ss
	@python3 jit-test/run-altivec-fp-rounding.py
test-self-loop-persist: build-ss
	@python3 jit-test/run-self-loop-persist.py
test-altivec-sat-qc: build-ss
	@python3 jit-test/run-altivec-sat-qc.py
test-vmx-fft-parity: build-ss
	@python3 jit-test/bench-vmx-fft.py --verify-only
bench-vmx-fft: build-ss
	@python3 jit-test/bench-vmx-fft.py

.PHONY: test-madd-nan-cwd
test-madd-nan-cwd: build-ss
	@python3 jit-test/test-madd-nan-cwd.py

# #3088: check FP comparison predicates, NJ and record-form CR6.
.PHONY: test-vector-fp-compare
ifneq ($(NS_HARNESS_BATCH),1)
test-jit: test-vector-fp-compare
endif
test-vector-fp-compare: build-ss
	@python3 jit-test/run-merge-unpack-alias.py --family fp-compare

.PHONY: test-addsub-nan-matrix
test-addsub-nan-matrix: build-ss
	@cd .. && python3 SheepShaver/jit-test/run-addsub-nan-fourlane.py

.PHONY: test-addsub-nan-cwd
test-addsub-nan-cwd: build-ss
	@python3 jit-test/test-addsub-nan-cwd.py

# #3088: check fixed-to-float scales and signed binary32 extrema.
.PHONY: test-vector-fp-values
ifneq ($(NS_HARNESS_BATCH),1)
test-jit: test-vector-fp-values
endif
test-vector-fp-values: build-ss
	@python3 jit-test/run-merge-unpack-alias.py --family fp-values

# #3088: check alignment masks and scalar-visible vector memory effects.
.PHONY: test-vector-memory-semantics
ifneq ($(NS_HARNESS_BATCH),1)
test-jit: test-vector-memory-semantics
endif
test-vector-memory-semantics: build-ss
	@python3 jit-test/run-merge-unpack-alias.py --family vector-memory

# #3088: check VSCR transfer/order, VRSAVE and observable cache-hint effects.
.PHONY: test-vector-control-semantics
ifneq ($(NS_HARNESS_BATCH),1)
test-jit: test-vector-control-semantics
endif
test-vector-control-semantics: build-ss
	@python3 jit-test/run-merge-unpack-alias.py --family vector-control

# #3088: score architecture-defined FP estimate intervals and exact special values.
.PHONY: test-vector-fp-estimates
ifneq ($(NS_HARNESS_BATCH),1)
test-jit: test-vector-fp-estimates
endif
test-vector-fp-estimates: build-ss
	@python3 jit-test/run-merge-unpack-alias.py --family fp-estimate

# #3088: check all inventoried instruction forms across a VEC-mode transition.
.PHONY: test-vector-availability-matrix
test-jit: test-vector-availability-matrix
test-vector-availability-matrix: build-ss
	@python3 jit-test/run-vector-availability-matrix.py

# #3088: check clamp edges, preserved state, and exact fallback for all packs.
.PHONY: test-sat-pack-state
ifneq ($(NS_HARNESS_BATCH),1)
test-jit: test-sat-pack-state
endif
test-sat-pack-state: build-ss
	@python3 jit-test/run-merge-unpack-alias.py --family sat-pack

# #3088: compare vector FP arithmetic with exact binary32 rounding.
.PHONY: test-vector-fp-arithmetic
ifneq ($(NS_HARNESS_BATCH),1)
test-jit: test-vector-fp-arithmetic
endif
test-vector-fp-arithmetic: build-ss
	@python3 jit-test/run-merge-unpack-alias.py --family fp-arith

# Scalar-FP per-spawn conformance targets (omitted under NS_HARNESS_BATCH=1; see comment above).
# #3129: independently score finite scalar conversions and status.
.PHONY: test-scalar-fp-conversions
ifneq ($(NS_HARNESS_BATCH),1)
test-jit: test-scalar-fp-conversions
endif
test-scalar-fp-conversions: build-ss
	python3 jit-test/run-scalar-fp-conversions.py

# #3129: score scalar compare results, state, and fallback coverage.
.PHONY: test-scalar-fp-compare
ifneq ($(NS_HARNESS_BATCH),1)
test-jit: test-scalar-fp-compare
endif
test-scalar-fp-compare: build-ss
	python3 jit-test/run-scalar-fp-compare.py

# #3129: score scalar move, sign and select operands and state.
.PHONY: test-scalar-fp-moves
ifneq ($(NS_HARNESS_BATCH),1)
test-jit: test-scalar-fp-moves
endif
test-scalar-fp-moves: build-ss
	python3 jit-test/run-scalar-fp-moves.py

# #3146: score FPSCR control writes, derived summary bits and CR state.
.PHONY: test-scalar-fp-fpscr
ifneq ($(NS_HARNESS_BATCH),1)
test-jit: test-scalar-fp-fpscr
endif
test-scalar-fp-fpscr: build-ss
	python3 jit-test/run-scalar-fp-fpscr.py

# #3145: score scalar floating-point transfers across all applicable routes.
.PHONY: test-scalar-fp-transfers
ifneq ($(NS_HARNESS_BATCH),1)
test-jit: test-scalar-fp-transfers
endif
test-scalar-fp-transfers: build-ss
	python3 jit-test/run-scalar-fp-transfers.py

# #3148: score reciprocal estimates and their range and special cases.
.PHONY: test-scalar-fp-estimates
ifneq ($(NS_HARNESS_BATCH),1)
test-jit: test-scalar-fp-estimates
endif
test-scalar-fp-estimates: build-ss
	python3 jit-test/run-scalar-fp-estimates.py

# #3138: classify exact arithmetic results at the instruction's result width.
.PHONY: test-scalar-fp-arithmetic-classes
ifneq ($(NS_HARNESS_BATCH),1)
test-jit: test-scalar-fp-arithmetic-classes
endif
test-scalar-fp-arithmetic-classes: build-ss
	python3 jit-test/run-scalar-fp-arithmetic-classes.py

# #3153: score MPC7400 NI signed result flushing.
.PHONY: test-scalar-fp-ni
ifneq ($(NS_HARNESS_BATCH),1)
test-jit: test-scalar-fp-ni
endif
test-scalar-fp-ni: build-ss
	python3 jit-test/run-scalar-fp-ni.py

# This fixture requires a separately configured exception-enabled binary.
.PHONY: test-scalar-fp-nonfused-exceptions
test-scalar-fp-nonfused-exceptions: build-ss
	python3 jit-test/run-scalar-fp-nonfused-exceptions.py

# #3139: check exact scalar fused results and state against the PPC rounding rules.
.PHONY: test-scalar-fp-fused
ifneq ($(NS_HARNESS_BATCH),1)
test-jit: test-scalar-fp-fused
endif
test-scalar-fp-fused: build-ss
	python3 jit-test/run-scalar-fp-fused.py

# #3150: score the 7400 integer-word store and its FP availability route.
.PHONY: test-scalar-fp-integer-word-store
ifneq ($(NS_HARNESS_BATCH),1)
test-jit: test-scalar-fp-integer-word-store
endif
test-scalar-fp-integer-word-store: build-ss
	python3 jit-test/run-scalar-fp-integer-word-store.py

# This fixture requires a separately configured exception-enabled binary.
.PHONY: test-scalar-fp-fused-double-adjusted
test-scalar-fp-fused-double-adjusted: build-ss
	python3 jit-test/run-scalar-fp-fused-double-adjusted.py

# #3143: check adjusted single fused results on an exception-enabled build.
.PHONY: test-scalar-fp-fused-adjusted
test-scalar-fp-fused-adjusted: build-ss
	python3 jit-test/run-scalar-fp-fused-adjusted.py

# This fixture requires a separately configured exception-enabled binary.
.PHONY: test-scalar-fp-adjusted-nonfused
test-scalar-fp-adjusted-nonfused: build-ss
	python3 jit-test/run-scalar-fp-adjusted-nonfused.py

# #3129: verify scalar FP availability routing and 7400 decode exclusions.
.PHONY: test-scalar-fp-availability
ifneq ($(NS_HARNESS_BATCH),1)
test-jit: test-scalar-fp-availability
endif
test-scalar-fp-availability: build-ss
	python3 jit-test/run-scalar-fp-availability.py

# Verify native AArch64 scalar FP lowering (opcodes 59 & 63, Rc=0), rollback, and FP-RA preservation.
.PHONY: test-scalar-fp-native
ifneq ($(NS_HARNESS_BATCH),1)
test-jit: test-scalar-fp-native
endif
test-scalar-fp-native: build-ss
	python3 jit-test/run-scalar-fp-native.py

# #3166: separate exception-enabled corpus for exact scalar underflow.
.PHONY: test-scalar-fp-exact-underflow
test-scalar-fp-exact-underflow: build-ss
	python3 jit-test/run-scalar-fp-exact-underflow.py

# This fixture requires a separately configured exception-enabled binary.
.PHONY: test-scalar-fp-adjusted-division
test-scalar-fp-adjusted-division: build-ss
	python3 jit-test/run-scalar-fp-adjusted-division.py

# #3167: verify enabled frsp range adjustment on an exception-enabled build.
.PHONY: test-scalar-frsp-range
test-scalar-frsp-range: build-ss
	python3 jit-test/run-scalar-frsp-range.py

# #3168: verify frsp NaN handling on an exception-enabled build.
.PHONY: test-scalar-frsp-invalid
test-scalar-frsp-invalid: build-ss
	python3 jit-test/run-scalar-frsp-invalid.py

# This fixture requires a separately configured exception-enabled binary.
.PHONY: test-scalar-fp-normal-fr
test-scalar-fp-normal-fr: build-ss
	python3 jit-test/run-scalar-fp-normal-fr.py

# #3088: score four vector rounding forms against the binary32 encoding.
.PHONY: test-vector-fp-rounding
ifneq ($(NS_HARNESS_BATCH),1)
test-jit: test-vector-fp-rounding
endif
test-vector-fp-rounding: build-ss
	@python3 jit-test/run-merge-unpack-alias.py --family fp-round

.PHONY: test-vloge-snan-matrix
test-vloge-snan-matrix: build-ss
	@cd .. && python3 SheepShaver/jit-test/run-vloge-snan-fourlane.py

# #1951 NS_ICOUNT_EXACT: the batch JIT<->interpreter harness with the exact instruction
# count armed in both arms; every REGDUMP then carries ICOUNT=, so the existing per-vector
# diff also requires the JIT's per-exit charges to equal the interpreter's count.  The script
# refuses (exit 3) when the field is missing, so an unarmed binary cannot pass it.
.PHONY: test-jit-icount
test-jit-icount: build-ss
	@echo ""
	@echo "=== Exact instruction count: JIT vs interpreter, per vector (#1951) ==="
	@jit-test/run-icount.sh

.PHONY: test-jit-run-root
test-jit-run-root:
	@python3 jit-test/test-run-root.py

.PHONY: test-vrfin-rounding
test-vrfin-rounding:
	@tmpdir="$$(mktemp -d "$${TMPDIR:-/tmp}/vrfin-rounding.XXXXXX")" || exit 2; \
		trap 'rm -rf "$$tmpdir"' EXIT HUP INT TERM; \
		$(CXX) -std=c++11 -I./src/kpx_cpu/include -I./src/kpx_cpu/src \
		-o "$$tmpdir/test-vrfin-rounding" jit-test/test-vrfin-rounding.cpp && \
		"$$tmpdir/test-vrfin-rounding"

# #3098: UBSan catches a full-width host shift even if optimized outputs agree.
.PHONY: test-vector-rotate-shift
test-jit: test-vector-rotate-shift
test-vector-rotate-shift:
	@tmpdir="$$(mktemp -d "$${TMPDIR:-/tmp}/vector-rotate-shift.XXXXXX")" || exit 2; \
		trap 'rm -rf "$$tmpdir"' EXIT HUP INT TERM; \
		$(CXX) -std=c++11 -O2 -fsanitize=shift -fno-sanitize-recover=shift \
		-I./src/kpx_cpu/include -I./src/kpx_cpu/src \
		-o "$$tmpdir/test-vector-rotate-shift" jit-test/test-vector-rotate-shift.cpp && \
		"$$tmpdir/test-vector-rotate-shift"

.PHONY: test-jit-harness-env
test-jit-harness-env: build-ss test-jit-run-root
	@python3 jit-test/test-harness-env.py

# #3101: opcode outputs can agree even when the intermediate host cast overflows.
.PHONY: test-vector-fixed-cast
test-jit: test-vector-fixed-cast
test-vector-fixed-cast:
	@tmpdir="$$(mktemp -d "$${TMPDIR:-/tmp}/vector-fixed-cast.XXXXXX")" || exit 2; \
		trap 'rm -rf "$$tmpdir"' EXIT HUP INT TERM; \
		$(CXX) -std=c++11 -O2 -fsanitize=float-cast-overflow -fno-sanitize-recover=float-cast-overflow \
		-I./src/kpx_cpu/include -I./src/kpx_cpu/src \
		-o "$$tmpdir/test-vector-fixed-cast" jit-test/test-vector-fixed-cast.cpp && \
		"$$tmpdir/test-vector-fixed-cast"

# #3101: verify truncation, saturation and sticky VSCR through both routes.
.PHONY: test-vector-to-fixed
ifneq ($(NS_HARNESS_BATCH),1)
test-jit: test-vector-to-fixed
endif
test-vector-to-fixed: build-ss
	@python3 jit-test/run-merge-unpack-alias.py --family to-fixed

test-jit: test-jit-codegen test-jit-altivec-shift128 test-jit-guest-cycle-sampler test-jit-wp4-context-native test-jit-native-phase-map test-jit-retry-sc-reuse test-jit-retry-tail-reuse test-jit-content-reuse test-jit-xl-cross-chain test-jit-xl-high-va-handoff test-jit-xlate-fast-hit test-jit-xlate-stwcx test-exc-ring test-jit-nk-kdp-identity test-jit-host-tail-foreign test-jit-guest-vectors test-jit-xlate-leaf-nosimd test-jit-ea-wrap test-jit-indirect-fallthrough test-jit-flush-wake test-jit-flush-gap test-jit-installer-psn-fix test-jit-indirect-lookup test-jit-ras-edge test-jit-guest-clock-latch test-jit-arena-lookup test-jit-host-quit-depth test-jit-cpu-lifetime test-extfs-unit62-state test-jit-icount test-jit-chain-invalidation test-jit-guest-codegen test-jit-chrp-chain-entry test-jit-invalidation-profile test-phase-ledger-state test-fe06-segment-digest-state test-post-makeready-join-state test-bootstack-resource-contract test-jit-phase-work-state test-jit-phase-span-state test-jit-phase-requested-state test-jit-interp-ranges test-jit-sfx-queue-probe test-jit-sfx-queue-capsule-state test-jit-indirect-profile-native test-jit-gap-target-native test-jit-dispatch-profile-native test-jit-fres-delegated test-jit-fsqrt-delegated test-jit-native-sysreg test-jit-vector-memory-native test-jit-fptb-native test-data-mmu-vectors test-instruction-mmu-vectors test-authority-dispatch test-guest-fetch-fault-live test-jit-fatal-map-live past-ram-unassigned-test test-past-ram-unassigned-live
	@echo ""
	@echo "=== JIT<->Interpreter Equivalence Harness (codegen correctness gate) ==="
	@cd jit-test && log="$$(mktemp -t ss-jit-harness.XXXXXX)"; status=0; \
		NS_HARNESS_MODE=jit bash run.sh >"$$log" 2>&1 || status=$$?; \
		grep -E "HARNESS mode=|HARNESS quarantine:|HARNESS kept run dir:|METRIC (pass|fail|total|score)=|METRIC quarantine_(total|xfail|xpass)=|opcode_[a-z0-9_]+=(0|-1)|QUARANTINE-XPASS|FAIL|ERROR" "$$log" || true; \
		if [ "$$status" -ne 0 ]; then rm -f "$$log"; exit "$$status"; fi; \
		rm -f "$$log"
	@echo ""
	@echo "TIP: For deeper verification, boot with:  NS_JIT_VERIFY=1 ./src/Unix/SheepShaver"
	@echo "     For quick perf A/B:  cd rom-harness && make bench"

# test-illegal-opcode (#2927): the generic illegal-opcode census table (unit) and the TLB
# no-op contract in both engines, with an undecoded-word control (jit-test/run-illegal-opcode.sh).
test-jit: test-illegal-opcode

.PHONY: test-illegal-opcode
test-illegal-opcode: build-ss
	@echo ""
	@echo "=== Illegal-opcode census and TLB no-op lane (#2927) ==="
	@census_test="$$(mktemp -t ss-illegal-census.XXXXXX)"; \
	trap 'rm -f "$$census_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -Werror -I src/kpx_cpu/src/cpu/ppc -o "$$census_test" \
		src/kpx_cpu/src/cpu/ppc/ns_illegal_opcode_census_test.cpp && "$$census_test"
	@c_test="$$(mktemp -t ss-illegal-census-c.XXXXXX)"; \
	trap 'rm -f "$$c_test" "$$c_test.c"' EXIT; \
	printf '#include "ns_illegal_opcode_census.h"\nint main(void){static struct NsIllegalCensus c;ns_illegal_census_note(&c,4,0);return (c.nrows==1&&c.total_hits==1)?0:1;}\n' > "$$c_test.c"; \
	cc -std=c99 -Wall -Wextra -Werror -I src/kpx_cpu/src/cpu/ppc -o "$$c_test" "$$c_test.c" && "$$c_test"
	@bash jit-test/run-illegal-opcode.sh

# test-decode-cache-span (#3008): the decode cache drops every block whose words overlap an
# invalidated range.  A unit test of block_cache::clear_range (wrap, unaligned host range, page,
# >128 KiB, work bound) and guest programs on the interpreter lane (icbi+isync, discontiguous
# icbi, multi-line/page/>128 KiB icbi ranges, blocks at both edges, the length cap, the census).
test-jit: test-decode-cache-span

.PHONY: test-decode-cache-span
test-decode-cache-span: build-ss
	@echo ""
	@echo "=== Decode-cache span invalidation (#3008) ==="
	@unit_test="$$(mktemp -t ss-dcache-span.XXXXXX)"; \
	trap 'rm -f "$$unit_test"' EXIT; \
	c++ -std=c++11 -Wall -Werror -Wno-deprecated-declarations -I src/kpx_cpu/include \
		-I src/kpx_cpu/src -o "$$unit_test" jit-test/test-decode-cache-span.cpp && "$$unit_test"
	@python3 jit-test/run-decode-cache-span.py --binary src/Unix/SheepShaver

# Verify guest mtfsfi 7,1 FP rounding mode does not leak into EmulOp or host return.
.PHONY: test-emulop-fp-rounding
test-jit: test-emulop-fp-rounding
test-emulop-fp-rounding: build-ss
	@echo ""
	@echo "=== Guest FP rounding host-boundary guard ==="
	@python3 jit-test/run-emulop-fp-rounding.py --binary src/Unix/SheepShaver

# Verify interpreter isync terminates decoded blocks on SMC and block_info lifetime under ASan.
.PHONY: test-isync-smc test-mftb-isync
test-jit: test-isync-smc test-mftb-isync
test-isync-smc: build-ss
	@echo ""
	@echo "=== Interpreter isync SMC + ASan block lifetime ==="
	@python3 jit-test/run-isync-smc.py --bin src/Unix/SheepShaver
test-mftb-isync: build-ss
	@echo ""
	@echo "=== Native mftb/mftbu + isync fast-skip vs SMC ==="
	@python3 jit-test/run-mftb-isync-jit.py --binary src/Unix/SheepShaver

# test-xer-compare (#3249): XER[16-23] read-back VALUES in both engines. run.sh's
# equivalence table cannot see this: main dropped the byte identically in both engines.
test-jit: test-xer-compare

.PHONY: test-xer-compare
test-xer-compare: build-ss
	@echo ""
	@echo "=== XER compare-byte lane (#3249) ==="
	@bash jit-test/run-xer-compare.sh

# test-ppc-le-mode: the MSR[LE]=1 interpreter model (docs/PPC-LE-MODE.md). Unit tests of the
# munge math (PEM Table 3-2) and the alignment exception core, then the harness lane: LE
# fetch, every data class, alignment interrupts with DAR/DSISR, interp == JIT driver.
test-jit: test-ppc-le-mode
.PHONY: test-ppc-le-mode
test-ppc-le-mode: build-ss
	@echo ""
	@echo "=== PowerPC little-endian (MSR[LE]) model ==="
	@le_test="$$(mktemp -t ss-ppc-le-mode.XXXXXX)"; \
	trap 'rm -f "$$le_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -Werror -I src -o "$$le_test" \
		src/ppc_le_mode_test.cpp && "$$le_test"
	@$(MAKE) -C src/machine test_exc_core >/dev/null && src/machine/test_exc_core
	@log="$$(mktemp -t ss-ppc-le-lane.XXXXXX)"; status=0; \
	python3 jit-test/run-le-mode.py --binary src/Unix/SheepShaver >"$$log" 2>&1 || status=$$?; \
	grep -E "FAIL|METRIC|Traceback" "$$log" || true; rm -f "$$log"; exit "$$status"
# test-hid0-model (#2927): HID0 read-back VALUES in both engines plus the NS_HID0_MODEL=0
# control. run.sh's equivalence table cannot see this: both engines bridge HID0 to one handler.
test-jit: test-hid0-model

.PHONY: test-hid0-model
test-hid0-model: build-ss
	@echo ""
	@echo "=== HID0 stored-state lane (#2927) ==="
	@bash jit-test/run-hid0.sh

# test-exc-vectors: the Wave-2 W2-1 deliverability lane (H1–H5) — real
# mtmsr/rfi EE edges driving real DEC deliveries + the sc class, harness-only
# (no boot). SEPARATE from the 353-table by design: these vectors are
# env-dependent (NS_TEST_DEC_PENDING/NS_TEST_MSR/NS_TEST_EXC_STUB/NS_EXC_ENTRY)
# and must not enter run.sh's env-free table. Each vector runs interp AND JIT
# with a REGDUMP diff; METRIC-formatted output.
# Plan: docs/archive/2026-06/superpowers/plans/2026-06-11-wave2-interrupt-chain.md Task W2-1.
test-exc-vectors: build-ss
	@echo ""
	@echo "=== Exception-Delivery Vector Lane (Wave-2 W2-1; env-dependent, separate from the 353-table) ==="
	@cd jit-test && bash run-exc.sh

# NS_EXC_RING (default-off exception-entry ring): the pure core's unit contract, then
# real deliveries (sc, DEC, EXT direct branch, guarded ISI, PTE-protection DSI) on the
# interpreter and the JIT, with unset/filter/refusal controls; then the sc-argument,
# t_ns/icount and freeze-trigger arms (with freeze refusals). Harness only; no boot.
.PHONY: test-exc-ring
test-exc-ring: build-ss
	@echo ""
	@echo "=== NS_EXC_RING exception-entry ring ==="
	@ring_test="$$(mktemp -t ss-exc-ring-unit.XXXXXX)"; \
	trap 'rm -f "$$ring_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -Werror -I src/kpx_cpu/src/cpu/ppc -I src/include -o "$$ring_test" \
		src/kpx_cpu/src/cpu/ppc/ns_exc_ring_test.cpp && "$$ring_test"
	@bash jit-test/run-exc-ring.sh

# Process-isolated because the lexical v02.27 test authority is valid for one
# exact vector only, and an A64 block compiled inside that scope must never be
# reused by an ordinary opcode or a normal boot.
test-data-mmu-vectors: build-ss
	@echo ""
	@echo "=== Canonical Data-MMU Vector Lane (production lwz/stw + DSI routes) ==="
	@jit-test/run-data-mmu.sh

# Process-isolated for the same reason as the data lane, with a distinct
# lexical authority. JIT-requested arms use a second exact gate to select only
# the private, immediate-use canonical A64 compiler; no cached block may cross
# a process or fixture boundary.
test-instruction-mmu-vectors: build-ss
	@echo ""
	@echo "=== Canonical Instruction-MMU Vector Lane (interpreter + uncached A64 routes) ==="
	@jit-test/run-instruction-mmu.sh

test-authority-dispatch: build-ss
	@echo ""
	@echo "=== Canonical execution-authority dispatch adapter ==="
	@jit-test/run-authority-dispatch.py

# #1884: the real binary's SIGSEGV handler names an interpreter fetch of an unbacked PC
# ([GUEST-FETCH-FAULT]) on the interpreter and JIT lanes, and does NOT name a data fault to
# the same address or a benign vector. Opcode harness only; no boot, no assets.
.PHONY: test-guest-fetch-fault-live
test-guest-fetch-fault-live: build-ss
	@echo ""
	@echo "=== Guest fetch-fault attribution (production SIGSEGV handler) ==="
	@bash jit-test/run-guest-fetch-fault.sh

# #2107: exact compile-time PPC source/native interval from a stochastic fatal
# JIT data access, plus a default-off control. Private opcode harness, no media.
# #2620: NS_PAST_RAM_UNASSIGNED through the production SIGSEGV handler: an unbacked
# past-RAM JIT load reads 0 / store is dropped and execution resumes; =0 stays fatal.
.PHONY: test-past-ram-unassigned-live
test-past-ram-unassigned-live: build-ss
	@echo ""
	@echo "=== Past-RAM unassigned access (production SIGSEGV handler, #2620) ==="
	@bash jit-test/run-past-ram-unassigned.sh

.PHONY: test-jit-fatal-map-live
test-jit-fatal-map-live: build-ss
	@echo ""
	@echo "=== Fatal JIT source/native interval receipt ==="
	@bash jit-test/run-jit-fatal-map.sh

.PHONY: test-guest-instruction-fetch-default-boot
# Dynamic coverage for the host-nested execute() edge that unit vectors do not
# reach. Explicit zeroes prove the canonical lanes stay out of shipping mode.
# The profile owns a private per-run COW clone of disk-ata-921.
test-guest-instruction-fetch-default-boot: build-ss
	@echo "=== Default instruction-fetch nested-execute boot regression (#1080) ==="
	@tools/sheep boot --profile instruction-fetch-default-regression --timeout 150

# test-nw-init: NewWorld nanokernel init regression test.
# Proves the DR Emulator is reached after nanokernel init — checks for the
# "first compile in 64KB region 50460000" signal, which only appears after the
# nanokernel has completed its entire init sequence and handed off to the DR Emulator.
# Requires the NewWorld ROM at NW_ROM_PATH (optional; skip with exit 0 if absent).
test-nw-init: build-ss
	@echo ""
	@echo "=== NewWorld Nanokernel Init Regression Test ==="
	@if [ ! -f "$(NW_ROM_PATH)" ]; then \
		echo "SKIP: NW ROM not found at: $(NW_ROM_PATH)"; \
		echo "      Set NW_ROM_PATH=/path/to/rom to override."; \
		exit 0; \
	fi
	@printf 'rom $(NW_ROM_PATH)\nramsize 268435456\nnogui true\n' > /tmp/test_nw_init.prefs
	@NS_NW_TRAMPOLINE=1 NS_ROM_LENIENT=1 NS_ROM_SKIP_JUMP68K=1 NS_JIT_NO_CHAIN=1 \
		perl -e 'alarm 10; exec @ARGV' \
		$(NS_BIN) --config /tmp/test_nw_init.prefs > /dev/null 2>/tmp/test_nw_init.log; true
	@if grep -q "first compile in 64KB region 50460000" /tmp/test_nw_init.log; then \
		echo "PASS: nanokernel init complete, DR Emulator reached (first compile in 64KB region 50460000)"; \
	elif grep -q "SIGSEGV" /tmp/test_nw_init.log; then \
		echo "FAIL: SIGSEGV before nanokernel init completed"; exit 1; \
	else \
		echo "FAIL: success signal not seen (nanokernel init did not complete within 10s)"; exit 1; \
	fi
	@rm -f /tmp/test_nw_init.prefs /tmp/test_nw_init.log

# nw-northstar: the standing NewWorld boot-progress SIGNAL (supersedes test-nw-init).
# Boots the all-on gate cluster via the slot protocol and captures the
# [NW-PROG …] readout — the single "how far did the NewWorld boot get?" number.
# REPORT-ONLY (always exits 0): wire into gates.sh as an observe line, never a
# failing gate, so it surfaces regressions without blocking flow. Add --gate to
# assert the frontier checkpoint. See SheepShaver/tools/nw-northstar.sh + docs/TESTING.md.
nw-northstar: build-ss
	@bash tools/nw-northstar.sh $(NS_ARGS)

# --- End-to-end VNC harness --------------------------------------------------
#   make e2e         boot -> clean-shutdown smoke (the system-level regression gate)
#   make e2e-bench   boot Mac OS 9 + Speedometer, drive the suite over VNC, capture results
#   make e2e-test    offline unit tests (no emulator, no assets, no GUI)
#   make e2e-setup   = `sheep doctor --fix --require e2e`: the one doctor, in SETUP mode
#   make e2e-clean   remove the venv
# The venv auto-bootstraps on first use (cached, like `npm install`) — no manual setup.
# e2e / e2e-bench need a logged-in macOS GUI session (SDL opens a real window). See e2e/README.md.

# One-time venv bootstrap: a marker file, regenerated only when requirements.txt changes.
e2e/.venv/.installed: e2e/requirements.txt
	@echo "=== Setting up the e2e Python venv (one-time; ~30s) ==="
	@cd e2e && python3 -m venv .venv \
		&& .venv/bin/pip install -q --upgrade pip \
		&& .venv/bin/pip install -q -r requirements.txt
	@touch $@

# `sheep doctor` IS the doctor -- there is no separate e2e/doctor.py any more. This target keeps
# working (it is in muscle memory and in the docs) as the SETUP mode of that one tool: --fix adds
# the interactive asset linking (it may create symlinks under e2e/assets/, only ever after you
# answer a prompt), and --require e2e NARROWS the exit code to what THIS harness needs: the build,
# plus its own venv and its own assets/ slots. It deliberately does not gate on the pinned
# assets.toml boot manifest -- the harness never opens those files, and blocking a smoke-test
# setup on a proprietary Mac OS ROM it does not use is an unactionable dead end.
#
# #3422: with NATIVE_NVRAM=on (the default) it first builds the native NVRAM creator when pnpm
# and cargo are on PATH, because the 9.2.2 lanes otherwise report UNMEASURED and a fresh
# worktree has no other step that builds it. Without the toolchain it says which lanes are
# affected and carries on; doctor's `nvram-creator` check then FAILs with the remedy and the
# exit code says the harness is not ready. NATIVE_NVRAM is passed through so that check knows
# when the creator is not needed.
e2e-setup: e2e/.venv/.installed
	@if [ "$(NATIVE_NVRAM)" = on ]; then \
	  if command -v pnpm >/dev/null 2>&1 && command -v cargo >/dev/null 2>&1; then \
	    echo "=== Building the native NVRAM creator (pnpm install + release cargo build; NATIVE_NVRAM=off skips) ==="; \
	    (cd ../SheepStation && pnpm install --frozen-lockfile) && $(MAKE) --no-print-directory nvram-creator \
	      || echo "NATIVE-NVRAM: creator setup failed; see the output above and doctor's nvram-creator line below"; \
	  else \
	    echo "NATIVE-NVRAM: NOT building the creator: $$(command -v pnpm >/dev/null 2>&1 || printf 'pnpm ')$$(command -v cargo >/dev/null 2>&1 || printf 'cargo ')not on PATH."; \
	    echo "NATIVE-NVRAM: the native-NVRAM lanes (make e2e, e2e-newworld, e2e-installed-target, e2e-*-922, e2e-ati-video, e2e-newworld-native-install, e2e-newworld-coherent-vmon) will report UNMEASURED until it is built; NATIVE_NVRAM=off runs them wire-off."; \
	  fi; \
	fi
	@NATIVE_NVRAM=$(NATIVE_NVRAM) tools/sheep doctor --fix --require e2e $(SHEEP_ARGS)

# Direct-launch e2e runners take a shared boot admission (up to NS_BOOT_SHARED_MAX outcome
# boots at once; HOW-WE-WORK "Boots"). Each claims its own VNC port (sse2e/ports.py). A caller
# already holding the exclusive lock (or running under ns-boot-lock) passes straight through.
NS_E2E_ADMIT = bash ../tools/ns-boot-lock.sh shared --purpose "make $@ ($(CURDIR))" --
# The Speedometer benchmark is a timing claim, so it takes the host exclusively.
NS_E2E_ADMIT_EXCLUSIVE = bash ../tools/ns-boot-lock.sh exclusive --purpose "make $@ ($(CURDIR))" --

# Native NVRAM on the 9.2.2 lanes (#2681). Since #2759 every eligible new SheepStation 9.2.2
# Mac boots with a persistent native NVRAM device, so the lanes that stand in for that product
# boot (`e2e`, `e2e-newworld` on *-v0228 profiles, `e2e-installed-target`, `e2e-audio-922`,
# `e2e-sound-panel-922`, `e2e-simpletext-922`, `e2e-newworld-coherent-vmon`,
# `e2e-newworld-photoshop`) do too: each run gets
# a fresh private device from the app's own creator (`silicon-sheep --nvram-exec`, see
# e2e/sse2e/native_nvram.py). NATIVE_NVRAM=off restores the earlier wire-off launch exactly,
# for regressions of the legacy path, and skips the creator build.
# The creator build is lenient ON PURPOSE: without pnpm/Rust it prints a notice and the lane
# then reports UNMEASURED with the remedy, instead of make failing before any evidence exists.
# A creator older than its Rust sources is refused by the lane, so leniency cannot hide staleness.
NATIVE_NVRAM ?= on
ifeq ($(filter on off,$(NATIVE_NVRAM)),)
$(error NATIVE_NVRAM must be on or off, got '$(NATIVE_NVRAM)')
endif
# The build runs through a content-keyed cache shared by every checkout (#3422 C): a creator
# built from byte-identical inputs (SheepStation tree, the C++ owners build.rs compiles, the
# toolchain) is copied into this checkout's target/release instead of rebuilt, and a dirty tree
# builds as before. NOT a shared CARGO_TARGET_DIR, which would let checkouts at different commits
# overwrite each other's creator. NS_NVRAM_CREATOR_CACHE=off builds without it; the script's
# header (tools/ns_nvram_creator_cache.py) owns the key and the freshness argument.
NVRAM_CREATOR_BUILD = python3 tools/ns_nvram_creator_cache.py -- sh -c 'cd ../SheepStation && pnpm vite:build && cd src-tauri && cargo build --locked --release'
NS_NVRAM_CREATOR_PREREQ = $(if $(filter on,$(NATIVE_NVRAM)),nvram-creator,)
.PHONY: nvram-creator
# #3422: on failure, name the likeliest cause (no pnpm, no cargo, no node_modules, or a real
# build error) in a banner, since a one-line notice scrolled past unnoticed on 2026-11-28. Still
# exits 0 (the leniency above). The build line cds in this same shell, so the cause check uses
# $(CURDIR) rather than a relative path.
nvram-creator:
	@$(NVRAM_CREATOR_BUILD) || { \
	  if ! command -v pnpm >/dev/null 2>&1; then why="pnpm is not on PATH (Node 26 + corepack, docs/GETTING-STARTED.md#toolchain)"; \
	  elif ! command -v cargo >/dev/null 2>&1; then why="cargo is not on PATH (install Rust with rustup)"; \
	  elif [ ! -d "$(CURDIR)/../SheepStation/node_modules" ]; then why="SheepStation dependencies are not installed (run: cd SheepStation && pnpm install --frozen-lockfile)"; \
	  else why="the build failed; its error is above"; fi; \
	  echo "NATIVE-NVRAM: ================================================================"; \
	  echo "NATIVE-NVRAM: creator build FAILED: $$why"; \
	  echo "NATIVE-NVRAM: native-NVRAM lanes will report UNMEASURED, never PASS (this step is lenient on purpose; TESTING.md)."; \
	  echo "NATIVE-NVRAM: fix it, then rerun make nvram-creator; tools/sheep doctor shows the nvram-creator check."; \
	  echo "NATIVE-NVRAM: ================================================================"; \
	}

# Non-policy host tools and standalone/live e2e targets live in mk/*.mk.
# Placed here (after SILICONSHEEP_DIR, NS_E2E_ADMIT*, NATIVE_NVRAM, NVRAM_CREATOR_BUILD,
# and NS_NVRAM_CREATOR_PREREQ) because prerequisite expressions expand at Make parse time.
include mk/host-tools.mk
include mk/e2e.mk

# `make e2e` is the supported-product guest lifecycle: universal Mac OS 9.2.2 media with its
# own v02.28 ROM (profile newworld-e2e-v0228, baseline newworld-922-v0228) -> two settled
# Finder frames -> RPC mouse capture/release -> authentic Cuda POWERDOWN -> clean exit.
# Why: 9.2.2 is the supported product target (BOOT-PAIRING-MATRIX soft-deprecation policy);
# the default regression boot must exercise it, not an OldWorld 8.6 ISO. This proves boot and
# shutdown on the read-only installer medium only; the wizard/install/Console journey is
# `e2e-golden-path`.
e2e: build-ss e2e/.venv/.installed $(NS_NVRAM_CREATOR_PREREQ)
	cd e2e && $(NS_E2E_ADMIT) .venv/bin/python run_newworld.py --profile newworld-e2e-v0228 --runs 1 --native-nvram $(NATIVE_NVRAM)

# The OldWorld/paravirtual lifecycle that `make e2e` used to run: ROM 1.1 + the Mac OS 8.6
# installer ISO (or NS_E2E_MEDIUM=disk) -> [BOOT] idle -> host->guest shutdown -> clean exit.
# Kept as the softly deprecated OldWorld path's own regression boot, and still the evidence
# `tools/gates.sh full` needs for changes reachable on the paravirtual path.
e2e-oldworld: build-ss e2e/.venv/.installed
	cd e2e && $(NS_E2E_ADMIT) .venv/bin/python run_smoke.py

# This name used to alias the assetful guest boot above, the opposite of #830's smoke contract.
# Keep that lifecycle available as `e2e`; `e2e-smoke` now names the product surface a maintainer
# can run before each commit without an Apple ROM, Mac OS media, GUI guest, or emulator process.
# Keep this as one serial recipe. Expressing check and build as peer prerequisites lets `make -j`
# race two Vite writers over SheepStation/dist, so the UI-test bundle can non-deterministically
# contain the production bootstrap that has no WebDriver bridge.
e2e-smoke:
	@cd $(SILICONSHEEP_DIR) && pnpm check \
	    && pnpm build:ui-test:app \
	    && ./test/webview/run-tour.sh --all-states
	@echo ""
	@echo "===================================================================="
	@echo "  e2e-smoke: ASSETS-FREE PRODUCT CHECK PASS"
	@echo "===================================================================="

# Split offline check+build from the packaged GUI tour so tools/gates.sh
# product-smoke holds /tmp/ns-gates-lock SHARED during the ~10 min pnpm check +
# build:ui-test:app phase and EXCLUSIVE only around the ~25s WebKit tour.
# Keep pnpm check and build:ui-test:app in one serial recipe here too so `make -j`
# cannot race two Vite writers over SheepStation/dist.
# Keep SheepStation/package.json at `cargo test -- --test-threads=1` on macOS:
# concurrent unsigned/copied-Universal child spawns (`producer`, renamed `/bin/sleep`)
# crashed `/usr/libexec/syspolicyd` in `Security::Universal::architecture()` under
# `--test-threads=2`, causing a 1200s launchd throttle (2026-12-05); sharing the
# offline lock avoids queueing without parallelizing those child launches on macOS.
.PHONY: e2e-smoke-offline e2e-smoke-tour
e2e-smoke-offline:
	@cd $(SILICONSHEEP_DIR) && pnpm check \
	    && pnpm build:ui-test:app

e2e-smoke-tour:
	@cd $(SILICONSHEEP_DIR) && ./test/webview/run-tour.sh --all-states
	@echo ""
	@echo "===================================================================="
	@echo "  e2e-smoke: ASSETS-FREE PRODUCT CHECK PASS"
	@echo "===================================================================="

# #2642: the installed-disk half of "install from the ISO, then boot the installed disk".
# Boots a private clone of SYSTEM via `sheep boot --system` (product profile, default VM
# policy: guest-controlled on 9.2.2 since #3451), headless, and requires [VM-STATE] receipts
# that agree with the published policy (sse2e/vm_policy.py), a clean $AF0 exit
# block and no modal alert in UIDUMP. Copied evidence rigs booted it on the 9.2.1-era
# heavy-ata-aim-addbus recipe instead, which ss-slot-boot.sh now refuses on 9.2.2 media.
.PHONY: e2e-nvram e2e-powerbook
NVRAM_APP_BUNDLE_BIN = $(abspath $(SILICONSHEEP_DIR)/src-tauri/target/release/bundle/macos/SheepStation.app/Contents/MacOS/SheepStation)
NVRAM_APP_ARG = $(if $(filter --app --app=%,$(NVRAM_ARGS)),,--app "$(NVRAM_APP_BUNDLE_BIN)")
e2e-nvram: build-ss e2e/.venv/.installed
	@test -n "$(SYSTEM)" || { echo "usage: make e2e-nvram SYSTEM=<installed 9.2.2 disk> [NVRAM_ARGS=...]"; exit 2; }
	cd $(SILICONSHEEP_DIR) && pnpm build:ui-test:app && pnpm vite:build
	$(NVRAM_CREATOR_BUILD)
	cd e2e && admission=$$(.venv/bin/python run_nvram.py --admission-mode --system "$(abspath $(SYSTEM))" $(NVRAM_APP_ARG) $(NVRAM_ARGS)) && bash ../tools/ns-boot-lock.sh "$$admission" --purpose "make $@ ($(CURDIR))" -- .venv/bin/python -u run_nvram.py --system "$(abspath $(SYSTEM))" $(NVRAM_APP_ARG) $(NVRAM_ARGS)

# PowerBook3,2 (via-pmu + host battery) + PowerMac3,1 (desktop) Mac OS 9.2.2 verification.
e2e-powerbook: build-ss e2e/.venv/.installed
	cd e2e && .venv/bin/python -u run_powerbook_battery_check.py $(POWERBOOK_ARGS)

# The golden path (#830): New World ROM + Mac OS 9.2 through the SheepStation Console -- the
# configuration a real user gets. Composed of independently runnable stages, so a failure can be
# re-run on its own instead of repeating the boots before it:
#   make e2e-golden-path                                   # every stage, ~10-20 min
#   make e2e-golden-path GOLDEN_ARGS="--list"              # what the stages are
#   make e2e-golden-path GOLDEN_ARGS="--stage console-lifecycle --library PATH"
# Needs assets that cannot be redistributed; `sheep doctor` says whether this machine has them.
e2e-golden-path: build-ss e2e/.venv/.installed
	cd ../SheepStation && pnpm build:ui-test
	cd e2e && .venv/bin/python -u run_golden_path.py $(if $(GOLDEN_ARGS),$(GOLDEN_ARGS),--all)

# Assets-free process-level proof of attempt isolation, receipts, and the one-retry ceiling.
test-phase-attempt-e2e:
	cd e2e && python3 test_phase_attempt_e2e.py

.PHONY: e2e-test-host-integration

ifeq ($(shell uname -s),Darwin)
E2E_OFFLINE_LANE := --e2e-lane=fast
E2E_OFFLINE_HOST_TARGET := e2e-test-host-integration
endif

e2e-test: e2e/.venv/.installed
	cd e2e && .venv/bin/python -m pytest -q -n $(if $(NS_E2E_PYTEST_JOBS),$(NS_E2E_PYTEST_JOBS),auto) $(E2E_OFFLINE_LANE)

e2e-test-host-integration: e2e/.venv/.installed
	$(MAKE) -C e2e test-host-integration

# --- #194 disk-load substrate: offline boot-volume validator (PR #211, issue #194) ---
# disk-substrate-test: run ONLY the offline boot-volume unit tests (no assets, no emulator).
#   Proves (a) the transport reader parses HFS boot volumes end-to-end against a synthetic image
#   (test_bootvol) and (b) the .Disk transport can SERVE the exact ROM mount read-sequence -
#   every read 512-aligned + in-bounds per DiskPrime's contract (test_mountseq).
disk-substrate-test: e2e/.venv/.installed
	cd e2e && .venv/bin/python -m pytest -q tests/test_bootvol.py tests/test_mountseq.py

# disk-substrate-audit: reproducible MEASURED verdict for candidate boot images. Prints, per
#   image, whether it is ROM-MOUNT-READY (the fuller check the ROM's StartBoot consumes: valid
#   'LK' boot block + blessed System Folder that resolves + a loadable 'boot' resource, on top
#   of blessed HFS + System 9.x + Mac OS ROM) WITHOUT booting. The 'bb'/'rsrc'/'rom' columns
#   show the boot-block, boot-resource, and Mac OS ROM sub-checks. Override the image list with
#   IMAGES="a.dsk b.dsk". Uses only stdlib, so it runs with the venv OR plain python3.
#   (macos921.dsk was renamed to macos-8-6.dsk on 2026-07-09 - it is an 8.6 volume whose old
#    name lied; the valid 9.x test volume is macos922.dsk.)
# NOT registry-driven, deliberately (#361): these five are a LOCAL audit convenience, not
# declared assets, and declaring five more optional entries to serve one offline audit target
# would be scope for no portability gain. `?=` overrides it; `make disk-substrate-audit
# DISK_AUDIT_IMAGES="a.dsk b.dsk"` is the supported way on another machine.
DISK_AUDIT_IMAGES ?= /Users/Shared/macemu/macos922.dsk \
                     /Users/Shared/macemu/pathB_upgrade.dsk \
                     /Users/Shared/macemu/macos9_fresh.dsk \
                     /Users/Shared/macemu/macos-8-6.dsk \
                     /Users/Shared/macemu/macos86_fresh.dsk
disk-substrate-audit:
	cd e2e && python3 -m sse2e.bootvol $(if $(IMAGES),$(IMAGES),$(DISK_AUDIT_IMAGES))

# disk-substrate-mountseq: print the modeled ROM mount READ-SEQUENCE per image and whether the
#   .Disk transport (DiskPrime semantics) can serve every mount-critical read (512-aligned +
#   in-bounds) through to the System file's 'boot' resource. Complements -audit ("is the image
#   valid") with "can the transport serve what the mount will request". Stdlib-only.
disk-substrate-mountseq:
	cd e2e && python3 -m sse2e.mountseq $(if $(IMAGES),$(IMAGES),$(DISK_AUDIT_IMAGES))

# --- OF-diff harness: OF-CI faithfulness + completeness gate (PR #211, issue #194) ---
# of-audit: run the OF-CI differential comparator (tools/of-diff.py) against the committed
#   reference corpus (real Apple PowerBook5,6 OF dump preferred; QEMU/OpenBIOS PowerMac3,1
#   fallback) and a captured HEAVY OF-CI trace. Reports, ranked by boot-impact:
#     COMPLETENESS -- (node,prop) the ROM QUERIED and we returned NOT-FOUND (measured demand)
#     FAITHFULNESS -- props we SERVE whose value != reference, binding-annotated
#   OFFLINE by default (uses the committed heavy-of-*.sample.log captures) -- no emulator/
#   assets needed, like disk-substrate-test. Refresh the HEAVY capture with:
#     tools/ss-slot-boot.sh --profile heavy-baseline --label of-audit --timeout 45 \
#       --env 'NS_OFCI_DT_DUMP=1 NS_OFCI_TRACE=1'
#     grep OFCI-DT <boot.log> > tools/oracle-corpus/heavy-of-dt-901.sample.txt
#     grep '\[OFCI\]' <boot.log> > tools/oracle-corpus/heavy-of-demand-901.sample.txt
#   Override inputs with HEAVY_DT=... DEMAND=... to audit a live capture.
of-audit:
	python3 tools/of-diff.py \
	  $(if $(HEAVY_DT),--heavy-dt $(HEAVY_DT),) \
	  $(if $(DEMAND),--demand $(DEMAND),)

# ============================================================================
# DRIFT-GATE HARNESS (tools/drift-gates/) — the standing regression harness.
# Catches drift the day it happens as the OF layer + PPC base stack are built out.
# Docs (what each gate CATCHES): tools/drift-gates/README.md.
#
#   test-all-offline  CI-able tier: NO ROM/asset/GUI. test-jit + e2e-test +
#                     Gate 2 (of-audit) + Gate 3 (poke-lint) + Gate 4 (model test).
#   test-all          Local full tier: test-all-offline + make e2e. Needs the Mac OS
#                     9.2.2 assets + a logged-in GUI session. (Gate 1, the HEAVY-era
#                     boot fingerprint, was retired in #3646.)
# ============================================================================

# Gate 2 — OF-CI completeness/faithfulness regression (offline). Fails on any NEW
# HIGH-impact completeness gap or faithfulness mismatch vs the committed baseline.
gate-of-audit:
	@python3 tools/drift-gates/gate2_of_audit.py

# Gate 3 — GATE/POKE default-consistency lint (offline). Fails when a POKE-LEDGER
# default annotation contradicts the code accessor's actual default (the #16/#17 class).
gate-poke-lint:
	@python3 tools/drift-gates/gate3_poke_lint.py

# Exact supported-ROM identities are duplicated intentionally in user docs and
# SheepStation. Keep every public surface pinned to the executable C++ manifest.
gate-rom-support-table:
	@python3 tools/rom_support_table_audit.py

# Gate 4 — INTERRUPT-CHAIN golden model test (offline, no boot). The S4 NK->68k
# level-1 delivery decision points, transcribed from measured disasm. (The broader
# src/machine suite is CI-gated separately via `make check-portable` / #319; this
# gate runs only the targeted S4 model.)
test-sysinfo-physical-source:
	@python3 tools/test_sysinfo_physical_source.py

gate-model-tests: test-sysinfo-physical-source
	@$(MAKE) -s -C src/machine test_s4_cgrp_gate
	@./src/machine/test_s4_cgrp_gate
	@$(MAKE) -s -C src/machine test_disk_mount_state
	@./src/machine/test_disk_mount_state

# --- The two parent commands ---
test-all-offline: test-jit test-powerpc test-rom-oracle test-vm-selector-census test-vm-walk-segments test-vm-return-values test-vm-postret-trail test-heartbeat test-instrument-liveness test-boot-ladder-state test-extfs-unit62-state test-boot3-tail-reach test-boot3-transaction-receipt test-c5-structural-call-receipt test-nw-vm-range-adapter test-sheep test-siliconsheep-check-if-installed e2e-test $(E2E_OFFLINE_HOST_TARGET) gate-of-audit gate-poke-lint gate-rom-support-table gate-model-tests test-rom-compat-plan check-docs-safety disk-repair-test guest-ptr-bounds-test ptch420-vm-off-test rsrc-thng-patch-test guest-fetch-fault-test past-ram-unassigned-test audio-dispatch-locator-test audio-awacs-dispatch-test test-nk-copy-dsisr-trace test-nk-copy-access vde-reconnect-policy-test sheepssl-unit-test printer-unit-test guest-settings-unit-test test-phase-attempt-e2e
	@echo ""
	@echo "===================================================================="
	@echo "  test-all-offline: ALL EXECUTED OFFLINE GATES GREEN"
	@if [ -d "$(SILICONSHEEP_DIR)/node_modules/vitest" ]; then \
	    echo "  SheepStation UI/Rust: RUN and green"; \
	else \
	    echo "  SheepStation UI/Rust: SKIPPED (dependencies not installed; tier is incomplete)"; \
	fi
	@echo "  (JIT + heartbeat + tools + e2e units + offline audits)"
	@echo "  --------------------------------------------------------------"
	@echo "  OF WHICH, STRUCTURAL (#1307): test-c5-structural-call-receipt and"
	@echo "  test-nw-vm-range-adapter include SOURCE-SHAPE suites. Those assert"
	@echo "  that a seam is PRESENT IN THE SOURCE TEXT -- not that it executes,"
	@echo "  is reached on any arm, or returns a correct value. A seam wrapped"
	@echo "  in 'if (false)' passes them. Green here is NEVER pillar or boot"
	@echo "  evidence; see 'make test-source-shape' and docs/DIAGNOSTICS.md."
	@echo "===================================================================="

test-all: test-all-offline e2e
	@echo ""
	@echo "===================================================================="
	@echo "  test-all: ALL EXECUTED GATES GREEN (offline + e2e)"
	@if [ -d "$(SILICONSHEEP_DIR)/node_modules/vitest" ]; then \
	    echo "  SheepStation UI/Rust: RUN and green"; \
	else \
	    echo "  SheepStation UI/Rust: SKIPPED (dependencies not installed; suite is incomplete)"; \
	fi
	@echo "===================================================================="

# bootstate-diff: the #201-CLASS DETECTOR. Diffs a HEAVY boot-state capture (emitted by the
#   NS_M18_BOOTSTATE gate, module src/machine/ns_bootstate.cpp) against the QEMU reference
#   corpus (tools/oracle-corpus/heap-diff-901.json) and reports the EARLIEST boot MILESTONE
#   whose guest-STATE diverges -- catching the SOURCE (an early state divergence) of a
#   #201-class FAITHFUL-ROM crash, NOT its downstream park symptom ~6M records later.
#   Playbook:  docs/newworld-boot/BOOTSTATE-DIVERGENCE-PLAYBOOK.md
#   Design:    docs/archive/2026-07/planning/newsheep/2026-07-11-bootstate-divergence-detector.md
#   Capture a fresh HEAVY vector first (needs admitted ROM/media + a logged-in GUI session):
#     tools/ss-slot-boot.sh --profile heavy-baseline --label bootstate --timeout 50 \
#       --setenv 'NS_M18_BOOTSTATE=/path/to/unique-heavy-bs.json'
#   then: make bootstate-diff BS_HEAVY=/path/to/unique-heavy-bs.json
#   OFFLINE by default: runs against the committed heavy-bootstate-901.sample.json capture
#   (like of-audit) -- no emulator/assets needed. Override BS_HEAVY to audit a live capture.
BS_HEAVY ?= tools/oracle-corpus/heavy-bootstate-901.sample.json
bootstate-diff:
	python3 tools/ss-bootstate-diff.py --heavy $(BS_HEAVY)

# frontier-check -- THE ANTI-STALENESS MECHANISM for the boot profiles (2026-07-14).
#
# Boots BOTH canonical profiles (heavy-baseline = the control, heavy-frontier = the machine we
# are trying to make work) and asserts each one still reaches its RECORDED 68k spin PC. If a
# profile has rotted -- gates renamed, defaults flipped, a frontier moved -- THIS FAILS LOUDLY
# instead of the profile quietly lying to the next agent (the fate of heavy-40-baseline, which
# sat stale for weeks and was DELETED).
#
# WHY A MAKE TARGET AND NOT A DOC: the trajectory-diff tool went unused for months despite its
# own header describing exactly the problem it solved -- because a doc cannot fail. A check can.
# Run this whenever the frontier moves, and whenever you touch a gate default.
# hwm (PROGRESS-HWM) counts distinct 68k PCs (r24) at C-DISPATCHED arena block entries.  Since the
# arena jump cache (#2927 C4 stage 3b, default on) about 90% of arena entries are inline hits, so
# hwm is a sample and runs lower than before (heavy-frontier, 2026-11-15, one boot each: 2436 on,
# 2833 with NS_JIT_JUMP_CACHE_ARENA=0).  Both arms already FAIL this rule on main (hwm < 6000 and
# old-park heartbeats present): the heavy-frontier profile is stale independently of 3b, so the
# threshold was NOT re-set from it; fix the profile first, then set the threshold from on-arm values.
frontier-check:
	@echo "== frontier-check: booting the two canonical profiles (~2 min) =="
	@fail=0; \
	echo "-- heavy-baseline (expect 68k spin PC = 0x500047b0 -- the SysError park, the CONTROL)"; \
	rd=$$(tools/ss-slot-boot.sh --profile heavy-baseline 2>&1 | grep -oE 'RUNDIR=[^ ]+' | cut -d= -f2); \
	got=$$(grep -oE '68kPC\(r24\)=[0-9a-f]+' $$rd/boot.log | sort | uniq -c | sort -rn | head -1 | grep -oE '[0-9a-f]+$$'); \
	pm=$$(grep -oE 'program_max=[0-9]+' $$rd/boot.log | tail -1); \
	if echo "$$got" | grep -qE '^500047b0$$'; then echo "   OK   $$pm  spin=0x$$got"; \
	else echo "   FAIL $$pm  spin=0x$$got (expected 0x500047b0)  -- the profile is STALE or the boot regressed"; fail=1; fi; \
	echo "-- heavy-frontier (expect deep-MemMgr compute spin: hwm>=6000 AND old parks GONE)"; \
	echo "   (OFCI_ADB default-ON clears the Cuda wall -> System-RAM spin has NO 68kPC(r24)"; \
	echo "    heartbeat, so we assert the plumbing-immune progress high-water mark + park absence)"; \
	rd=$$(tools/ss-slot-boot.sh --profile heavy-frontier 2>&1 | grep -oE 'RUNDIR=[^ ]+' | cut -d= -f2); \
	pm=$$(grep -oE 'program_max=[0-9]+' $$rd/boot.log | tail -1); \
	hwm=$$(grep -oE 'hwm=[0-9]+' $$rd/boot.log | grep -oE '[0-9]+' | sort -rn | head -1); \
	oldpark=$$(grep -cE '68kPC\(r24\)=(500047b0|50009c9e|50009ca4)' $$rd/boot.log); \
	if [ "$${hwm:-0}" -ge 6000 ] && [ "$${oldpark:-1}" -eq 0 ]; then echo "   OK   $$pm  hwm=$$hwm  old-park-heartbeats=$$oldpark"; \
	else echo "   FAIL $$pm  hwm=$${hwm:-none}  old-park-heartbeats=$${oldpark:-?} (expected hwm>=6000, old-park-heartbeats=0)  -- the profile is STALE or the boot regressed"; fail=1; fi; \
	if [ $$fail -ne 0 ]; then \
	  echo ""; \
	  echo "A profile no longer reproduces its recorded signature."; \
	  echo "Either the boot regressed, or the profile is stale. FIX THE PROFILE -- do not"; \
	  echo "hand-roll an env string around it (that is how we ended up with no standard boot)."; \
	  echo "See tools/boot-profiles/heavy-frontier.profile and the promotion rule in it."; \
	  exit 1; \
	fi; \
	echo ""; echo "Both profiles reproduce their recorded signatures."

e2e-clean:
	rm -rf e2e/.venv

ui-dump: e2e/.venv/.installed
	@test -n "$(NS_UI_DUMP_DIR)" || { echo "Set NS_UI_DUMP_DIR (the dir the running emulator uses)"; exit 1; }
	cd e2e && .venv/bin/python -m sse2e.uidump "$(NS_UI_DUMP_DIR)"

# test-rom (#1893): the script owns ROM resolution, the compressed-ROM refusal, the pure-bash
# watchdog and the verdict line. ROM=... given to make reaches it through the environment
# (make exports command-line variables), so no path is re-parsed by the shell here -- the
# 9500 ROM's real filename contains spaces and `&`. Exit: 0 PASS, 1 FAIL, 2 REFUSED,
# 3 UNMEASURED; only 0 is a pass.
test-rom: build-rom-harness
	@tools/test-rom.sh

# test-rom-oracle: check the rom-harness reference interpreter itself (#1892, #1902,
# #1914). test-rom treats interpret_block() as the truth, so an oracle bug is
# reported as a JIT mismatch; this pins the oracle's linked-branch LR rules, its
# CR-logical ops, XO-form OE overflow and bclr/bcctr target alignment against
# hand-computed ISA results. Deterministic, no ROM, no JIT, well under a second.
test-rom-oracle: build-rom-harness
	@$(ROM_HARNESS) --selftest-oracle

# harness-count: derive both runtime lanes from the one real source. The exception
# entries are a conditional suffix, so a single undifferentiated count is misleading.
harness-count:
	@total="$$(grep -cE '^TEST_ORDER\+=\(' jit-test/run.sh)"; \
		exception="$$(grep -cE '^TEST_ORDER\+=\(fpscr_exc_' jit-test/run.sh)"; \
		printf 'harness vectors: default=%d exception-enabled=%d (adds %d)\n' \
			"$$((total - exception))" "$$total" "$$exception"

# env-audit (#216 Part B2): unified ENVIRONMENT-DEMAND report — what the real ROM
# asked (per surface) vs what HEAVY provided vs the QEMU reference. OFFLINE and
# replayable: parses the committed NR-demand capture (tools/oracle-corpus/
# nr-demand-901.sample.log), never boots. Regenerate the capture with a HEAVY
# 8-gate boot + NS_M18_NR_DEMAND=/path/out.log. Pass NR=... to point at a fresh
# capture. This is the demand-side companion to make of-audit.
env-audit:
	@python3 tools/env-audit.py $(if $(NR),--nr $(NR),)

# Semantic address records gate. Validates docs/newworld-boot/addresses.tsv, the
# generated cross-section and .inc, and COMPILES AND RUNS the real C++ resolver
# against the 50 pinned pre-migration symbols (#1219 W2.1). Offline, ~20s. The
# repo-root gate loop (tools/gates.sh) runs the same checker; this target exists
# so it is reachable from the SheepShaver-side make surface too, the way
# check-docs-safety is.
.PHONY: test-addresses-tsv
test-addresses-tsv:
	@cd .. && python3 -m unittest discover -s tools -p test_check_addresses_tsv.py -v

.PHONY: test-claim-references
test-claim-references:
	@cd .. && python3 -m unittest -v tools/test_claim_references.py
	@cd .. && python3 tools/check_claim_references.py

# #1746: the freshness tripwire checked 1 of the 3 shas HANDOFF carries, so a restamp that
# missed the reader-facing banner passed. The unit test pins the predicate (no git repo
# needed); check_handoff_freshness.py itself stays in the repo-root doc-gate loop, where it
# needs a real checkout to compute drift.
.PHONY: test-handoff-freshness
test-handoff-freshness:
	@cd .. && python3 -m unittest -v tools/test_handoff_freshness.py

check-addresses-tsv:
	@tools/check-addresses-tsv.sh

# Doc lint: no tracked (non-archived) doc may instruct a kill-by-name of SheepShaver;
# that can destroy another agent's/user's live run. See tools/check-docs-safety.sh.
check-docs-safety:
	@tools/check-docs-safety.sh

ui-introspect-test: ui-introspect-serialize-test
	@mkdir -p $(HOST_TEST_BIN_DIR)
	$(CXX) -std=c++17 -Wall -o $(HOST_TEST_BIN_DIR)/ui_introspect_test src/ui_introspect_test.cpp
	$(HOST_TEST_BIN_DIR)/ui_introspect_test

disk-repair-test:
	@mkdir -p $(HOST_TEST_BIN_DIR)
	$(CXX) -std=c++17 -Wall -o $(HOST_TEST_BIN_DIR)/disk_repair_test src/disk_repair_test.cpp
	$(HOST_TEST_BIN_DIR)/disk_repair_test
	python3 tools/test_disk_repair_debug_source.py
	python3 tools/test_disk_repair_memory.py

guest-ptr-bounds-test:
	@mkdir -p $(HOST_TEST_BIN_DIR)
	$(CXX) -std=c++17 -Wall -o $(HOST_TEST_BIN_DIR)/guest_ptr_bounds_test src/guest_ptr_bounds_test.cpp
	$(HOST_TEST_BIN_DIR)/guest_ptr_bounds_test

# #1897: pure matchers for the NewWorld VM-off regime's ptch 420 StartVM handling
# (the #1198 stub and the NS_M18_VM_OFF_VMOFFERR route). Offline, no assets.
ptch420-vm-off-test:
	@mkdir -p $(HOST_TEST_BIN_DIR)
	$(CXX) -std=c++17 -Wall -Wextra -Werror -o $(HOST_TEST_BIN_DIR)/ptch420_vm_off_test src/ptch420_vm_off_test.cpp
	$(HOST_TEST_BIN_DIR)/ptch420_vm_off_test

# #1897: the 'thng' audio-sifter patch on host bytes (never Host2MacAddr). Offline, no assets.
rsrc-thng-patch-test:
	@mkdir -p $(HOST_TEST_BIN_DIR)
	$(CXX) -std=c++17 -Wall -Wextra -Werror -I src/include -o $(HOST_TEST_BIN_DIR)/rsrc_thng_patch_test src/rsrc_thng_patch_test.cpp
	$(HOST_TEST_BIN_DIR)/rsrc_thng_patch_test

# #1884: the SIGSEGV handler's "this fatal fault IS the interpreter fetch of pc" predicate,
# including one real host fault through a private PROT_NONE page (no emulator, no boot).
past-ram-unassigned-test:
	@mkdir -p $(HOST_TEST_BIN_DIR)
	$(CXX) -std=c++17 -Wall -Wextra -Werror -I src/include -o $(HOST_TEST_BIN_DIR)/past_ram_unassigned_test src/past_ram_unassigned_test.cpp src/machine/a64_mmio_decode.cpp
	$(HOST_TEST_BIN_DIR)/past_ram_unassigned_test

guest-fetch-fault-test:
	@mkdir -p $(HOST_TEST_BIN_DIR)
	$(CXX) -std=c++17 -Wall -Wextra -Werror -I src/include -o $(HOST_TEST_BIN_DIR)/guest_fetch_fault_test src/guest_fetch_fault_test.cpp
	$(HOST_TEST_BIN_DIR)/guest_fetch_fault_test

audio-dispatch-locator-test:
	@mkdir -p $(HOST_TEST_BIN_DIR)
	$(CXX) -std=c++17 -Wall -I src/include -o $(HOST_TEST_BIN_DIR)/audio_dispatch_locator_test src/audio_dispatch_locator_test.cpp
	$(HOST_TEST_BIN_DIR)/audio_dispatch_locator_test

audio-awacs-dispatch-test:
	@mkdir -p $(HOST_TEST_BIN_DIR)
	$(CXX) -std=c++17 -Wall -Wextra -Werror -I src/include -o $(HOST_TEST_BIN_DIR)/audio_awacs_dispatch_test src/audio_awacs_dispatch_test.cpp
	$(HOST_TEST_BIN_DIR)/audio_awacs_dispatch_test

# #1170 Task-1.0: pure-logic micro-test for the read-only DSISR-at-fault
# diagnostic (site table, branch classification, wire format). No CPU/boot
# needed -- see ns_nk_copy_dsisr_trace_test.cpp.
test-nk-copy-dsisr-trace:
	@mkdir -p $(HOST_TEST_BIN_DIR)
	$(CXX) -std=c++17 -Wall -Wextra -Werror -I src/include -o $(HOST_TEST_BIN_DIR)/ns_nk_copy_dsisr_trace_test \
		src/ns_nk_copy_dsisr_trace_test.cpp
	$(HOST_TEST_BIN_DIR)/ns_nk_copy_dsisr_trace_test

# #1170 Task-1: pure-logic micro-test for the fault-chain classifier (site
# admission, table-selector classification, outer-completion/nested-retry
# closure classification, retry-without-mapping-production decision). No
# CPU/boot needed -- see ns_nk_copy_access_test.cpp and ns_nk_copy_access.h.
test-nk-copy-access:
	@mkdir -p $(HOST_TEST_BIN_DIR)
	$(CXX) -std=c++17 -Wall -Wextra -Werror -I src/include -o $(HOST_TEST_BIN_DIR)/ns_nk_copy_access_test \
		src/ns_nk_copy_access_test.cpp
	$(HOST_TEST_BIN_DIR)/ns_nk_copy_access_test

# Offline unit test of the memory-walking serializers (ui_introspect.cpp) against a mock big-endian
# RAM via the stub headers in src/uitest/ (selected by -I order, real build untouched).
ui-introspect-serialize-test:
	@mkdir -p $(HOST_TEST_BIN_DIR)
	$(CXX) -std=c++17 -Wall -I src/uitest -o $(HOST_TEST_BIN_DIR)/ui_introspect_serialize_test src/ui_introspect_serialize_test.cpp
	$(HOST_TEST_BIN_DIR)/ui_introspect_serialize_test

# #1129 regression test: mechanically reproduces the Cocoa "NSWindow geometry should only be
# modified on the main thread!" hazard by calling a VERBATIM copy of video_sdl3.cpp's
# create/destroy-window-on-main marshaling mechanism from a background thread against a real
# SDL3 video subsystem, and asserts the process survives and the callbacks actually ran on the
# main thread. NOT a live --gui boot test -- see the file header for exactly what it does and
# does not prove. Real (brief, hidden) window creation/teardown, so this needs a display; it is
# NOT part of test-all-offline.
test-sdl-mainthread:
	@mkdir -p $(HOST_TEST_BIN_DIR)
	$(CXX) -std=c++17 -Wall $$(pkg-config --cflags sdl3) -o $(HOST_TEST_BIN_DIR)/video_sdl3_mainthread_test ../shared/SDL/video_sdl3_mainthread_test.cpp $$(pkg-config --libs sdl3)
	$(HOST_TEST_BIN_DIR)/video_sdl3_mainthread_test

# #1221 source contract: SDL2 must call window create/destroy inline when its
# normal lifecycle is already on the process main thread. This is deliberately
# offline; the SDL2 link and Finder journeys cover the real backend separately.
test-sdl2-mainthread-contract:
	python3 tools/test_sdl2_mainthread_contract.py

# #1221 wrapper contract: a caller may select the retained Finder artifact
# location without leaking that wrapper-only control into the runner baseline.
test-sdl2-finder-handoff-contract:
	python3 tools/test_sdl2_finder_handoff.py

ensure-xvfb:
	@pgrep -x Xvfb > /dev/null 2>&1 || \
		{ Xvfb :99 -screen 0 800x600x24 & sleep 1; echo "Started Xvfb :99"; }

ensure-prefs:
	@rom='$(or $(ROM),$(LEGACY_OLDWORLD_ROM))'; test -n "$$rom" || { \
	  echo "ensure-prefs: no OldWorld ROM. Pass ROM=/path, or stage the rom-copland-tnt asset" >&2; \
	  echo "  declared in tools/assets.toml (tools/sheep resolve rom-copland-tnt; see docs/INSTALLER-MEDIA.md)." >&2; \
	  exit 2; }
	@mkdir -p $(PREFS_DIR)
	@printf 'rom $(or $(ROM),$(LEGACY_OLDWORLD_ROM))\ndisk $(DISK)\nramsize 134217728\nscreen win/640/480\ndisplaycolordepth 8\nnosound true\nnocdrom true\nnogui true\nignoreillegal true\nvncserver true\nvncport $(VNC_PORT)\ncpuclock 500\n' > $(PREFS_FILE)
	@if [ -f "$(BENCH_DISK)" ]; then \
		grep -q "Benchmark" $(PREFS_FILE) || \
		echo "disk $(BENCH_DISK)" >> $(PREFS_FILE); \
	fi

run: build-ss ensure-xvfb ensure-prefs kill
	@echo "=== Starting SheepShaver (interpreter) on VNC port $(VNC_PORT) ==="
	@GDK_BACKEND=x11 SDL_VIDEODRIVER=x11 DISPLAY=:99 HOME=$(PREFS_DIR) \
		$(NS_BIN) > /dev/null 2>/tmp/ss-stderr.log &
	@sleep 2
	@echo "PID: $$(pgrep -x SheepShaver | head -1)"
	@echo "VNC: vnc://localhost:$(VNC_PORT)"

run-jit: build-ss ensure-xvfb ensure-prefs kill
	@echo "=== Starting SheepShaver (JIT) on VNC port $(VNC_PORT) ==="
	@NS_USE_JIT=1 GDK_BACKEND=x11 SDL_VIDEODRIVER=x11 DISPLAY=:99 HOME=$(PREFS_DIR) \
		$(NS_BIN) > /dev/null 2>/tmp/ss-jit-stderr.log &
	@sleep 2
	@echo "PID: $$(pgrep -x SheepShaver | head -1)"
	@echo "VNC: vnc://localhost:$(VNC_PORT)"

run-tmux: build-ss ensure-xvfb ensure-prefs
	@echo "=== Starting SheepShaver in tmux session $(TMUX_SESSION) ==="
	@tmux has-session -t $(TMUX_SESSION) 2>/dev/null && tmux kill-session -t $(TMUX_SESSION) || true
	@rm -f $(TMUX_LOG)
	@tmux new-session -d -s $(TMUX_SESSION) \
		"cd '$(CURDIR)/$(NS_DIR)' && \
		echo '[start '$$(date -Is)'] interpreter' >> '$(TMUX_LOG)' && \
		env GDK_BACKEND=x11 SDL_VIDEODRIVER=x11 DISPLAY=:99 HOME='$(PREFS_DIR)' ./SheepShaver >> '$(TMUX_LOG)' 2>&1; \
		rc=\$$?; echo '[exit '\$$rc' '$$(date -Is)']' >> '$(TMUX_LOG)'; exec bash"
	@sleep 2
	@echo "tmux: $(TMUX_SESSION)"
	@echo "log:  $(TMUX_LOG)"
	@echo "VNC:  vnc://localhost:$(VNC_PORT)"
	@tmux has-session -t $(TMUX_SESSION) >/dev/null 2>&1 && echo "session alive" || echo "session exited"

run-jit-tmux: build-ss ensure-xvfb ensure-prefs
	@echo "=== Starting SheepShaver (JIT) in tmux session $(TMUX_SESSION) ==="
	@tmux has-session -t $(TMUX_SESSION) 2>/dev/null && tmux kill-session -t $(TMUX_SESSION) || true
	@rm -f $(TMUX_LOG)
	@tmux new-session -d -s $(TMUX_SESSION) \
		"cd '$(CURDIR)/$(NS_DIR)' && \
		echo '[start '$$(date -Is)'] jit' >> '$(TMUX_LOG)' && \
		env NS_USE_JIT=1 GDK_BACKEND=x11 SDL_VIDEODRIVER=x11 DISPLAY=:99 HOME='$(PREFS_DIR)' ./SheepShaver >> '$(TMUX_LOG)' 2>&1; \
		rc=\$$?; echo '[exit '\$$rc' '$$(date -Is)']' >> '$(TMUX_LOG)'; exec bash"
	@sleep 2
	@echo "tmux: $(TMUX_SESSION)"
	@echo "log:  $(TMUX_LOG)"
	@echo "VNC:  vnc://localhost:$(VNC_PORT)"
	@tmux has-session -t $(TMUX_SESSION) >/dev/null 2>&1 && echo "session alive" || echo "session exited"

tmux-attach:
	@tmux attach -t $(TMUX_SESSION)

tmux-log:
	@cat $(TMUX_LOG)

tmux-stop:
	@tmux has-session -t $(TMUX_SESSION) 2>/dev/null && tmux kill-session -t $(TMUX_SESSION) || true
	@echo "Stopped tmux session: $(TMUX_SESSION)"

screenshot:
	@export PATH="$$HOME/.local/bin:$$PATH"; \
	vncdotool -s 127.0.0.1::$(VNC_PORT) capture /workspace/tmp/ss-screenshot-$$(date +%H%M%S).png 2>&1 && \
		echo "Saved: /workspace/tmp/ss-screenshot-$$(date +%H%M%S).png" || \
		echo "VNC not available on port $(VNC_PORT)"

kill:
	@echo "Refusing to kill SheepShaver processes by name." >&2
	@echo "Use tools/ss-reap.sh for a stale slot-owned PID; never terminate another checkout's VM." >&2
	@exit 2

# A configured sub-build owns its complete generated-product graph. The bounded
# fallback avoids guessing at generated paths before configure has run.
clean:
	@if [ -f $(NS_DIR)/Makefile ]; then \
		$(MAKE) -C $(NS_DIR) clean; \
	else \
		rm -f $(NS_DIR)/obj/ppc-jit.o $(NS_BIN); \
	fi
	@cd rom-harness && $(MAKE) clean 2>/dev/null; true
	@rm -f $(HEARTBEAT_TEST)
	@rm -rf $(HOST_TEST_BIN_DIR)
	@echo "Clean complete"
# Fail-closed diagnostic for authentic repeated same-PID Restart artifacts.
# Supply RESTART_LOG=/path/to/boot.log from a live run.
.PHONY: test-restart-contract
test-restart-contract:
	@test -n "$(RESTART_LOG)" || (echo "RESTART_LOG is required" >&2; exit 2)
	@python3 e2e/restart_contract.py "$(RESTART_LOG)" --enabled --cycles=2

# Guest-generated code: a PPC loop writes `li r3,k; blr`, flushes, calls it, through
# execute() with the JIT active, so guest icbi/isync reach the JIT through the interpreter
# bridge (test-jit-chain-invalidation calls the invalidation API directly). Variants b, c and
# d's second buffer pin the emulator's CURRENT stale choice (architecturally undefined
# without icbi/isync), not hardware behaviour; XLATE (the >1 MiB full-flush fail-safe) is not
# covered. Asset-free; variants are defined in the runner's docstring.
.PHONY: test-jit-guest-codegen
test-jit-guest-codegen: build-ss
	@python3 jit-test/run-jit-guest-codegen.py --binary src/Unix/SheepShaver

.PHONY: test-jit-content-reuse
test-jit-content-reuse: build-ss
	@python3 jit-test/run-content-reuse.py --binary src/Unix/SheepShaver

.PHONY: test-jit-xl-cross-chain
test-jit-xl-cross-chain: build-ss
	@python3 jit-test/run-xl-cross-chain.py --binary src/Unix/SheepShaver

.PHONY: test-jit-xl-high-va-handoff
test-jit-xl-high-va-handoff: build-ss
	@python3 jit-test/run-xl-high-va-handoff.py --binary src/Unix/SheepShaver

# #36 Wave 2 GO #5: FEX InstCountCI-style golden AArch64 JIT codegen regression gate
# (flat + XLATE via SheepShaver NS_TEST_HEX_FILE + NS_JIT_DUMP_ARM64; asset-free, <5s).
.PHONY: test-jit-codegen
test-jit-codegen: build-ss
	@python3 tools/check_jit_codegen.py --binary src/Unix/SheepShaver

# #36 Wave 2 Lead 8B: native NEON 128-bit AltiVec shifts (vsl/vsr/vslo/vsro). Asset-free.
.PHONY: test-jit-altivec-shift128
test-jit-altivec-shift128: build-ss
	@python3 jit-test/run-altivec-shift128.py --binary src/Unix/SheepShaver

# #3174 WP6: translated-access fast hit path (NS_JIT_XLATE_FAST_HIT): fixture against the
# overlay it replaces, six mutation controls, the switch default and rollback.  Asset-free.
.PHONY: test-jit-xlate-fast-hit
test-jit-xlate-fast-hit: build-ss
	@python3 jit-test/run-xlate-fast-hit.py --binary src/Unix/SheepShaver --wp3-arena-census

.PHONY: test-jit-xlate-stwcx
test-jit-xlate-stwcx: build-ss
	@python3 jit-test/run-xlate-stwcx.py --binary src/Unix/SheepShaver

# #36 Item 10.2b: objdump verification that Tier-1 -mgeneral-regs-only leaf fast-fill has
# ZERO FP/SIMD/FPCR/FPSR instructions and ZERO external calls.
.PHONY: test-jit-xlate-leaf-nosimd
test-jit-xlate-leaf-nosimd: build-ss
	@python3 tools/test_xlate_leaf_nosimd.py --obj src/Unix/obj/ns_xlate_jit_leaf.o --binary src/Unix/SheepShaver

# #3730: 32-bit guest EA wrap past 2^32 (loads, stores, XLATE aperture/paged/mixed, lq/lmw/stmw/seq, CR0, interp).
.PHONY: test-jit-ea-wrap
test-jit-ea-wrap: build-ss
	@python3 jit-test/run-ea-wrap.py --binary src/Unix/SheepShaver --census-on-pass

.PHONY: test-jit-indirect-fallthrough
test-jit-indirect-fallthrough: build-ss
	@python3 jit-test/run-indirect-fallthrough.py --binary src/Unix/SheepShaver

.PHONY: test-jit-indirect-lookup
test-jit-indirect-lookup: build-ss
	@python3 jit-test/run-indirect-lookup.py --binary src/Unix/SheepShaver
.PHONY: test-jit-ras-edge
test-jit-ras-edge: build-ss
	@python3 jit-test/run-ras-edge.py --binary src/Unix/SheepShaver
.PHONY: test-jit-guest-clock-latch
test-jit-guest-clock-latch: build-ss
	@python3 jit-test/run-guest-clock-latch.py --binary src/Unix/SheepShaver
.PHONY: test-jit-arena-lookup
test-jit-arena-lookup: build-ss
	@python3 jit-test/run-arena-lookup.py --binary src/Unix/SheepShaver
.PHONY: test-jit-guest-cycle-sampler
test-jit-guest-cycle-sampler: build-ss
	@python3 jit-test/run-guest-cycle-sampler.py --binary src/Unix/SheepShaver
.PHONY: test-jit-flush-wake
test-jit-flush-wake: build-ss
	@python3 jit-test/run-flush-wake.py --binary src/Unix/SheepShaver
.PHONY: test-jit-flush-gap
test-jit-flush-gap: build-ss
	@python3 jit-test/run-flush-gap.py --binary src/Unix/SheepShaver
# #3245: installer PSN-publish compile hook on real generated code, switch on/off/other.
# Asset-free; the hook's guard and mutation controls are tools/test_installer_psn_fix.py.
.PHONY: test-jit-installer-psn-fix
test-jit-installer-psn-fix: build-ss
	@python3 jit-test/run-installer-psn-fix.py --binary src/Unix/SheepShaver

test-jit: test-wp3-line

.PHONY: test-wp3-line
test-wp3-line: build-ss
	@python3 jit-test/run-wp3-line.py --binary src/Unix/SheepShaver
	@python3 jit-test/run-wp3-line.py --binary src/Unix/SheepShaver --observer

.PHONY: test-jit-host-quit-depth
test-jit-host-quit-depth: build-ss
	@python3 jit-test/run-host-quit-depth.py --binary src/Unix/SheepShaver

.PHONY: test-jit-cpu-lifetime
test-jit-cpu-lifetime: build-ss
	@python3 jit-test/run-cpu-lifetime.py --binary src/Unix/SheepShaver

.PHONY: test-jit-retry-tail-reuse
test-jit-retry-tail-reuse: build-ss
	@python3 jit-test/run-retry-tail-reuse.py --binary src/Unix/SheepShaver
	@python3 jit-test/run-retry-tail-reuse.py --binary src/Unix/SheepShaver --sc-policy 1
	@python3 jit-test/run-retry-tail-reuse.py --binary src/Unix/SheepShaver --native-sysreg 0

# Copied endpoint ownership, overflow and last-phase reset semantics.
test-jit-native-phase-map:
	@map_test="$$(mktemp -t ss-jit-native-map.XXXXXX)"; \
	trap 'rm -f "$$map_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -I $(JIT_DIR) -o "$$map_test" \
		src/jit_native_phase_map_test.cpp && "$$map_test"

.PHONY: test-loader-read-hooks
test-loader-read-hooks: build-ss
	@python3 jit-test/test-loader-read-hooks.py

# Production CPU-thread native guard, asset-free synthetic callbacks/HTAB.
.PHONY: test-native-guard
test-native-guard: build-ss
	python3 jit-test/run-native-guard.py
	$(MAKE) -C rom-harness
	./rom-harness/rom-harness --native-guard-policy-test

# Actual OF/provider/exit and native owner/pump controls; synthetic CPU context.
.PHONY: test-ofci-cpu
test-ofci-cpu: build-ss
	python3 jit-test/run-ofci-cpu.py

# Bounded independent PPC differential (#2807). Only stdlib integrity controls
# run automatically: the native/oracle lane requires a separately pinned macOS
# arm64 library and explicit durable output ownership. No default lane changes.
.PHONY: test-pragmatic-controls test-ppc-differential
test-pragmatic-controls:
	@cd jit-test && python3 -m unittest -v test_pragmatic_controls

PPC_DIFFERENTIAL_PYTHON ?= python3
PPC_DIFFERENTIAL_SEEDS ?= 1000
test-ppc-differential:
	@test -n "$(PPC_DIFFERENTIAL_OUTPUT)" -a -n "$(PPC_DIFFERENTIAL_BUILD_RECEIPT)" || { echo 'Set PPC_DIFFERENTIAL_OUTPUT (new absolute directory) and PPC_DIFFERENTIAL_BUILD_RECEIPT'; exit 2; }
	@cd .. && $(PPC_DIFFERENTIAL_PYTHON) SheepShaver/jit-test/pragmatic-differential.py --binary SheepShaver/src/Unix/SheepShaver --build-receipt "$(PPC_DIFFERENTIAL_BUILD_RECEIPT)" --output "$(PPC_DIFFERENTIAL_OUTPUT)" --seeds "$(PPC_DIFFERENTIAL_SEEDS)"
	@$(MAKE) --no-print-directory test-pragmatic-provenance PPC_DIFFERENTIAL_PYTHON="$(PPC_DIFFERENTIAL_PYTHON)"

# Oracle-loader provenance controls (#3646 D9). They load the pinned Unicorn image, so they
# need PPC_DIFFERENTIAL_PYTHON and stay out of the stdlib-only test-pragmatic-controls lane
# that test-tools-ci runs on Linux CI.
.PHONY: test-pragmatic-provenance
test-pragmatic-provenance:
	@cd jit-test && $(PPC_DIFFERENTIAL_PYTHON) -m unittest -v test_pragmatic_provenance

# #3256: actual native word operands, observer ABI and fail-closed fault/patch custody.
.PHONY: test-jit-wp4-context-native
test-jit-wp4-context-native: build-ss
	@python3 jit-test/run-wp4-context-native.py --binary src/Unix/SheepShaver --output "$${TMPDIR:-/tmp}/wp4-context-native.$$$$"
