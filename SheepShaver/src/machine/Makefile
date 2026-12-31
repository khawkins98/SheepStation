# Standalone unit tests for the machine layer (no emulator build needed).
NS_CCACHE := $(wildcard ../../tools/core/ns-ccache)
ifeq ($(origin CXX),default)
CXX      = $(if $(NS_CCACHE),$(NS_CCACHE) clang++,clang++)
endif
CXXFLAGS = -std=c++11 -Wall -g
MACHINE_BUILD_JOBS ?= $(or $(BUILD_JOBS),6)
MACHINE_SUBMAKE_JOBS = $(if $(filter -j% --jobserver%,$(MAKEFLAGS)),,-j$(MACHINE_BUILD_JOBS))
# The standalone test build defines out sysdeps.h; force-include the standard headers it
# would have provided so the suite builds under strict (Linux/libstdc++) includes too — not
# just macOS/libc++ where these come in transitively. (Fixes the CI portability gap, #283.)
CPPFLAGS = -I. -I../include -DMACHINE_PROFILE_STANDALONE_TEST \
           -include cstdint -include cstring -include cstdlib -include cstdio -include cassert \
           -MMD -MP

# Compile multi-source targets one TU at a time so -MMD -MP captures headers
# for every input (a single `$(CXX) -MMD -MP -o $@ a.cpp b.cpp` overwrites $@.d
# with only the final TU).
define link_with_deps
	@mkdir -p build/obj/$@
	@objs=""; deps=""; \
	for src in $(2); do \
	  case "$$src" in \
	    *.o) objs="$$objs $$src" ;; \
	    *) \
	      key=$$(printf '%s' "$$src" | tr '/.' '_-'); \
	      obj="build/obj/$@/$$key.o"; \
	      dep="build/obj/$@/$$key.d"; \
	      $(CXX) $(CXXFLAGS) $(CPPFLAGS) $(1) -MF "$$dep" -MT "$@" -c "$$src" -o "$$obj" || exit $$?; \
	      objs="$$objs $$obj"; \
	      deps="$$deps $$dep" ;; \
	  esac; \
	done; \
	$(CXX) $(CXXFLAGS) $(1) $(3) -o "$@" $$objs && \
	cat $$deps > "$@.d"
endef

TESTS = test_nvram_native_wire test_nvram_bank_checkpoint test_ofci_nvram_legacy test_ofci_nvram_strict test_machine_profile test_newworld_machine test_s4_cgrp_gate test_disk_mount_state test_mmio_bus test_mmio_aperture test_dev_scc8530 test_dev_via6522 test_a64_mmio_decode test_mmio_machfault test_virt_clock test_event_sched test_nk_supervisor_yield test_exc_core test_exc_chain test_exc_inject test_host_ext_input test_dev_cuda test_adb_stub test_dev_openpic test_dev_display test_ati_pm4_host_renderer test_ati_pm4_metal test_dev_ati_rage128_probe test_ati_scanout test_dev_ata test_dev_atapi test_dev_dbdma test_dev_ata_dbdma_bridge test_dev_atapi_dma test_dev_ata_disk_dma test_dev_usb_ohci test_usb_mass_storage test_usb_hid_gamepad test_dev_gmac test_dev_pci_config test_disk_partmap test_guest_address test_nk_dr_boundary_state test_guest_data_mmu test_guest_instruction_mmu test_guest_data_mmu_live test_guest_instruction_mmu_live test_guest_instruction_jit_live test_guest_dsi_live test_guest_isi_live test_paged_mmu test_guest_tlb test_guest_xlate_adapter test_openfirmware_ci test_trampoline_loader test_trampoline_ofci_shim test_trampoline_launch test_trampoline_ofci_wiring test_shm_arena_spike test_arena_alias test_emu_lowmem_alias test_vm_shadow_map_spike test_vm_data_realm test_vm_instruction_realm test_shm_arena_multientry test_nk_mmu_trace test_dolphin_bat_arena test_nk_checkpoint test_paged_mmu_live test_ns_interp_window test_ns_trace_buffer test_ns_bootstate test_motion_accum test_edge_release test_edge_release_over_adb test_overcap_policy test_usb_hid_mouse test_mouse_button_queue test_display_modes test_adb_modifier_keycodes test_adb_hle_key_ring test_host_page_prot test_nqd_geometry test_host_force_quit

TESTS += test_native_pointer_trace
TESTS += test_usb_pointer_convergence

TESTS += test_natmem_logical_alias test_ppc_memory_realm
TESTS += test_disk_prime_boundary test_disk_prime_transaction
TESTS += test_host_subpage_alias
TESTS += test_ns_time_mode
TESTS += test_ns_cpu_model
TESTS += test_ata_image_lock
TESTS += test_ns_term_route test_ns_sigpipe
TESTS += test_mmio_bus_release
TESTS += test_ns_term_dump_drain
TESTS += test_ns_architecture
TESTS += test_nw_vm_page_coord_recipe test_ns_instrument_guard test_ns_cost_verdict test_ns_tick_health test_ns_tick_live test_ns_ata_hb test_ns_arena_work test_ns_dwell_work test_ns_vector_hist test_ns_vm_cs_bracket test_ns_post_sweep_caller
TESTS += test_ns_selector12_normalize
TESTS += test_ns_fault_handoff test_ns_dsi_band test_ns_nk_memretry_q7
TESTS += test_mmio_span_scan test_mmio_span_hull test_gdm_span_once test_ns_exit_dumps
TESTS += test_htab_fault_exit_line
TESTS += test_ofci_claim_epoch_observer
TESTS += test_nk_integrity_observer
TESTS += test_namespace_admission test_namespace_admission_budget
TESTS += test_vec_unavailable_nk
TESTS += test_ns_chrp_transition_receipt test_ns_restart_xlate_receipt
TESTS += test_ns_chrp_relocated_entry_receipt
TESTS += test_ns_chrp_relocated_entry_normal_exit
TESTS += test_ns_chrp_transition_normal_exit
TESTS += test_bootstack_resource_contract
TESTS += test_bootstack_resource_runtime
TESTS += test_ns_chrp_execution_authority test_chrp_access_ledger
TESTS += test_edp_redirect
TESTS += test_kdp_inforec_alias
TESTS += test_irp_redirect
TESTS += test_cpu_boot_state
TESTS += test_ns_diag_guest_span
TESTS += test_ns_memretry_token
TESTS += test_ns_apr_ext_bound
TESTS += test_nk_window_guard
TESTS += test_ns_lowmem_zero_canonical
TESTS += test_ns_wp3_trap_latch
TESTS += test_nk_kdp_identity
TESTS += test_guest_vec_route
TESTS += test_ns_wp3_rfi_latch
TESTS += test_ns_altivec_fallback_census
TESTS += test_ns_wp4_program_exc
TESTS += test_wp4_context_return test_wp4_poll_return_lease test_wp4_arena_poll_budget
TESTS += test_ns_nested_stuck
TESTS += test_ns_m18_bomb_frame
# Timer-identity ownership witness: links production newworld_machine.cpp against its own
# EventScheduler substitute, so it is a sibling of test_newworld_machine (#3646 D9).
TESTS += test_newworld_timer_identities
TESTS += test_ns_rtc_epoch
TESTS += test_ns_rtc_clock
TESTS += test_ns_virt_tick
TESTS += test_ns_virt_events
TESTS += test_guest_clock
TESTS += test_ns_detlog
TESTS += test_ns_guest_cap
TESTS += test_nw_vm_provider_page_policy
TESTS += test_ns_lowmem_write_obs
TESTS += test_ns_fp_tbstore_watch
TESTS += test_ns_loader_read_observer
TESTS += test_xlate_multi_straddle

# The default adapter test plus these process-isolated receipt contracts are all
# portable; keep one list so `test` and `check-portable` cannot drift.
AUTH_ADAPTER_VARIANTS = test_guest_instruction_jit_live_auth_cache_off:NS_TEST_AUTH_CACHE_OFF=1 test_guest_instruction_jit_live_auth_cache_shape:NS_TEST_AUTH_CACHE_SHAPE=1 test_guest_instruction_jit_live_auth_bind_snapshot:NS_TEST_AUTH_REFUSAL=bind-snapshot test_guest_instruction_jit_live_auth_snapshot:NS_TEST_AUTH_REFUSAL=snapshot test_guest_instruction_jit_live_auth_registers:NS_TEST_AUTH_REFUSAL=registers test_guest_instruction_jit_live_auth_token_zero:NS_TEST_AUTH_TOKEN_ZERO=1 test_guest_instruction_jit_live_auth_lookahead:NS_TEST_AUTH_LOOKAHEAD=1 test_guest_instruction_jit_live_route_census_on:NS_TEST_IJIT_ROUTE_CENSUS=1 test_guest_instruction_jit_live_route_census_off:NS_TEST_IJIT_ROUTE_CENSUS=0 test_guest_instruction_jit_live_pte_legacy:NS_IJIT_PTE_FUSED_READ=0 test_guest_instruction_jit_live_fast_hit_cert_off:NS_IJIT_FAST_HIT_CERT=0 test_guest_instruction_jit_live_bracket_off:NS_IJIT_BRACKET_CERT=0
AUTH_ADAPTER_VARIANT_COUNT := $(words $(AUTH_ADAPTER_VARIANTS))

# Salvaged from unmerged agent branches (see docs/newworld-boot/SALVAGE-INDEX.md).
# All five build and pass standalone; registered so they cannot be lost again.
TESTS += test_obs_ring test_io_readahead test_vm_page_census
TESTS += test_mixedmode_return_route test_vm_lane_router_equivalence

# macOS-only tests — use mach_vm / __APPLE__ APIs or Metal. Excluded from the
# portable (Linux CI) subset below.
TESTS += test_fresh_placement_history
TESTS += test_ati_pm4_fog
TESTS_MACOS = test_nvram_native_wire test_nvram_bank_checkpoint test_fresh_placement_history test_mmio_machfault test_shm_arena_spike test_arena_alias \
 test_emu_lowmem_alias test_vm_shadow_map_spike test_shm_arena_multientry test_dolphin_bat_arena \
              test_ati_pm4_metal test_ati_pm4_fog
# These compile openfirmware_ci.cpp, which pulls the real ../Unix/sysdeps.h -> config.h
# (autoconf-generated by ./configure; absent in a fresh CI checkout). They build+run
# locally on a configured tree via `make test`, but not on a bare CI runner.
TESTS_NEEDS_CONFIG = test_ofci_nvram_legacy test_ofci_nvram_strict test_openfirmware_ci test_trampoline_ofci_shim test_trampoline_ofci_wiring \
                     test_dev_ati_rage128_probe
# Needs the proprietary MacOS.elf asset at runtime (fails loud when absent) — present on a
# staged dev tree, absent in CI.
TESTS_NEEDS_ASSET = test_trampoline_loader
# Portable subset — no mach/__APPLE__, no configured-tree (config.h), no asset deps.
TESTS += test_nvram_image test_nvram_store_unix test_core99_rom_algorithm test_nvram_micron_flash test_nvram_durable_flash test_core99_client_device test_core99_native_route
TESTS += test_nvram_firmware_format test_nvram_firmware_transaction test_nvram_launch_owner test_nvram_recovery_owner test_ofci_cpu_memory
TESTS += test_nvram_native_bridge
TESTS += test_etherhelper_read_packet
TESTS += test_checkload_xlate_staging
TESTS += test_mmio_access_pc
TESTS += test_pk_vec_state
TESTS += test_pk_device_tree test_pk_diagnostics
TESTS += test_host_battery test_dev_pmu
TESTS += test_vm_snapshot test_ram_cow_alias
TESTS += test_newworld_device_save_restore
TESTS += test_cpu_mmu_snapshot
TESTS += test_seamless_regions
TESTS += test_sdl3_gamma_lut
TESTS += test_dev_awacs
TESTS += test_cpu_pace test_classic_watch test_mmio_guest_page_boundary
TESTS_PORTABLE = $(filter-out $(TESTS_MACOS) $(TESTS_NEEDS_CONFIG) $(TESTS_NEEDS_ASSET),$(TESTS))

.PHONY: test-build
test-build:
	@$(MAKE) --no-print-directory $(MACHINE_SUBMAKE_JOBS) $(TESTS)

test: test-build check-rsrc-search check-rsrc-patch-bounds check-named-resource-match check-display-bridge-geometry check-sdl3-clut-bounds check-sdl3-pixmap-bounds check-serial-open-alloc check-serial-unix-open check-host-hardening check-string-fastpath check-machine-py-timeouts
	./test_wp4_poll_return_lease
	./test_nvram_native_wire
	./test_nvram_bank_checkpoint
	./test_ofci_nvram_legacy
	./test_fresh_placement_history
	$(MAKE) --no-print-directory test_ata_production_memory_join
	./test_ofci_cpu_memory
	./test_nvram_native_bridge
	./test_core99_native_route
	./test_core99_client_device
	./test_nvram_recovery_owner
	./test_nvram_launch_owner
	./test_nvram_firmware_format
	./test_nvram_firmware_transaction
	./test_core99_rom_algorithm
	./test_nvram_micron_flash
	./test_nvram_durable_flash
	./test_nvram_image
	./test_nvram_store_unix
	./test_ns_chrp_transition_receipt
	./test_ns_restart_xlate_receipt
	./test_ns_chrp_relocated_entry_receipt
	./test_ns_chrp_relocated_entry_normal_exit
	./test_ns_chrp_transition_normal_exit
	./test_vec_unavailable_nk
	./test_machine_profile
	./test_natmem_logical_alias
	./test_ppc_memory_realm
	./test_host_subpage_alias
	./test_newworld_machine
	./test_newworld_timer_identities
	./test_mmio_bus
	./test_mmio_bus_release
	./test_mmio_span_scan
	NS_MMIO_SPAN_FAST=1 ./test_mmio_span_scan
	./test_mmio_span_hull cluster
	./test_mmio_span_hull edge
	NS_MMIO_SPAN_FAST=1 ./test_mmio_span_hull cluster
	NS_MMIO_SPAN_FAST=1 ./test_mmio_span_hull edge
	./test_mmio_aperture
	./test_dev_scc8530
	./test_dev_via6522
	./test_a64_mmio_decode
	./test_mmio_machfault
	./test_mmio_guest_page_boundary
	./test_virt_clock
	./test_event_sched
	./test_nk_supervisor_yield
	./test_exc_core
	./test_s4_cgrp_gate
	./test_disk_mount_state
	./test_disk_prime_boundary
	./test_disk_prime_transaction
	./test_exc_chain
	./test_exc_inject
	./test_host_ext_input
	./test_dev_cuda
	./test_adb_stub
	./test_dev_openpic
	./test_dev_display
	./test_ati_pm4_host_renderer
	./test_ati_pm4_metal
	NS_M18_RAGE128PS_3D_RESOURCE_CACHE=0 ./test_ati_pm4_metal 2>&1 | \
	    grep -E 'cached_bytes=0 texture_cache_buffer=[1-9][0-9]*/0/0/[1-9][0-9]*/0/0/0 texture_direct_decode=[1-9][0-9]*/[1-9][0-9]*/[1-9][0-9]*/0 .*depth_direct_upload=[1-9][0-9]*/[1-9][0-9]*/0 .*mixed_texture_pool=[1-9][0-9]*/0/0/[1-9][0-9]*/0/0/0/0 .*mixed_texture_decode=[1-9][0-9]*/[1-9][0-9]*/[1-9][0-9]*/0'
	NS_M18_RAGE128PS_3D_TIMING=1 ./test_ati_pm4_metal 2>&1 | \
	    grep -E 'timing_phase_calls=[1-9][0-9]* .*timing_batch_calls=[1-9][0-9]* .*batch_compat=3/2/0/0/0/1/0/0/0'
	./test_ati_pm4_fog
	./test_display_modes
	./test_sdl3_gamma_lut
	./test_dev_ati_rage128_probe
	./test_ati_scanout
	./test_dev_ata
	./test_ns_loader_read_observer
	./test_dev_atapi
	./test_dev_dbdma
	./test_dev_awacs
	./test_dev_ata_dbdma_bridge
	./test_dev_atapi_dma
	./test_dev_ata_disk_dma
	./test_ata_image_lock
	NS_USB_HID_16BIT=1 ./test_dev_usb_ohci
	NS_USB_HID_16BIT=0 ./test_dev_usb_ohci
	./test_usb_mass_storage
	./test_dev_gmac
	./test_dev_pci_config
	./test_disk_partmap
	./test_guest_address
	./test_nk_dr_boundary_state
	./test_guest_data_mmu
	./test_guest_instruction_mmu
	./test_gdm_span_once
	./test_guest_data_mmu_live
	./test_guest_instruction_mmu_live
	./test_guest_instruction_jit_live
	./test_ns_m18_bomb_frame
	@for auth_case in $(AUTH_ADAPTER_VARIANTS); do auth_env=$${auth_case#*:}; env $$auth_env ./test_guest_instruction_jit_live || exit $$?; done
	./test_ns_chrp_execution_authority
	./test_chrp_access_ledger
	./test_guest_dsi_live
	./test_guest_isi_live
	./test_paged_mmu
	./test_guest_tlb
	./test_ofci_nvram_strict
	./test_guest_xlate_adapter
	./test_xlate_multi_straddle
	./test_openfirmware_ci
	./test_openfirmware_ci --escc-topology
	./test_openfirmware_ci --gmac
	./test_openfirmware_ci --disk-bootdev
	./test_openfirmware_ci --nvram-boot-device
	./test_openfirmware_ci --display-device
	./test_openfirmware_ci --display-device-pic-cells1
	./test_openfirmware_ci --ati-display-probe
	./test_openfirmware_ci --ati-agp-topology
	./test_openfirmware_ci --cpu-model
	./test_openfirmware_ci --powerbook
	./test_openfirmware_ci --bad-ihandles
	./test_openfirmware_ci --bounds
	./test_trampoline_loader
	./test_trampoline_ofci_shim
	./test_trampoline_launch
	./test_trampoline_ofci_wiring
	./test_shm_arena_spike
	./test_arena_alias
	./test_emu_lowmem_alias
	./test_shm_arena_multientry
	./test_nk_mmu_trace
	./test_dolphin_bat_arena
	./test_nk_checkpoint
	./test_paged_mmu_live
	./test_ns_interp_window
	./test_ns_trace_buffer
	./test_ns_bootstate
	./test_ns_exit_dumps
	./test_htab_fault_exit_line
	./test_motion_accum
	./test_edge_release
	./test_edge_release_over_adb
	./test_overcap_policy
	NS_USB_HID_16BIT=1 ./test_usb_hid_mouse
	NS_USB_HID_16BIT=0 ./test_usb_hid_mouse
	NS_USB_HID_16BIT=1 ./test_usb_hid_gamepad
	NS_USB_HID_16BIT=0 ./test_usb_hid_gamepad
	./test_mouse_button_queue
	NS_USB_HID_16BIT=1 ./test_usb_pointer_convergence
	NS_USB_HID_16BIT=0 ./test_usb_pointer_convergence
	./test_adb_modifier_keycodes
	./test_adb_hle_key_ring
	./test_host_page_prot
	./test_nqd_geometry
	./test_seamless_regions
	./test_ns_time_mode
	./test_ns_cpu_model
	./test_ns_architecture
	./test_nw_vm_page_coord_recipe
	./test_nw_vm_provider_page_policy
	./test_ns_instrument_guard
	./test_ns_cost_verdict
	./test_ns_tick_health
	./test_ns_tick_live
	./test_ns_ata_hb
	./test_ns_arena_work
	./test_ns_dwell_work
	./test_ns_vector_hist
	./test_host_force_quit
	./test_ns_term_route
	./test_ns_sigpipe
	./test_ns_term_dump_drain
	./test_namespace_admission
	./test_namespace_admission_budget
	./test_etherhelper_read_packet
	./test_checkload_xlate_staging
	./test_mmio_access_pc
	./test_irp_redirect
	./test_cpu_boot_state
	./test_wp4_arena_poll_budget
	./test_pk_vec_state
	./test_pk_device_tree
	./test_pk_diagnostics
	./test_nk_kdp_identity
	./test_guest_vec_route
	./test_host_battery
	./test_dev_pmu
	NS_USB_HID_16BIT=1 ./test_vm_snapshot
	NS_USB_HID_16BIT=0 ./test_vm_snapshot
	./test_ram_cow_alias
	NS_USB_HID_16BIT=1 ./test_newworld_device_save_restore
	NS_USB_HID_16BIT=0 ./test_newworld_device_save_restore
	./test_cpu_mmu_snapshot
	./test_cpu_pace
	./test_classic_watch

# CI gate (ubuntu-latest, no macOS APIs / GUI / assets): build + run the portable
# subset, failing on any non-zero exit. Keeps the machine unit suite from silently
# going red (issue #283). The full `test` target (incl. the macOS-only memory tests
# + the config.h-dependent openfirmware_ci / trampoline_ofci tests + the ofci variants)
# still runs locally on a configured dev Mac.
# ⚠ A BUILD FAILURE IS NOT A TEST RESULT.  On 2026-09-02 (#1151) two lanes
# cherry-picked a sibling commit, left `ns_m18_vm_lane_force_armed` undefined, and
# reported check-portable green -- the binaries had never linked, so make aborted
# before the run loop and the last line they read was a compiler message.  The gate
# now runs the build as an explicit, separately-reported phase, verifies every
# expected binary EXISTS and is NEWER than the newest source in this directory, and
# exits 2 (not 1) with a loud banner when the answer is "nothing was measured".
# A passing binary's log is discarded EXCEPT its `ADVISORY UNMEASURED:` lines
# (#2025: a wall-clock cost budget over bound on a loaded host, see
# test_ns_cost_verdict.h).  They are echoed indented under the PASS row so
# the part that was not measured stays visible; tools/gates.sh counts them into
# the gate detail.  The row still reads PASS because every assertion in that
# binary ran and held -- the advisory line is what qualifies it.
#   exit 0 = all tests ran and passed
#   exit 1 = tests ran, some failed
#   exit 2 = NOT A TEST RESULT (build/link failure, or stale binaries)
.PHONY: check check-portable check-portable-build
check: check-portable
check-portable-build:
	@if $(MAKE) --no-print-directory $(MACHINE_SUBMAKE_JOBS) $(TESTS_PORTABLE); then \
	  echo "check-portable: BUILD OK ($(words $(TESTS_PORTABLE)) binaries)"; \
	else \
	  echo "=========================================================="; \
	  echo "check-portable: BUILD/LINK FAILED -- NOT A TEST RESULT."; \
	  echo "check-portable: 0 of $(words $(TESTS_PORTABLE)) tests ran."; \
	  echo "check-portable: do NOT report this as green (see #1151)."; \
	  echo "=========================================================="; \
	  exit 2; \
	fi

# Preserve failed assertions in the caller/CI log (#1389): a bare FAIL name
# cannot distinguish a scheduling failure from a broken invariant after the run.
#
# Newest-source pick (#1989). This used to be `ls -t ... | head -1`. BSD/macOS
# ls stops sorting its operands by mtime when one operand does not exist, and
# this directory has no *.h, so the shell passed a literal "*.h" and ls returned
# an older ../include header first. The staleness check then compared the
# binaries against the wrong file and shipped stale binaries without a rebuild.
# PR #1988 hit this when it added two headers to the fixture.
# The loop below skips anything that is not a regular file, so an unmatched
# glob never reaches the comparison. It keeps a candidate only when that
# candidate is strictly newer (`-nt`). On an mtime tie the earlier file in
# iteration order wins: *.cpp, then *.h, then ../include/*.h, each in C-locale
# glob order. That makes the result the same on BSD and GNU. The pick is only
# a threshold for the same `-nt` test that follows, so any file at the maximum
# mtime gives the same verdict. It does not track dependencies: it says a
# binary is older than some source here, not which source that binary uses.
check-portable: check-portable-build check-rsrc-search check-rsrc-patch-bounds check-named-resource-match check-display-bridge-geometry check-sdl3-clut-bounds check-sdl3-pixmap-bounds check-serial-open-alloc check-serial-unix-open check-host-hardening check-string-fastpath check-machine-py-timeouts
	$(MAKE) --no-print-directory test_ata_production_memory_join
	@LC_ALL=C; export LC_ALL; newest=; \
	for src in *.cpp tests/*.cpp *.h tests/*.h ../include/*.h; do \
	  [ -f "$$src" ] || continue; \
	  if [ -z "$$newest" ] || [ "$$src" -nt "$$newest" ]; then newest=$$src; fi; \
	done; \
	missing=0; stale=0; \
	for t in $(TESTS_PORTABLE); do \
	  if [ ! -x ./$$t ]; then echo "  MISSING BINARY $$t"; missing=1; \
	  elif [ -n "$$newest" ] && [ "$$newest" -nt "./$$t" ]; then \
	    echo "  STALE BINARY $$t (older than $$newest)"; stale=1; fi; \
	done; \
	if [ $$stale -ne 0 ]; then \
	  echo "check-portable: stale binaries above (this Makefile does not track header"; \
	  echo "check-portable: deps -- a header-only edit otherwise ships a STALE binary)."; \
	  echo "check-portable: deleting them and rebuilding once, then re-checking."; \
	  for t in $(TESTS_PORTABLE); do \
	    if [ -n "$$newest" ] && [ "$$newest" -nt "./$$t" ]; then rm -f "./$$t"; fi; \
	  done; \
	  $(MAKE) --no-print-directory $(MACHINE_SUBMAKE_JOBS) $(TESTS_PORTABLE) >/dev/null || { \
	    echo "check-portable: REBUILD FAILED -- NOT A TEST RESULT."; exit 2; }; \
	  for t in $(TESTS_PORTABLE); do \
	    if [ ! -x ./$$t ] || { [ -n "$$newest" ] && [ "$$newest" -nt "./$$t" ]; }; then \
	      echo "  STILL STALE/MISSING $$t"; missing=1; fi; \
	  done; \
	fi; \
	if [ $$missing -ne 0 ]; then \
	  echo "=========================================================="; \
	  echo "check-portable: MISSING/STALE BINARIES -- NOT A TEST RESULT."; \
	  echo "check-portable: a stale binary passes for code you did not build."; \
	  echo "=========================================================="; \
	  exit 2; \
	fi; \
	test_log=$$(mktemp "$${TMPDIR:-/tmp}/ss-machine-test.XXXXXX") || exit 2; \
	trap 'rm -f "$$test_log"' EXIT HUP INT TERM; \
	run_portable() { \
	  case "$$1" in \
	    test_dev_usb_ohci|test_usb_hid_mouse|test_usb_hid_gamepad|test_usb_pointer_convergence|test_vm_snapshot|test_newworld_device_save_restore) \
	      NS_USB_HID_16BIT=1 ./$$1 && NS_USB_HID_16BIT=0 ./$$1 ;; \
	    *) ./$$1 ;; \
	  esac; \
	}; \
	fail=0; ran=0; \
	for t in $(TESTS_PORTABLE); do \
	  ran=`expr $$ran + 1`; \
	  if run_portable "$$t" >"$$test_log" 2>&1; then echo "  PASS $$t"; \
	    grep '^ADVISORY UNMEASURED:' "$$test_log" | sed 's/^/    /' || :; \
	  else echo "  FAIL $$t"; cat "$$test_log"; fail=1; fi; \
	done; \
	auth_ran=0; \
	for auth_case in $(AUTH_ADAPTER_VARIANTS); do \
	  auth_name=$${auth_case%%:*}; auth_env=$${auth_case#*:}; auth_ran=`expr $$auth_ran + 1`; ran=`expr $$ran + 1`; \
	  if env $$auth_env ./test_guest_instruction_jit_live >"$$test_log" 2>&1; then echo "  PASS $$auth_name"; \
	  else echo "  FAIL $$auth_name"; cat "$$test_log"; fail=1; fi; \
	done; \
	if [ $$auth_ran -ne $(AUTH_ADAPTER_VARIANT_COUNT) ]; then echo "check-portable: authority variant count mismatch"; exit 2; fi; \
	if [ $$fail -ne 0 ]; then echo "check-portable: FAILURES above ($$ran ran)"; exit 1; fi; \
	echo "check-portable: all $$ran/$(shell expr $(words $(TESTS_PORTABLE)) + $(AUTH_ADAPTER_VARIANT_COUNT)) portable tests built, ran and passed"

# Three structural guards for instruments (positive control / view-explicit read /
# range-completeness). Header-only, no .cpp to link.
test_ns_instrument_guard: tests/test_ns_instrument_guard.cpp ../include/ns_instrument_guard.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_ns_instrument_guard.cpp

test_ns_cost_verdict: tests/test_ns_cost_verdict.cpp tests/test_ns_cost_verdict.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_ns_cost_verdict.cpp

test_ns_tick_health: tests/test_ns_tick_health.cpp ../include/ns_tick_health.h ../include/ns_instrument_guard.h tests/test_ns_cost_verdict.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -O2 -o $@ tests/test_ns_tick_health.cpp

# #2604 Ticks-liveness heartbeat suffix. Header-only, no .cpp to link.
test_ns_tick_live: tests/test_ns_tick_live.cpp ../include/ns_tick_live.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_ns_tick_live.cpp

# #2604 ATA heartbeat suffix. Header-only, no .cpp to link.
test_ns_ata_hb: tests/test_ns_ata_hb.cpp ../include/ns_ata_hb.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_ns_ata_hb.cpp

# #1166 arena-lane guest-work counter. -O2 is REQUIRED, not cosmetic: the cost
# budget below (5 ns/tick) is a measurement of the code the emulator actually
# ships, and an -O0 build would fail it for reasons that have nothing to do with
# the instrument. Header-only, no .cpp to link.
test_ns_arena_work: tests/test_ns_arena_work.cpp ../include/ns_arena_work.h ../include/ns_instrument_guard.h tests/test_ns_cost_verdict.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -O2 -o $@ tests/test_ns_arena_work.cpp

# #1166 in-dwell guest-work counter. Header-only, no .cpp to link. -O2 so the
# tested code is the code the emulator ships.
test_ns_dwell_work: tests/test_ns_dwell_work.cpp ../include/ns_dwell_work.h ../include/ns_instrument_guard.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -O2 -o $@ tests/test_ns_dwell_work.cpp

test_ns_vm_cs_bracket: tests/test_ns_vm_cs_bracket.cpp ../include/ns_vm_cs_bracket.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -O2 -o $@ tests/test_ns_vm_cs_bracket.cpp

test_ns_post_sweep_caller: tests/test_ns_post_sweep_caller.cpp ../include/ns_post_sweep_caller.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -O2 -o $@ tests/test_ns_post_sweep_caller.cpp

test_ns_selector12_normalize: tests/test_ns_selector12_normalize.cpp ../include/ns_selector12_normalize.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -O2 -o $@ tests/test_ns_selector12_normalize.cpp

# #1166 per-vector interrupt histogram. Includes ns_dwell_work.h too, because it
# PINS the two lanes' window endpoints equal -- if they drift, the two service
# counts stop adjudicating each other and both become unfalsifiable.
test_ns_vector_hist: tests/test_ns_vector_hist.cpp ../include/ns_vector_hist.h ../include/ns_dwell_work.h ../include/ns_instrument_guard.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -O2 -o $@ tests/test_ns_vector_hist.cpp

# NS_SEED_MEM ROM-poke page dance: unprotect READ|WRITE (never |EXEC — arm64 W^X
# refuses it), write, verify, restore READ|EXEC. Header-only helper, no .cpp to link.
test_host_page_prot: tests/test_host_page_prot.cpp ../include/host_page_prot.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -DEMULATED_PPC=1 -o $@ tests/test_host_page_prot.cpp

test_mouse_button_queue: tests/test_mouse_button_queue.cpp ../include/adb_button_queue.h ../include/mouse_button_queue.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_mouse_button_queue.cpp

test_usb_pointer_convergence: tests/test_usb_pointer_convergence.cpp ../include/usb_pointer_convergence.h ../include/usb_hid_mouse.h ../include/mouse_button_queue.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -Wall -Wextra -Werror -o $@ tests/test_usb_pointer_convergence.cpp

# Pure row planner used by gfxaccel.cpp: signed relative coordinates, address
# bounds, positive/negative traversal, and same-surface overlap. #890.
test_nqd_geometry: tests/test_nqd_geometry.cpp ../include/nqd_geometry.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_nqd_geometry.cpp

test_seamless_regions: tests/test_seamless_regions.cpp ../seamless_regions.cpp ../include/seamless_regions.h
	$(call link_with_deps,-DSEAMLESS_NO_GUEST -Wall -Wextra -Werror,tests/test_seamless_regions.cpp ../seamless_regions.cpp)

test_ns_time_mode: tests/test_ns_time_mode.cpp ../include/ns_time_mode.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_ns_time_mode.cpp

# #3599: pure env-only diagnostic NS_CPU_MODEL (G3/G4) policy and helpers.
test_ns_cpu_model: tests/test_ns_cpu_model.cpp ../include/ns_cpu_model.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -Wextra -Werror -o $@ tests/test_ns_cpu_model.cpp

# #2871: the pure NS_ARCHITECTURE / `architecture` choice.
test_ns_architecture: tests/test_ns_architecture.cpp ../include/ns_architecture.h ../include/ns_guest_vm.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_ns_architecture.cpp

# #1151: the family-pinned NanoKernel VM page-coordination window table. Pure
# header, no emulator link -- proves the v02.24/v02.27 rows are distinct, exact,
# and non-interchangeable, and that one wrong word refuses on either family.
test_nw_vm_page_coord_recipe: tests/test_nw_vm_page_coord_recipe.cpp ../include/nw_vm_page_coord_recipe.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_nw_vm_page_coord_recipe.cpp

# #1947 F2: provider-page seam skip at RAMBase 0 and the install-return contract
# the VM-shadow publish depends on (header-only, nw_vm_provider_page_policy.h).
test_nw_vm_provider_page_policy: tests/test_nw_vm_provider_page_policy.cpp ../include/nw_vm_provider_page_policy.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_nw_vm_provider_page_policy.cpp

test_host_force_quit: tests/test_host_force_quit.cpp ../include/host_force_quit.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -pthread -o $@ tests/test_host_force_quit.cpp

# #2958: SIGTERM route switch parse + exit-status contract (forks children; no emulator).
test_ns_term_route: tests/test_ns_term_route.cpp ../include/ns_term_route.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -pthread -o $@ tests/test_ns_term_route.cpp

# A lost log reader must not kill the engine; exec'd children keep the default SIGPIPE.
test_ns_sigpipe: tests/test_ns_sigpipe.cpp ../include/ns_sigpipe.h ../Unix/main_unix.cpp
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -pthread -o $@ tests/test_ns_sigpipe.cpp

# #2974: NS_TERM_DUMP bounded CPU-quiesce protocol (header-only, portable C++11).
test_ns_term_dump_drain: tests/test_ns_term_dump_drain.cpp ../include/ns_term_dump_drain.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -pthread -o $@ tests/test_ns_term_dump_drain.cpp

# Standalone recipes lack generated header dependencies and may link the profile
# through shared source variables as well as direct prerequisites. Match the
# portable tier's existing global-header freshness contract with one common edge,
# so a layout-only edit cannot leave a linked reserve calculation stale.
$(sort $(TESTS) $(TESTS_PORTABLE)): ../include/newworld_nk_layout.h ../include/newworld_ram_capacity.h

test_machine_profile: tests/test_machine_profile.cpp machine_profile.cpp ../include/machine_profile.h ../include/ns_sysinfo_prefix.h
	$(call link_with_deps,,tests/test_machine_profile.cpp machine_profile.cpp)

test_natmem_logical_alias: tests/test_natmem_logical_alias.cpp machine_profile.cpp ../include/machine_profile.h
	$(call link_with_deps,,tests/test_natmem_logical_alias.cpp machine_profile.cpp)

test_ppc_memory_realm: tests/test_ppc_memory_realm.cpp ../include/ppc_memory_realm.h ../include/vm_packed_ambiguity.h ../include/ppc_legacy_jit_data_policy.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_ppc_memory_realm.cpp

# #2041: portable planner/predicate checks; the Mach kernel pin and guarded-remap
# receipts compile in only on __APPLE__ (the Linux build prints UNMEASURED for them).
test_host_subpage_alias: tests/test_host_subpage_alias.cpp ../include/host_subpage_alias.h ../include/vm_irp_aperture.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_host_subpage_alias.cpp

# ata_image_open.cpp asks the I/O Registry whether macOS has a busy image attached.
ifeq ($(shell uname -s),Darwin)
DISK_HOLDER_LIBS = -framework IOKit -framework CoreFoundation
endif
test_newworld_machine: tests/test_newworld_machine.cpp newworld_machine.cpp \
                       dev_scc8530.cpp dev_via6522.cpp dev_cuda.cpp dev_pmu.cpp dev_keylargo_gpio.cpp host_battery.cpp adb_stub.cpp \
                       dev_openpic.cpp dev_ata.cpp dev_atapi.cpp dev_dbdma.cpp dev_awacs.cpp \
	                   dev_usb_ohci.cpp \
	                   usb_mass_storage.cpp \
	                   dev_display.cpp \
                       dev_gmac.cpp dev_pci_config.cpp dev_ati_rage128_probe.cpp \
                       event_sched.cpp mmio_bus.cpp \
                       ../Unix/ata_image_open.cpp ../include/ata_image_open.h \
                       ../include/newworld_machine.h ../include/native_pointer_trace.h
	$(call link_with_deps,,tests/test_newworld_machine.cpp newworld_machine.cpp dev_scc8530.cpp dev_via6522.cpp dev_cuda.cpp dev_pmu.cpp dev_keylargo_gpio.cpp host_battery.cpp adb_stub.cpp dev_openpic.cpp dev_ata.cpp dev_atapi.cpp dev_dbdma.cpp dev_awacs.cpp dev_usb_ohci.cpp usb_mass_storage.cpp dev_display.cpp dev_gmac.cpp dev_pci_config.cpp dev_ati_rage128_probe.cpp event_sched.cpp mmio_bus.cpp machine_profile.cpp ../Unix/ata_image_open.cpp,$(DISK_HOLDER_LIBS))

test_newworld_device_save_restore: tests/test_newworld_device_save_restore.cpp newworld_machine.cpp \
                       virt_clock.cpp guest_clock.cpp event_sched.cpp adb_stub.cpp \
                       dev_scc8530.cpp dev_via6522.cpp dev_cuda.cpp dev_pmu.cpp dev_keylargo_gpio.cpp host_battery.cpp \
                       dev_openpic.cpp dev_ata.cpp dev_atapi.cpp dev_dbdma.cpp dev_awacs.cpp \
                       dev_usb_ohci.cpp usb_mass_storage.cpp dev_display.cpp \
                       dev_gmac.cpp dev_pci_config.cpp dev_ati_rage128_probe.cpp \
                       mmio_bus.cpp machine_profile.cpp \
                       ../include/device_state_codec.h ../include/newworld_machine.h
	$(call link_with_deps,-pthread,tests/test_newworld_device_save_restore.cpp newworld_machine.cpp virt_clock.cpp guest_clock.cpp event_sched.cpp adb_stub.cpp dev_scc8530.cpp dev_via6522.cpp dev_cuda.cpp dev_pmu.cpp dev_keylargo_gpio.cpp host_battery.cpp dev_openpic.cpp dev_ata.cpp dev_atapi.cpp dev_dbdma.cpp dev_awacs.cpp dev_usb_ohci.cpp usb_mass_storage.cpp dev_display.cpp dev_gmac.cpp dev_pci_config.cpp dev_ati_rage128_probe.cpp mmio_bus.cpp machine_profile.cpp)

# Same device set as test_newworld_machine, deliberately WITHOUT event_sched.cpp: the test
# defines the EventScheduler members itself to record which timer IDs the production
# machine schedules and cancels. Linking event_sched.cpp too would be a duplicate symbol.
test_newworld_timer_identities: tests/test_newworld_timer_identities.cpp newworld_machine.cpp \
                       dev_scc8530.cpp dev_via6522.cpp dev_cuda.cpp dev_pmu.cpp dev_keylargo_gpio.cpp host_battery.cpp adb_stub.cpp \
                       dev_openpic.cpp dev_ata.cpp dev_atapi.cpp dev_dbdma.cpp dev_awacs.cpp \
                       dev_usb_ohci.cpp usb_mass_storage.cpp dev_display.cpp \
                       dev_gmac.cpp dev_pci_config.cpp dev_ati_rage128_probe.cpp \
                       mmio_bus.cpp ../include/newworld_machine.h ../include/event_sched.h
	$(call link_with_deps,,tests/test_newworld_timer_identities.cpp newworld_machine.cpp dev_scc8530.cpp dev_via6522.cpp dev_cuda.cpp dev_pmu.cpp dev_keylargo_gpio.cpp host_battery.cpp adb_stub.cpp dev_openpic.cpp dev_ata.cpp dev_atapi.cpp dev_dbdma.cpp dev_awacs.cpp dev_usb_ohci.cpp usb_mass_storage.cpp dev_display.cpp dev_gmac.cpp dev_pci_config.cpp dev_ati_rage128_probe.cpp mmio_bus.cpp machine_profile.cpp)

test_mmio_bus: tests/test_mmio_bus.cpp mmio_bus.cpp machine_profile.cpp ../include/mmio_bus.h ../include/machine_profile.h
	$(call link_with_deps,,tests/test_mmio_bus.cpp mmio_bus.cpp machine_profile.cpp)

# The same suite as shipped (-DNS_ENABLE_DIAGNOSTICS=0): the lock-rank checker is compiled
# out, so inverted nests must complete silently, which only this build can show.
test_mmio_bus_release: tests/test_mmio_bus.cpp mmio_bus.cpp machine_profile.cpp ../include/mmio_bus.h ../include/machine_profile.h ../include/ns_diagnostics_gate.h
	$(call link_with_deps,-DNS_ENABLE_DIAGNOSTICS=0,tests/test_mmio_bus.cpp mmio_bus.cpp machine_profile.cpp)

test_mmio_access_pc: tests/test_mmio_access_pc.cpp mmio_bus.cpp machine_profile.cpp ../include/mmio_access_pc.h ../include/mmio_bus.h ../include/machine_profile.h
	$(call link_with_deps,,tests/test_mmio_access_pc.cpp mmio_bus.cpp machine_profile.cpp)

test_mmio_span_scan: tests/test_mmio_span_scan.cpp mmio_bus.cpp machine_profile.cpp ../include/mmio_bus.h ../include/machine_profile.h
	$(call link_with_deps,,tests/test_mmio_span_scan.cpp mmio_bus.cpp machine_profile.cpp)

test_mmio_span_hull: tests/test_mmio_span_hull.cpp mmio_bus.cpp machine_profile.cpp ../include/mmio_bus.h ../include/machine_profile.h
	$(call link_with_deps,,tests/test_mmio_span_hull.cpp mmio_bus.cpp machine_profile.cpp)

# T-F6: aperture must not extend the trap hull (fails before Task B, passes after)
test_mmio_aperture: tests/test_mmio_aperture.cpp mmio_bus.cpp ../include/mmio_bus.h
	$(call link_with_deps,,tests/test_mmio_aperture.cpp mmio_bus.cpp machine_profile.cpp)

test_dev_scc8530: tests/test_dev_scc8530.cpp dev_scc8530.cpp mmio_bus.cpp ../include/dev_scc8530.h ../include/mmio_bus.h
	$(call link_with_deps,,tests/test_dev_scc8530.cpp dev_scc8530.cpp)

test_dev_via6522: ../include/adb_hle_callback_bytes.hpp tests/test_dev_via6522.cpp dev_via6522.cpp dev_cuda.cpp dev_pmu.cpp host_battery.cpp event_sched.cpp mmio_bus.cpp \
                  ../include/dev_via6522.h ../include/dev_cuda.h ../include/dev_pmu.h ../include/event_sched.h ../include/mmio_bus.h
	$(call link_with_deps,,tests/test_dev_via6522.cpp dev_via6522.cpp dev_cuda.cpp dev_pmu.cpp host_battery.cpp event_sched.cpp mmio_bus.cpp machine_profile.cpp)

test_a64_mmio_decode: tests/test_a64_mmio_decode.cpp a64_mmio_decode.cpp ../include/a64_mmio_decode.h
	$(call link_with_deps,,tests/test_a64_mmio_decode.cpp a64_mmio_decode.cpp)

test_mmio_machfault: tests/test_mmio_machfault.cpp mmio_machfault.cpp mmio_bus.cpp a64_mmio_decode.cpp \
    ../include/mmio_bus.h ../include/a64_mmio_decode.h
	$(call link_with_deps,,tests/test_mmio_machfault.cpp mmio_machfault.cpp mmio_bus.cpp a64_mmio_decode.cpp machine_profile.cpp)

test_mmio_guest_page_boundary: tests/test_mmio_guest_page_boundary.cpp mmio_machfault.cpp mmio_bus.cpp a64_mmio_decode.cpp \
    ../include/mmio_bus.h ../include/a64_mmio_decode.h
	$(call link_with_deps,-pthread,tests/test_mmio_guest_page_boundary.cpp mmio_machfault.cpp mmio_bus.cpp a64_mmio_decode.cpp machine_profile.cpp)

test_virt_clock: tests/test_virt_clock.cpp virt_clock.cpp ../include/virt_clock.h ../include/ns_virt_tick.h
	$(call link_with_deps,,tests/test_virt_clock.cpp virt_clock.cpp)

test_event_sched: tests/test_event_sched.cpp event_sched.cpp virt_clock.cpp \
    ../include/event_sched.h ../include/virt_clock.h ../include/timer_scale.h
	$(call link_with_deps,,tests/test_event_sched.cpp event_sched.cpp virt_clock.cpp)

# NS_M18 S3 T3: gated-ON static assertion for the synthetic-supervisor scheduler
# YIELD (VirtClockSuppressHostDEC + EventSchedulerYield). Pure modules only — no
# ppc-cpu.o, proving the yield mechanism the gated glue path flips is correct and
# default-OFF byte-identical.
test_nk_supervisor_yield: tests/test_nk_supervisor_yield.cpp virt_clock.cpp event_sched.cpp \
                          ../include/virt_clock.h ../include/event_sched.h
	$(call link_with_deps,,tests/test_nk_supervisor_yield.cpp virt_clock.cpp event_sched.cpp)

test_ns_chrp_transition_receipt: tests/test_ns_chrp_transition_receipt.cpp ../include/ns_chrp_transition_receipt.h
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -Wextra -Werror -o $@ tests/test_ns_chrp_transition_receipt.cpp

test_ns_restart_xlate_receipt: tests/test_ns_restart_xlate_receipt.cpp ../include/ns_restart_xlate_receipt.h
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -Wextra -Werror -o $@ tests/test_ns_restart_xlate_receipt.cpp

test_ns_chrp_relocated_entry_receipt: tests/test_ns_chrp_relocated_entry_receipt.cpp ../include/ns_chrp_relocated_entry_receipt.h
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -Wextra -Werror -o $@ tests/test_ns_chrp_relocated_entry_receipt.cpp

test_ns_chrp_relocated_entry_normal_exit: tests/test_ns_chrp_relocated_entry_normal_exit.cpp ../include/ns_chrp_relocated_entry_receipt.h
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -Wextra -Werror -o $@ tests/test_ns_chrp_relocated_entry_normal_exit.cpp

# Forks a normal process exit and captures its real atexit packet.  This tests
# the shared production formatter/callback path rather than source text.
test_ns_chrp_transition_normal_exit: tests/test_ns_chrp_transition_normal_exit.cpp ../include/ns_chrp_transition_receipt.h
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -Wextra -Werror -o $@ tests/test_ns_chrp_transition_normal_exit.cpp

test_exc_core: tests/test_exc_core.cpp exc_core.cpp ../include/exc_core.h ../include/ppc_encode.h
	$(call link_with_deps,,tests/test_exc_core.cpp exc_core.cpp)

# #1286 prototype (NS_VEC_GATE): opcode set, env policy, and F20 plan.
test_vec_unavailable_nk: tests/test_vec_unavailable_nk.cpp exc_core.cpp ../include/vec_unavailable_nk.h ../include/exc_core.h ../include/nk_phys_read.h
	$(call link_with_deps,-Wextra -Werror,tests/test_vec_unavailable_nk.cpp exc_core.cpp)

# Operation NewSheep S4 (Track A TESTER): the three serial gates the NK->68k
# level-1 delivery must clear (CGRP count / CGRP handler-table / 68k SR IPL mask),
# each transcribed from a MEASURED disasm. Pure module + ExcEnter, no kpx_cpu link.
test_s4_cgrp_gate: tests/test_s4_cgrp_gate.cpp exc_core.cpp ../include/exc_core.h
	$(call link_with_deps,,tests/test_s4_cgrp_gate.cpp exc_core.cpp)

test_disk_mount_state: tests/test_disk_mount_state.cpp ../include/disk_mount_state.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_disk_mount_state.cpp

# Compile the full .Disk implementation against the bounded fixture. Unused
# frontend/boot functions are discarded, so this needs neither a ROM nor a linked
# emulator. This is characterization of known gaps, NOT VM-on acceptance (#2379).
ifeq ($(shell uname -s),Darwin)
DISK_BOUNDARY_LDFLAGS = -Wl,-dead_strip
else
DISK_BOUNDARY_LDFLAGS = -Wl,--gc-sections
endif
test_disk_prime_boundary: tests/test_disk_prime_boundary.cpp ../disk.cpp \
                         ../include/hle_prime_buffer.h ../include/hle_guest_span.h \
                         ../include/vm_guest_buffer.h ../include/main.h ../include/thunks.h \
                         ../include/disk.h ../include/macos_util.h \
                         ../include/disk_mount_state.h \
                         ../include/extfs_unit62_state.h ../include/machine_profile.h \
                         ../include/sys.h ../include/prefs.h \
                         ../include/debug.h ../include/cpu_emulation.h \
                         ../Unix/sysdeps.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -I../Unix -ffunction-sections -fdata-sections \
	  $(DISK_BOUNDARY_LDFLAGS) \
	  -o $@ tests/test_disk_prime_boundary.cpp

# Sub-pixel accumulator for SDL3 float relative motion (header-only, SDL-free).
test_motion_accum: tests/test_motion_accum.cpp ../include/motion_accumulator.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_motion_accum.cpp

test_display_modes: tests/test_display_modes.cpp display_modes.cpp ../include/display_modes.h
	$(call link_with_deps,,tests/test_display_modes.cpp display_modes.cpp)

test_sdl3_gamma_lut: tests/test_sdl3_gamma_lut.cpp ../include/sdl3_gamma_lut.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -Wall -Wextra -Werror -o $@ tests/test_sdl3_gamma_lut.cpp

test_edge_release: tests/test_edge_release.cpp ../include/edge_release.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_edge_release.cpp

test_edge_release_over_adb: tests/test_edge_release_over_adb.cpp ../include/edge_release.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_edge_release_over_adb.cpp

# ADB over-cap motion policy: drop vs bounded carry (header-only, SDL-free). #416.
test_overcap_policy: tests/test_overcap_policy.cpp ../include/overcap_policy.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_overcap_policy.cpp

# USB HID mouse device: descriptors + report encoding, driven as a driver would drive
# it. #416 Route 3 proof of concept (header-only, no USB stack, no guest).
test_usb_hid_mouse: tests/test_usb_hid_mouse.cpp ../include/usb_hid_mouse.h ../include/mouse_button_queue.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_usb_hid_mouse.cpp

# USB HID gamepad device + OHCI port 2 transport/hotplug/precedence/snapshot checks.
test_usb_hid_gamepad: tests/test_usb_hid_gamepad.cpp dev_usb_ohci.cpp usb_mass_storage.cpp ../include/dev_usb_ohci.h ../include/usb_mass_storage.h ../include/device_state_codec.h ../include/usb_hid_gamepad.h ../include/usb_hid_mouse.h ../include/mouse_button_queue.h ../include/native_pointer_trace.h
	$(call link_with_deps,,tests/test_usb_hid_gamepad.cpp dev_usb_ohci.cpp usb_mass_storage.cpp)

# Device-side USB Mass Storage Bulk-Only/SCSI contract. OHCI owns DMA and list
# traversal separately; this gate proves media semantics without a guest or file.
test_usb_mass_storage: tests/test_usb_mass_storage.cpp usb_mass_storage.cpp ../include/usb_mass_storage.h
	$(call link_with_deps,,tests/test_usb_mass_storage.cpp usb_mass_storage.cpp)

# Apple Extended Keyboard II left/right modifier distinctness on the ADB bus, and
# the ADB-vs-Carbon keycode collision guard (header-only, SDL-free). #570 Gap B.
test_adb_modifier_keycodes: tests/test_adb_modifier_keycodes.cpp ../include/adb_keycodes.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_adb_modifier_keycodes.cpp

# #2502 legacy HLE ADB key ring: refusal on full (the old ring lost all 16 on a lap),
# lost key-up accounting, conservation and a locked two-thread run (header-only).
test_adb_hle_key_ring: tests/test_adb_hle_key_ring.cpp ../include/adb_hle_key_ring.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -pthread -o $@ tests/test_adb_hle_key_ring.cpp

# NS_M18 S3 T2: the host->NK EXT-injection shim (LOAD-BEARING). PLANTED-TABLE
# micro-test (G(T2) observable C1) — pure module + ExcEnter, no kpx_cpu link.
# Also hosts the WP3 Stage 4 offline fixture (#3269): OpenPIC + HostExtInputLatch
# composed with ExcDeliveryDecision / ExcEdgeReRaise / ExcInjectExternal.
test_exc_inject: tests/test_exc_inject.cpp exc_inject.cpp exc_core.cpp dev_openpic.cpp host_ext_input.cpp virt_clock.cpp ../include/exc_inject.h ../include/exc_core.h ../include/nk_phys_read.h ../include/dev_openpic.h ../include/host_ext_input.hpp ../include/virt_clock.h
	$(call link_with_deps,,tests/test_exc_inject.cpp exc_inject.cpp exc_core.cpp dev_openpic.cpp host_ext_input.cpp virt_clock.cpp)

test_host_ext_input: tests/test_host_ext_input.cpp host_ext_input.cpp ../include/host_ext_input.hpp ../include/native_pointer_trace.h
	$(call link_with_deps,-pthread,tests/test_host_ext_input.cpp host_ext_input.cpp)

# M3b Wave 2 W2-0: the delivery-decision chain (ExcDeliveryDecision/ExcEdgeReRaise)
# composed with the real VirtClock latch (U1-U13, EE-CHAIN-RECON.md §C.1 + rev 2).
test_exc_chain: tests/test_exc_chain.cpp exc_core.cpp virt_clock.cpp ../include/exc_core.h ../include/virt_clock.h
	$(call link_with_deps,,tests/test_exc_chain.cpp exc_core.cpp virt_clock.cpp)

# M3b Wave 1 (Tasks 1+2). test_dev_cuda mocks the ADB handler (injected callback)
# so it does NOT link adb_stub.cpp — the two modules build/test independently.
# (No event_sched link either: dev_cuda is lazy-only, plan rev 2 M4.)
test_dev_cuda: tests/test_dev_cuda.cpp dev_cuda.cpp ../include/dev_cuda.h
	$(call link_with_deps,,tests/test_dev_cuda.cpp dev_cuda.cpp)

test_host_battery: tests/test_host_battery.cpp host_battery.cpp ../include/host_battery.h
	$(call link_with_deps,,tests/test_host_battery.cpp host_battery.cpp)

test_dev_pmu: tests/test_dev_pmu.cpp dev_pmu.cpp dev_keylargo_gpio.cpp host_battery.cpp ../include/dev_pmu.h ../include/dev_keylargo_gpio.h ../include/host_battery.h
	$(call link_with_deps,,tests/test_dev_pmu.cpp dev_pmu.cpp dev_keylargo_gpio.cpp host_battery.cpp)

test_adb_stub: tests/test_adb_stub.cpp adb_stub.cpp ../include/adb_stub.h
	$(call link_with_deps,,tests/test_adb_stub.cpp adb_stub.cpp)

# M3b Wave 2 (stop-rule disposition: model + unit tests, EXC_EXTERNAL wiring deferred)
test_dev_openpic: tests/test_dev_openpic.cpp dev_openpic.cpp ../include/dev_openpic.h
	$(call link_with_deps,,tests/test_dev_openpic.cpp dev_openpic.cpp)

test_dev_display: tests/test_dev_display.cpp dev_display.cpp dev_openpic.cpp \
                  ../include/dev_display.h ../include/dev_openpic.h
	$(call link_with_deps,,tests/test_dev_display.cpp dev_display.cpp dev_openpic.cpp)

test_ati_pm4_host_renderer: tests/test_ati_pm4_host_renderer.cpp \
                            ati_pm4_host_renderer.cpp \
                            ../dummy/ati_pm4_host_platform_dummy.cpp \
                            ../include/ati_pm4_host_renderer.h
	$(call link_with_deps,,tests/test_ati_pm4_host_renderer.cpp ati_pm4_host_renderer.cpp ../dummy/ati_pm4_host_platform_dummy.cpp)

test_ati_pm4_metal: tests/test_ati_pm4_metal.mm ati_pm4_host_renderer.cpp \
                    ../MacOSX/ati_pm4_metal.mm \
	            ../MacOSX/ati_pm4_host_platform_macos.mm \
	            ../MacOSX/ati_pm4_opengl.mm \
                    ../include/ati_pm4_host_renderer.h \
                    ../include/dev_ati_rage128_probe.h
	$(call link_with_deps,,tests/test_ati_pm4_metal.mm ati_pm4_host_renderer.cpp ../MacOSX/ati_pm4_host_platform_macos.mm ../MacOSX/ati_pm4_metal.mm ../MacOSX/ati_pm4_opengl.mm,-framework Foundation -framework Metal -framework OpenGL)

test_ati_pm4_fog: tests/test_ati_pm4_fog.mm ati_pm4_host_renderer.cpp \
                  ../MacOSX/ati_pm4_metal.mm \
                  ../MacOSX/ati_pm4_host_platform_macos.mm \
                  ../MacOSX/ati_pm4_opengl.mm \
                  ../include/ati_pm4_host_renderer.h \
                  ../include/dev_ati_rage128_probe.h
	$(call link_with_deps,,tests/test_ati_pm4_fog.mm ati_pm4_host_renderer.cpp ../MacOSX/ati_pm4_host_platform_macos.mm ../MacOSX/ati_pm4_metal.mm ../MacOSX/ati_pm4_opengl.mm,-framework Foundation -framework Metal -framework OpenGL)

test_dev_ati_rage128_probe: tests/test_dev_ati_rage128_probe.cpp \
                            dev_ati_rage128_probe.cpp \
                            ati_pm4_host_renderer.cpp \
                            ../dummy/ati_pm4_host_platform_dummy.cpp \
                            ../include/dev_ati_rage128_probe.h \
                            ../include/ati_pm4_host_renderer.h \
                            ../include/ati_r128_2d.h
	$(call link_with_deps,,tests/test_dev_ati_rage128_probe.cpp dev_ati_rage128_probe.cpp ati_pm4_host_renderer.cpp ../dummy/ati_pm4_host_platform_dummy.cpp)

# Host-only presentation adapter for the measured 800x600x16 native ATI mode.
test_ati_scanout: tests/test_ati_scanout.cpp ../include/ati_scanout.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_ati_scanout.cpp

# Disk-mount milestone Plate 2 (T0-1): native polled-PIO IDE/ATA transport.
# Standalone (no kpx_cpu / no mmio_bus link — the model is a pure MMIODevice-shaped
# module; an in-memory backend stands in for the HFS image). Proves the transport
# without a boot. NOT wired into the boot-device decision (that is T0-2).
test_dev_ata: tests/test_dev_ata.cpp dev_ata.cpp dev_atapi.cpp machine_profile.cpp ../include/dev_ata.h ../include/dev_atapi.h
	$(call link_with_deps,,tests/test_dev_ata.cpp dev_ata.cpp dev_atapi.cpp machine_profile.cpp)

# One writer per ATA image: second writer refused; readers, lock-less volumes and helpers kept working.
test_ata_image_lock: tests/test_ata_image_lock.cpp dev_ata.cpp dev_atapi.cpp machine_profile.cpp ../include/dev_ata.h
	$(call link_with_deps,,tests/test_ata_image_lock.cpp dev_ata.cpp dev_atapi.cpp machine_profile.cpp)

test_dev_atapi: tests/test_dev_atapi.cpp dev_atapi.cpp machine_profile.cpp ../include/dev_atapi.h
	$(call link_with_deps,,tests/test_dev_atapi.cpp dev_atapi.cpp machine_profile.cpp)

test_dev_dbdma: tests/test_dev_dbdma.cpp dev_dbdma.cpp ../include/dev_dbdma.h
	$(call link_with_deps,,tests/test_dev_dbdma.cpp dev_dbdma.cpp)

test_dev_awacs: tests/test_dev_awacs.cpp dev_awacs.cpp dev_dbdma.cpp ../include/dev_awacs.h ../include/dev_dbdma.h ../include/audio_awacs_dispatch.h
	$(call link_with_deps,,tests/test_dev_awacs.cpp dev_awacs.cpp dev_dbdma.cpp)

# #449 exploration: proves the ata_dbdma_transfer/ata_dbdma_memory bridge shape
# (main_unix.cpp's real bridge is not unit-testable in isolation — see the file
# header). NOT a captured real-guest DBDMA descriptor contract.
# #2524: packet DMA through the shared taskfile + ATA DBDMA channel (NS_M18_ATAPI_DMA).
test_dev_atapi_dma: tests/test_dev_atapi_dma.cpp dev_ata.cpp dev_atapi.cpp dev_dbdma.cpp machine_profile.cpp ../include/dev_ata.h ../include/dev_atapi.h ../include/dev_dbdma.h
	$(call link_with_deps,,tests/test_dev_atapi_dma.cpp dev_ata.cpp dev_atapi.cpp dev_dbdma.cpp machine_profile.cpp)

test_dev_ata_disk_dma: tests/test_dev_ata_disk_dma.cpp dev_ata.cpp dev_atapi.cpp dev_dbdma.cpp machine_profile.cpp ../include/dev_ata.h ../include/dev_atapi.h ../include/dev_dbdma.h
	$(call link_with_deps,,tests/test_dev_ata_disk_dma.cpp dev_ata.cpp dev_atapi.cpp dev_dbdma.cpp machine_profile.cpp)

test_dev_ata_dbdma_bridge: tests/test_dev_ata_dbdma_bridge.cpp dev_ata.cpp dev_atapi.cpp dev_dbdma.cpp machine_profile.cpp ../include/dev_ata.h ../include/dev_atapi.h ../include/dev_dbdma.h
	$(call link_with_deps,,tests/test_dev_ata_dbdma_bridge.cpp dev_ata.cpp dev_atapi.cpp dev_dbdma.cpp machine_profile.cpp)

# #2670 B1: GMAC (Sun GEM) register/PHY/ring model, host-free.
test_dev_gmac: tests/test_dev_gmac.cpp dev_gmac.cpp ../include/dev_gmac.h
	$(call link_with_deps,,tests/test_dev_gmac.cpp dev_gmac.cpp)

test_dev_usb_ohci: tests/test_dev_usb_ohci.cpp dev_usb_ohci.cpp usb_mass_storage.cpp ../include/dev_usb_ohci.h ../include/usb_mass_storage.h ../include/usb_hid_mouse.h ../include/mouse_button_queue.h ../include/native_pointer_trace.h
	$(call link_with_deps,,tests/test_dev_usb_ohci.cpp dev_usb_ohci.cpp usb_mass_storage.cpp)

test_dev_pci_config: tests/test_dev_pci_config.cpp dev_pci_config.cpp ../include/dev_pci_config.h
	$(call link_with_deps,,tests/test_dev_pci_config.cpp dev_pci_config.cpp)

# APM/DDR partition-map reader (epic #194): pure data-interpretation layer above
# the block transport. Offline unit test only -- NOT linked into the emulator yet
# (integration-blocked on the #201 mount seam), so the boot path is byte-identical.
test_disk_partmap: tests/test_disk_partmap.cpp disk_partmap.cpp ../include/disk_partmap.h
	$(call link_with_deps,,tests/test_disk_partmap.cpp disk_partmap.cpp)

# #1055: typed NanoKernel/DR address claims and sealed-witness contract.
# Header-only and standalone; deliberately links no CPU, MMU, VM, or JIT code.
test_guest_address: tests/test_guest_address.cpp ../include/guest_address.hpp
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_guest_address.cpp


# #1546: pure execution-authority state machine; no CPU/JIT adapter or guest run.
test_ns_chrp_execution_authority: tests/test_ns_chrp_execution_authority.cpp ../include/ns_chrp_execution_authority.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_ns_chrp_execution_authority.cpp

# #1546: pure access-ledger state machine. Its ON/OFF structure is portable.
test_chrp_access_ledger: tests/test_chrp_access_ledger.cpp ../include/ns_chrp_access_ledger.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_chrp_access_ledger.cpp

# #1061: pure realm-native Effective data transaction. The backend is injected
# for exhaustive mechanism tests and can return only an unresolved witness.
test_nk_dr_boundary_state: tests/test_nk_dr_boundary_state.cpp nk_dr_boundary_state.cpp tests/test_nk_dr_boundary_fixtures.h ../include/nk_dr_boundary_state.hpp
	$(call link_with_deps,,tests/test_nk_dr_boundary_state.cpp nk_dr_boundary_state.cpp)

test_guest_data_mmu: tests/test_guest_data_mmu.cpp guest_data_mmu.cpp paged_mmu.cpp guest_data_mmu_backend.h ../include/guest_data_mmu.hpp ../include/guest_address.hpp ../include/paged_mmu.h
	$(call link_with_deps,,tests/test_guest_data_mmu.cpp guest_data_mmu.cpp paged_mmu.cpp)

test_guest_instruction_mmu: tests/test_guest_instruction_mmu.cpp guest_instruction_mmu.cpp paged_mmu.cpp guest_instruction_mmu_backend.h ../include/guest_instruction_mmu.hpp ../include/guest_address.hpp ../include/paged_mmu.h
	$(call link_with_deps,,tests/test_guest_instruction_mmu.cpp guest_instruction_mmu.cpp paged_mmu.cpp)

# #1068: request-only live instruction transaction. CPU registers remain
# authority, PML is parity only, and no CPU/JIT consumer exists in this PR.
test_guest_instruction_mmu_live: namespace_admission.cpp vm_data_realm.cpp tests/test_guest_instruction_mmu_live.cpp guest_instruction_mmu.cpp guest_data_mmu.cpp paged_mmu.cpp paged_mmu_live.cpp mmio_bus.cpp ../kpx_cpu/guest_instruction_mmu_live.cpp ../kpx_cpu/guest_data_mmu_live.cpp core99_native_aperture.cpp ../kpx_cpu/guest_data_mmu_live_platform.h guest_instruction_mmu_backend.h ../include/guest_instruction_mmu_live.hpp ../include/guest_instruction_mmu.hpp ../include/guest_address.hpp ../include/paged_mmu_live.h ../include/paged_mmu.h ../include/mmio_bus.h
	$(call link_with_deps,-I../kpx_cpu,tests/test_guest_instruction_mmu_live.cpp ../kpx_cpu/guest_instruction_mmu_live.cpp ../kpx_cpu/guest_data_mmu_live.cpp core99_native_aperture.cpp guest_instruction_mmu.cpp guest_data_mmu.cpp paged_mmu.cpp paged_mmu_live.cpp mmio_bus.cpp machine_profile.cpp namespace_admission.cpp vm_data_realm.cpp)

test_ns_m18_bomb_frame: tests/test_ns_m18_bomb_frame.cpp ../include/ns_m18_bomb_frame.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_ns_m18_bomb_frame.cpp

# #1071: sealed non-mutating compile-ahead session. The test supplies the
# private CPU/PML/physical providers and proves that future words never set R,
# stage ISI, or outlive the immediate-use session.
test_guest_instruction_jit_live: tests/test_guest_instruction_jit_live.cpp paged_mmu.cpp vm_instruction_realm.cpp ../kpx_cpu/guest_instruction_jit_live.cpp ../kpx_cpu/guest_instruction_jit_live.h ../include/ns_chrp_execution_authority.h ../kpx_cpu/guest_isi_live.h ../kpx_cpu/guest_data_mmu_live_platform.h ../include/guest_instruction_mmu_live.hpp ../include/guest_instruction_mmu.hpp ../include/guest_address.hpp ../include/paged_mmu_live.h ../include/paged_mmu.h ../include/vm_instruction_realm.h
	$(call link_with_deps,-I../kpx_cpu,tests/test_guest_instruction_jit_live.cpp ../kpx_cpu/guest_instruction_jit_live.cpp paged_mmu.cpp vm_instruction_realm.cpp machine_profile.cpp)

# Fixture-only timing: both binaries use identical -O2 flags. The second
# adds clock reads inside the IJIT hit, so use its stage mix and the plain
# binary's total separately. Ledger-on loops also complete the diagnostic
# execution token after each lookup. Neither is a guest-speed measurement.
# NS_TEST_IJIT_SPAN_ONCE=1 selects the NewWorld endpoint-query arm; absent is
# the legacy fixture arm. PTE arms assert fresh reads, never walk reuse.
.PHONY: bench-ijit-cost
bench-ijit-cost:
	@if [ "$$(uname -s)" != Darwin ]; then echo 'bench-ijit-cost requires macOS mach_absolute_time'; exit 2; fi
	@tmp=$$(mktemp -d); trap 'rm -rf "$$tmp"' EXIT; \
	for variant in plain timed; do \
	  extra=''; [ "$$variant" = timed ] && extra='-DNS_IJIT_COST_BENCH'; \
	  $(CXX) $(CXXFLAGS) -O2 $(CPPFLAGS) $$extra -I../kpx_cpu -o "$$tmp/$$variant" \
	    tests/test_guest_instruction_jit_live.cpp ../kpx_cpu/guest_instruction_jit_live.cpp \
	    paged_mmu.cpp vm_instruction_realm.cpp machine_profile.cpp || exit $$?; \
	  if [ "$$variant" = timed ]; then "$$tmp/$$variant" >/dev/null || exit $$?; fi; \
	  for trial in 1 2 3; do for route in real pte pte-last; do for words in 1 2 32; do for ledger in 0 1; do \
	    echo "[ijit-cost-arm] variant=$$variant trial=$$trial route=$$route words=$$words ledger=$$ledger"; \
	    NS_TEST_IJIT_ROUTE=$$route NS_TEST_IJIT_COST_BENCH=$$words NS_TEST_IJIT_LEDGER=$$ledger "$$tmp/$$variant" || exit $$?; \
	  done; done; done; done; \
	done

.PHONY: bench-pte-read-now
bench-pte-read-now:
	@if [ "$$(uname -s)" != Darwin ]; then echo 'bench-pte-read-now requires macOS mach_absolute_time'; exit 2; fi
	@tmp=$$(mktemp -d); trap 'rm -rf "$$tmp"' EXIT; \
	$(CXX) $(CXXFLAGS) -O2 $(CPPFLAGS) -I../kpx_cpu -o "$$tmp/bench-pte-read-now" \
	  bench_pte_read_now.cpp ../kpx_cpu/guest_data_mmu_live.cpp core99_native_aperture.cpp guest_data_mmu.cpp \
	  paged_mmu.cpp paged_mmu_live.cpp mmio_bus.cpp machine_profile.cpp \
	  namespace_admission.cpp vm_data_realm.cpp || exit $$?; \
	NS_GDM_SPAN_ONCE=1 NS_MMIO_SPAN_FAST=1 NS_MMIO_SPAN_HULL=1 "$$tmp/bench-pte-read-now"

# #1061: request-only production adapter over live PML and sealed RAM/MMIO
# endpoints. Still has no CPU/JIT caller; this gate proves the authority closure.
test_gdm_span_once: namespace_admission.cpp vm_data_realm.cpp tests/test_gdm_span_once.cpp guest_data_mmu.cpp paged_mmu.cpp paged_mmu_live.cpp mmio_bus.cpp ../kpx_cpu/guest_data_mmu_live.cpp core99_native_aperture.cpp ../kpx_cpu/guest_data_mmu_live_platform.h guest_data_mmu_backend.h ../include/guest_data_mmu_live.hpp ../include/guest_data_mmu.hpp ../include/guest_address.hpp ../include/paged_mmu_live.h ../include/paged_mmu.h ../include/mmio_bus.h
	$(call link_with_deps,-I../kpx_cpu,tests/test_gdm_span_once.cpp ../kpx_cpu/guest_data_mmu_live.cpp core99_native_aperture.cpp guest_data_mmu.cpp paged_mmu.cpp paged_mmu_live.cpp mmio_bus.cpp machine_profile.cpp namespace_admission.cpp vm_data_realm.cpp)

test_guest_data_mmu_live: namespace_admission.cpp vm_data_realm.cpp tests/test_guest_data_mmu_live.cpp guest_data_mmu.cpp paged_mmu.cpp paged_mmu_live.cpp mmio_bus.cpp ../kpx_cpu/guest_data_mmu_live.cpp core99_native_aperture.cpp ../kpx_cpu/guest_data_mmu_live_platform.h guest_data_mmu_backend.h ../include/guest_data_mmu_live.hpp ../include/guest_data_mmu.hpp ../include/guest_address.hpp ../include/paged_mmu_live.h ../include/paged_mmu.h ../include/mmio_bus.h
	$(call link_with_deps,-I../kpx_cpu,tests/test_guest_data_mmu_live.cpp ../kpx_cpu/guest_data_mmu_live.cpp core99_native_aperture.cpp guest_data_mmu.cpp paged_mmu.cpp paged_mmu_live.cpp mmio_bus.cpp machine_profile.cpp namespace_admission.cpp vm_data_realm.cpp)

# #1061: exact-v02.27 DSI preflight and non-mutating delivery-plan staging.
# The test supplies sealed CPU/physical/MMU-result providers; there is no route
# injection API and no CPU/JIT state application in this checkpoint.
test_guest_dsi_live: tests/test_guest_dsi_live.cpp ../kpx_cpu/guest_dsi_live.cpp ../kpx_cpu/guest_dsi_live.h ../kpx_cpu/opcode_test_authority.h ../kpx_cpu/guest_data_mmu_live_platform.h ../include/guest_data_mmu_live.hpp ../include/guest_data_mmu.hpp ../include/guest_address.hpp ../include/exc_core.h exc_core.cpp
	$(call link_with_deps,-I../kpx_cpu,tests/test_guest_dsi_live.cpp ../kpx_cpu/guest_dsi_live.cpp exc_core.cpp)

test_guest_isi_live: tests/test_guest_isi_live.cpp ../kpx_cpu/guest_isi_live.cpp ../kpx_cpu/guest_isi_live.h ../kpx_cpu/guest_data_mmu_live_platform.h ../kpx_cpu/opcode_test_authority.h ../include/guest_instruction_mmu_live.hpp ../include/guest_instruction_mmu.hpp ../include/guest_address.hpp ../include/paged_mmu.h ../include/exc_core.h exc_core.cpp
	$(call link_with_deps,-I../kpx_cpu,tests/test_guest_isi_live.cpp ../kpx_cpu/guest_isi_live.cpp exc_core.cpp)

.PHONY: test_native_copy_entry_typed
test_native_copy_entry_typed:
	python3 tests/test_native_copy_entry_typed.py

.PHONY: test_native_copy_entry_typed_mutations
test_native_copy_entry_typed_mutations:
	python3 tests/test_native_copy_entry_typed.py --mutations

.PHONY: test_subpage_physical
test_subpage_physical:
	python3 tests/test_subpage_physical.py

# Real main adapter/VM/PML/canonical publication; synthetic owned RAM and CPU.
# A phony extraction target must be invoked explicitly by BOTH suite recipes:
# TESTS_PORTABLE's executable-only loop cannot run this Python build runner.
.PHONY: test_ata_production_memory_join
test_ata_production_memory_join:
	python3 tests/test_ata_production_memory_join.py

# NS_M18 S1 Task A2: mechanism-agnostic PPC classic MMU translation core.
# Standalone (no kpx_cpu link); spec-derived differential-implementation oracle.
test_paged_mmu: tests/test_paged_mmu.cpp paged_mmu.cpp ../include/paged_mmu.h
	$(call link_with_deps,,tests/test_paged_mmu.cpp paged_mmu.cpp)

# #1621 S2: software TLB core over the paged_mmu walkers (no emulator caller yet).
test_guest_tlb: tests/test_guest_tlb.cpp guest_tlb.cpp paged_mmu.cpp ../include/guest_tlb.h ../include/paged_mmu.h
	$(call link_with_deps,,tests/test_guest_tlb.cpp guest_tlb.cpp paged_mmu.cpp)

# #1621 S3 PR1: the live XLATE adapter, compiled out of guest_data_mmu_live.cpp unless
# NS_XLATE_ADAPTER_TEST is defined (only here), linked with the real live facade.
test_guest_xlate_adapter: tests/test_guest_xlate_adapter.cpp core99_native_aperture.cpp guest_tlb.cpp paged_mmu.cpp paged_mmu_live.cpp guest_data_mmu.cpp mmio_bus.cpp machine_profile.cpp namespace_admission.cpp vm_data_realm.cpp ../kpx_cpu/guest_data_mmu_live.cpp ../kpx_cpu/guest_data_mmu_live_platform.h ../include/guest_xlate.h ../include/guest_tlb.h ../include/paged_mmu.h
	$(call link_with_deps,-DNS_XLATE_ADAPTER_TEST -I../kpx_cpu,tests/test_guest_xlate_adapter.cpp ../kpx_cpu/guest_data_mmu_live.cpp core99_native_aperture.cpp guest_tlb.cpp guest_data_mmu.cpp paged_mmu.cpp paged_mmu_live.cpp mmio_bus.cpp machine_profile.cpp namespace_admission.cpp vm_data_realm.cpp)

test_xlate_multi_straddle: tests/test_xlate_multi_straddle.cpp core99_native_aperture.cpp guest_tlb.cpp paged_mmu.cpp paged_mmu_live.cpp guest_data_mmu.cpp mmio_bus.cpp machine_profile.cpp namespace_admission.cpp vm_data_realm.cpp ../kpx_cpu/guest_data_mmu_live.cpp ../kpx_cpu/guest_data_mmu_live_platform.h ../include/guest_xlate.h ../include/ns_xlate_multi_straddle.h ../include/guest_tlb.h ../include/paged_mmu.h
	$(call link_with_deps,-DNS_XLATE_ADAPTER_TEST -I../kpx_cpu,tests/test_xlate_multi_straddle.cpp ../kpx_cpu/guest_data_mmu_live.cpp core99_native_aperture.cpp guest_tlb.cpp guest_data_mmu.cpp paged_mmu.cpp paged_mmu_live.cpp mmio_bus.cpp machine_profile.cpp namespace_admission.cpp vm_data_realm.cpp)

test_paged_mmu_live: tests/test_paged_mmu_live.cpp paged_mmu_live.cpp paged_mmu.cpp ../include/paged_mmu_live.h ../include/paged_mmu.h
	$(call link_with_deps,,tests/test_paged_mmu_live.cpp paged_mmu_live.cpp paged_mmu.cpp)

# NS_M18 S2a: OF-CI callback + Core99 device-tree model.
# Standalone (no kpx_cpu link); structurally inert (no emulator caller).
# NS_OFCI_TEST_HOOKS exposes of_ci_test_stale_ihandle_slot() to this binary only,
# so --bad-ihandles can pin the ihandle bound (see the hook's comment).
test_openfirmware_ci: tests/test_openfirmware_ci.cpp tests/test_openfirmware_ci_stubs.cpp openfirmware_ci.cpp ofci_claim_epoch_observer.cpp ns_exit_dumps.cpp ns_trace_buffer.cpp machine_profile.cpp \
                      ../include/openfirmware_ci.h ../include/machine_profile.h ../include/ns_cpu_model.h ../VideoDriverNativeStub.i
	$(call link_with_deps,-DNS_EXIT_DUMPS_NO_DLADDR -DNS_OFCI_TEST_HOOKS -I../Unix,tests/test_openfirmware_ci.cpp tests/test_openfirmware_ci_stubs.cpp openfirmware_ci.cpp ofci_claim_epoch_observer.cpp ns_exit_dumps.cpp ns_trace_buffer.cpp machine_profile.cpp)

# NS_M18 S2b T1: staged-asset MacOS.elf ELF loader. Standalone (no kpx_cpu link);
# the pure parse/place core is compiled with TRAMPOLINE_LOADER_STANDALONE_TEST
# (the emulator wrapper is excluded). Placement half of G2b.a.
test_trampoline_loader: tests/test_trampoline_loader.cpp trampoline_loader.cpp ../include/trampoline_loader.h \
                        ../include/rom_decode.hpp ../include/rom_identity_digest.hpp
	$(call link_with_deps,-DTRAMPOLINE_LOADER_STANDALONE_TEST,tests/test_trampoline_loader.cpp trampoline_loader.cpp)

# NS_M18 S2b T2: the guest-callable r5 OF-CI marshalling shim (LOAD-BEARING).
# Standalone (no kpx_cpu link): the pure marshalling core is compiled with
# TRAMPOLINE_OFCI_SHIM_STANDALONE_TEST (the emulator wrapper excluded) and linked
# against openfirmware_ci.cpp; the planted-array micro-test drives a guest BE-32
# CHRP array THROUGH the shim's EXEC_NATIVE guest-entry opcode (G2b.shim).
test_trampoline_ofci_shim: tests/test_trampoline_ofci_shim.cpp tests/test_openfirmware_ci_stubs.cpp trampoline_ofci_shim.cpp openfirmware_ci.cpp \
                           machine_profile.cpp \
                           ../include/trampoline_ofci_shim.h ../include/openfirmware_ci.h ../include/machine_profile.h \
                           ../VideoDriverNativeStub.i
	$(call link_with_deps,-DNS_EXIT_DUMPS_NO_DLADDR -I../Unix -DTRAMPOLINE_OFCI_SHIM_STANDALONE_TEST,tests/test_trampoline_ofci_shim.cpp tests/test_openfirmware_ci_stubs.cpp trampoline_ofci_shim.cpp openfirmware_ci.cpp ofci_claim_epoch_observer.cpp ns_exit_dumps.cpp ns_trace_buffer.cpp machine_profile.cpp)

# NS_M18 S2b T3: the CHRP launch-seam static assertion (the gated-ON checkable
# half of G(T3) — the live launch is DEFERRED-TO-post-S1). Standalone: pins the
# reserved r5 shim region placement, the BE-32 shim-opcode round-trip, and the
# pinned CHRP entry ABI (r2/entry). Both emulator wrappers excluded.
test_trampoline_launch: tests/test_trampoline_launch.cpp trampoline_ofci_shim.cpp \
                        ../include/trampoline_loader.h ../include/trampoline_ofci_shim.h
	$(call link_with_deps,-DTRAMPOLINE_OFCI_SHIM_STANDALONE_TEST -DTRAMPOLINE_LOADER_STANDALONE_TEST,tests/test_trampoline_launch.cpp trampoline_ofci_shim.cpp)

# NS_M18 S2b T4: the OF-CI wiring micro-test (G(T4)). Standalone: links the pure
# marshalling core + openfirmware_ci.cpp + the T4 call-method backends; drives a
# planted call-method array (/mmu translate + getprop + a colliding /mmu claim)
# END-TO-END through of_ci_callback into the pinned backends. The /mmu stub's STOP
# hook is left NULL so the [S2B-SHIM-COLLIDE] tripwire is asserted via the catch
# code + collision count (no abort). Emulator shim wrapper excluded.
test_trampoline_ofci_wiring: tests/test_trampoline_ofci_wiring.cpp tests/test_openfirmware_ci_stubs.cpp trampoline_ofci_shim.cpp \
                             openfirmware_ci.cpp ns_trace_buffer.cpp trampoline_ofci_backends.cpp \
                             paged_mmu_live.cpp paged_mmu.cpp machine_profile.cpp \
                             ../include/trampoline_ofci_backends.h ../include/trampoline_ofci_shim.h \
                             ../include/trampoline_loader.h ../include/openfirmware_ci.h \
                             ../include/paged_mmu_live.h ../include/paged_mmu.h ../include/machine_profile.h \
                             ../VideoDriverNativeStub.i
	$(call link_with_deps,-DNS_EXIT_DUMPS_NO_DLADDR -I../Unix -DTRAMPOLINE_OFCI_SHIM_STANDALONE_TEST,tests/test_trampoline_ofci_wiring.cpp tests/test_openfirmware_ci_stubs.cpp trampoline_ofci_shim.cpp openfirmware_ci.cpp ofci_claim_epoch_observer.cpp ns_exit_dumps.cpp ns_trace_buffer.cpp trampoline_ofci_backends.cpp paged_mmu_live.cpp paged_mmu.cpp machine_profile.cpp)

# NS_M18 S3-Task-0 item-0: Dolphin SHM-arena platform-feasibility spike.
# Standalone (no kpx_cpu, no paged_mmu link); proves the mach VM aliasing/remap
# primitive on macOS arm64. Inert: linked into no emulator binary.
test_shm_arena_spike: tests/test_shm_arena_spike.cpp
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_shm_arena_spike.cpp

# B2 HEAVY/arena de-risk: EXECUTABLE-alias feasibility (one backing, two views,
# one of them the JIT's executable arena window). Standalone; macOS-arm64 only.
test_arena_alias: tests/test_arena_alias.cpp
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_arena_alias.cpp

test_emu_lowmem_alias: tests/test_emu_lowmem_alias.cpp
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_emu_lowmem_alias.cpp

test_vm_shadow_map_spike: tests/test_vm_shadow_map_spike.cpp ../include/vm_shadow_map.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_vm_shadow_map_spike.cpp

test_ns_fault_handoff: tests/test_ns_fault_handoff.cpp ../include/ns_fault_handoff.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_ns_fault_handoff.cpp

test_ns_dsi_band: tests/test_ns_dsi_band.cpp ../include/ns_dsi_band.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_ns_dsi_band.cpp

# #1621 Q7 / #1970 NS_NK_MEMRETRY_CENSUS pure buckets (header-only, ns_nk_memretry_q7.h).
test_ns_nk_memretry_q7: tests/test_ns_nk_memretry_q7.cpp ../include/ns_nk_memretry_q7.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_ns_nk_memretry_q7.cpp

.PHONY: test_ns_nk_memretry_q7_mutations
test_ns_nk_memretry_q7_mutations:
	python3 tests/test_ns_nk_memretry_q7_mutations.py

test_vm_data_realm: tests/test_vm_data_realm.cpp vm_data_realm.cpp ../include/vm_data_realm.h ../include/vm_shadow_map.h
	$(call link_with_deps,,tests/test_vm_data_realm.cpp vm_data_realm.cpp)

NAMESPACE_ADMISSION_DEPS = namespace_admission.cpp ../include/namespace_admission.h \
 ../include/ns_nk_copy_access.h ../include/ppc_memory_realm.h \
 ../include/paged_mmu.h ../include/vm_data_realm.h ../include/vm_shadow_map.h ../include/vm_irp_aperture.h
test_namespace_admission: tests/test_namespace_admission.cpp $(NAMESPACE_ADMISSION_DEPS) vm_data_realm.cpp paged_mmu.cpp
	$(call link_with_deps,,tests/test_namespace_admission.cpp namespace_admission.cpp vm_data_realm.cpp paged_mmu.cpp)

# The dedicated fixture includes actual namespace_admission.cpp once to exercise
# its private fixed limiter. Do not also link that implementation as an object.
test_namespace_admission_budget: tests/test_namespace_admission_budget.cpp $(NAMESPACE_ADMISSION_DEPS) vm_data_realm.cpp paged_mmu.cpp
	$(call link_with_deps,,tests/test_namespace_admission_budget.cpp vm_data_realm.cpp paged_mmu.cpp)

test_vm_instruction_realm: tests/test_vm_instruction_realm.cpp vm_instruction_realm.cpp ../include/vm_instruction_realm.h
	$(call link_with_deps,,tests/test_vm_instruction_realm.cpp vm_instruction_realm.cpp)

# NS_M18 S3-Task-0 (live-MMU de-risk follow-on): multi-entry transaction spike.
# Standalone (no kpx_cpu, no paged_mmu link); proves the SET re-alias / cross-region
# concurrent-reader / mixed-perm-fork / remap-latency questions the single-remap spike
# left OWED. Inert: linked into no emulator binary.
test_shm_arena_multientry: tests/test_shm_arena_multientry.cpp
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_shm_arena_multientry.cpp

clean:
	rm -f $(TESTS) $(TESTS:=.d) *.d test_nvram_native_wire_shim.o
	rm -rf $(addsuffix .dSYM,$(TESTS)) build/obj

.PHONY: test clean

test_nk_mmu_trace: tests/test_nk_mmu_trace.cpp nk_mmu_trace.cpp ../include/nk_mmu_trace.h
	$(call link_with_deps,,tests/test_nk_mmu_trace.cpp nk_mmu_trace.cpp)

test_nk_checkpoint: tests/test_nk_checkpoint.cpp nk_checkpoint.cpp ../include/nk_checkpoint.h
	$(call link_with_deps,,tests/test_nk_checkpoint.cpp nk_checkpoint.cpp)

test_bootstack_resource_contract: tests/test_bootstack_resource_contract.cpp ../include/ns_bootstack_resource_contract.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_bootstack_resource_contract.cpp

test_bootstack_resource_runtime: tests/test_bootstack_resource_runtime.cpp ../ns_bootstack_resource_runtime.cpp ../include/ns_bootstack_resource_contract.h
	$(call link_with_deps,,tests/test_bootstack_resource_runtime.cpp ../ns_bootstack_resource_runtime.cpp)

# Investigation-tooling item 1: fast-forward-via-JIT then interpret-a-window switch (#201).
test_ns_interp_window: tests/test_ns_interp_window.cpp ns_interp_window.cpp ../include/ns_interp_window.h
	$(call link_with_deps,,tests/test_ns_interp_window.cpp ns_interp_window.cpp)

# Investigation-tooling item 2: VBL-safe in-memory trace ring (#194/#201).
test_ns_trace_buffer: tests/test_ns_trace_buffer.cpp ns_trace_buffer.cpp ../include/ns_trace_buffer.h ../include/ns_exit_dumps.h
	$(call link_with_deps,,tests/test_ns_trace_buffer.cpp ns_trace_buffer.cpp)

test_ns_bootstate: tests/test_ns_bootstate.cpp ns_bootstate.cpp ../include/ns_bootstate.h
	$(call link_with_deps,,tests/test_ns_bootstate.cpp ns_bootstate.cpp)

test_ns_exit_dumps: tests/test_ns_exit_dumps.cpp ns_exit_dumps.cpp ../include/ns_exit_dumps.h
	$(call link_with_deps,,tests/test_ns_exit_dumps.cpp ns_exit_dumps.cpp)

# #1605: the [HTAB-FAULT] exit line must print on UNARMED runs (child-process cases).
test_htab_fault_exit_line: tests/test_htab_fault_exit_line.cpp paged_mmu_live.cpp paged_mmu.cpp ../include/paged_mmu_live.h ../include/paged_mmu.h
	$(call link_with_deps,,tests/test_htab_fault_exit_line.cpp paged_mmu_live.cpp paged_mmu.cpp)

# NS_M18 S1 (standalone): Dolphin Dynamic-BAT shadow-arena. Links the BAT
# shadow-arena (mach_vm_map FIXED|OVERWRITE re-alias, proven by the SHM spikes) +
# paged_mmu.cpp as the EA->PA agreement oracle. No kpx_cpu / emulator link; inert
# in the binary until S1 integration. Dolphin GPLv2 SHA 144d19433aa734c1.
test_dolphin_bat_arena: tests/test_dolphin_bat_arena.cpp dolphin_bat_arena.cpp paged_mmu.cpp paged_mmu_live.cpp \
                        ../include/dolphin_bat_arena.h ../include/paged_mmu.h ../include/paged_mmu_live.h
	$(call link_with_deps,,tests/test_dolphin_bat_arena.cpp dolphin_bat_arena.cpp paged_mmu.cpp paged_mmu_live.cpp)

# ---- Salvaged tests (origin branches recorded in docs/newworld-boot/SALVAGE-INDEX.md) ----

# #911 observer offload spike: bounded producer/consumer ring, off-thread consumer.
test_obs_ring: tests/test_obs_ring.cpp obs_ring.cpp ../include/obs_ring.h
	$(call link_with_deps,-pthread,tests/test_obs_ring.cpp obs_ring.cpp)

# #911 observer offload spike: speculative sector readahead on a helper thread.
test_io_readahead: tests/test_io_readahead.cpp io_readahead.cpp ../include/io_readahead.h
	$(call link_with_deps,-pthread,tests/test_io_readahead.cpp io_readahead.cpp)

# #1151 guest page-table census: pure, allocation-free, fails closed on any uncertainty.
# #1620 T1a forge EmulatorData page redirect (NS_M18_EDP_REDIRECT): mapping, seed
# rule, refusal, exit-report guard.
# #1621 Option 1 MemRetry DAR token (header-only, ns_memretry_token.h).
test_ns_memretry_token: tests/test_ns_memretry_token.cpp ../include/ns_memretry_token.h ../include/ns_apr_ext_bound.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_ns_memretry_token.cpp

test_ns_apr_ext_bound: tests/test_ns_apr_ext_bound.cpp ../include/ns_apr_ext_bound.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_ns_apr_ext_bound.cpp

test_nk_window_guard: tests/test_nk_window_guard.cpp ../include/nk_window_guard.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_nk_window_guard.cpp

test_ns_lowmem_zero_canonical: tests/test_ns_lowmem_zero_canonical.cpp ../include/ns_lowmem_zero_canonical.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_ns_lowmem_zero_canonical.cpp

test_ns_wp3_trap_latch: tests/test_ns_wp3_trap_latch.cpp ../include/ns_wp3_trap_latch.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_ns_wp3_trap_latch.cpp

test_nk_kdp_identity: tests/test_nk_kdp_identity.cpp ../include/nk_kdp_identity.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -Wall -Wextra -Werror -o $@ tests/test_nk_kdp_identity.cpp

test_guest_vec_route: tests/test_guest_vec_route.cpp ../include/guest_vec_route.h ../include/nk_kdp_identity.h ../include/ppc_encode.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -Wall -Wextra -Werror -o $@ tests/test_guest_vec_route.cpp

test_ns_wp3_rfi_latch: tests/test_ns_wp3_rfi_latch.cpp exc_core.cpp paged_mmu_live.cpp paged_mmu.cpp ../include/ns_wp3_rfi_latch.h ../include/exc_core.h ../include/paged_mmu_live.h ../include/paged_mmu.h
	$(call link_with_deps,,tests/test_ns_wp3_rfi_latch.cpp exc_core.cpp paged_mmu_live.cpp paged_mmu.cpp)

test_wp4_poll_return_lease: tests/test_wp4_poll_return_lease.cpp wp4_poll_return_lease_model.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_wp4_poll_return_lease.cpp

test_wp4_context_return: tests/test_wp4_context_return.cpp ../include/wp4_context_return.h ../include/wp4_context_native.h ../include/wp4_ext_trial.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_wp4_context_return.cpp

test_ns_wp4_program_exc: tests/test_ns_wp4_program_exc.cpp exc_core.cpp ../include/ns_wp4_program_exc.h ../include/exc_core.h
	$(call link_with_deps,,tests/test_ns_wp4_program_exc.cpp exc_core.cpp)

test_ns_nested_stuck: tests/test_ns_nested_stuck.cpp ../include/ns_nested_stuck.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_ns_nested_stuck.cpp

# #1942 NS_RTC_EPOCH parse contract (header-only, ns_rtc_epoch.h).
test_ns_rtc_epoch: tests/test_ns_rtc_epoch.cpp ../include/ns_rtc_epoch.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_ns_rtc_epoch.cpp

# #2016 NS_RTC_CLOCK=host|vm default matrix and RTC arithmetic (header-only, ns_rtc_clock.h).
test_ns_rtc_clock: tests/test_ns_rtc_clock.cpp ../include/ns_rtc_clock.h ../include/ns_rtc_epoch.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_ns_rtc_clock.cpp

# #1959 NS_LOWMEM_WRITE_OBS recorder + predicate mutation check, standalone (no ns_exit_dumps).
test_ns_lowmem_write_obs: tests/test_ns_lowmem_write_obs.cpp ns_lowmem_write_obs.cpp ../include/ns_lowmem_write_obs.h
	$(call link_with_deps,-DNS_LMWO_STANDALONE_TEST,tests/test_ns_lowmem_write_obs.cpp ns_lowmem_write_obs.cpp)

# #1959 step 2: NS_FP_TBSTORE_WATCH shape/op/low predicates + mutation check + recorder.
test_ns_fp_tbstore_watch: tests/test_ns_fp_tbstore_watch.cpp ns_fp_tbstore_watch.cpp ../include/ns_fp_tbstore_watch.h
	$(call link_with_deps,-DNS_FPTB_STANDALONE_TEST,tests/test_ns_fp_tbstore_watch.cpp ns_fp_tbstore_watch.cpp)

# #1938 Stage A NS_DETLOG rings + writer, standalone (no ns_exit_dumps registration).
test_ns_detlog: tests/test_ns_detlog.cpp ns_detlog.cpp ../include/ns_detlog.h ../include/ns_guest_cap.h ../include/ns_virt_tick.h
	$(call link_with_deps,-DNS_DETLOG_STANDALONE_TEST,tests/test_ns_detlog.cpp ns_detlog.cpp)

# #1950 NS_VIRT_TICK deadline arithmetic + parse contract (header-only, ns_virt_tick.h).
# #2003 NS_GUEST_CAP / detlog budget parser and stop predicate (header-only).
test_ns_guest_cap: tests/test_ns_guest_cap.cpp ../include/ns_guest_cap.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_ns_guest_cap.cpp

test_ns_virt_tick: tests/test_ns_virt_tick.cpp tests/test_ns_virt_tick_tu2.cpp ../include/ns_virt_tick.h
	$(call link_with_deps,,tests/test_ns_virt_tick.cpp tests/test_ns_virt_tick_tu2.cpp)

# #1999/#2000 NS_VIRT_EVENTS=cpu: MPSC ring (FIFO, overflow coalesce + count, stress) and
# CPU-thread EventScheduler servicing on work deadlines.  -pthread: the stress test runs
# producer threads against a concurrent consumer.
test_ns_virt_events: tests/test_ns_virt_events.cpp event_sched.cpp ../include/ns_virt_events.h ../include/ns_virt_tick.h ../include/event_sched.h
	$(call link_with_deps,-pthread,tests/test_ns_virt_events.cpp event_sched.cpp)

# #1981 NS_GUEST_CLOCK=cpu paced guest clock (credit, cap, monotonicity, cross-thread
# publish, idle ceiling, simulated SIGSTOP).  -pthread: one test runs a reader thread.
test_guest_clock: tests/test_guest_clock.cpp guest_clock.cpp ../include/guest_clock.h
	$(call link_with_deps,-pthread,tests/test_guest_clock.cpp guest_clock.cpp)

test_ns_diag_guest_span: tests/test_ns_diag_guest_span.cpp ../include/ns_diag_guest_span.h ../include/host_mapping_probe.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_ns_diag_guest_span.cpp

test_edp_redirect: tests/test_edp_redirect.cpp edp_redirect.cpp ../include/edp_redirect.h ../include/host_mapping_probe.h
	$(call link_with_deps,,tests/test_edp_redirect.cpp edp_redirect.cpp)

test_kdp_inforec_alias: tests/test_kdp_inforec_alias.cpp ../include/ns_kdp_inforec_alias.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_kdp_inforec_alias.cpp

test_irp_redirect: tests/test_irp_redirect.cpp edp_redirect.cpp ../include/ns_irp_redirect.h ../include/ns_wp3.h ../include/edp_redirect.h ../include/host_mapping_probe.h
	$(call link_with_deps,-Wextra -Werror,tests/test_irp_redirect.cpp edp_redirect.cpp)

test_cpu_boot_state: tests/test_cpu_boot_state.cpp ../kpx_cpu/src/cpu/ppc/cpu_boot_state.hpp
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -Wall -Wextra -Werror -o $@ tests/test_cpu_boot_state.cpp

test_wp4_arena_poll_budget: tests/test_wp4_arena_poll_budget.cpp ../include/wp4_arena_poll_budget.h ../include/wp4_ext_trial.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -Wextra -Werror -o $@ tests/test_wp4_arena_poll_budget.cpp

test_vm_page_census: tests/test_vm_page_census.cpp vm_page_census.cpp ../include/vm_page_census.h
	$(call link_with_deps,,tests/test_vm_page_census.cpp vm_page_census.cpp)

# #1151 MixedMode long-BSR continuation return route.
test_mixedmode_return_route: tests/test_mixedmode_return_route.cpp mixedmode_return_route.cpp \
                             ../include/mixedmode_return_route.h
	$(call link_with_deps,,tests/test_mixedmode_return_route.cpp mixedmode_return_route.cpp)

# #1151 offline adjudication of the JIT/interpreter data-view split (self-contained model).
test_vm_lane_router_equivalence: tests/test_vm_lane_router_equivalence.cpp
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_vm_lane_router_equivalence.cpp

test_ofci_claim_epoch_observer: tests/test_ofci_claim_epoch_observer.cpp \
                                ofci_claim_epoch_observer.cpp \
                                ../include/ofci_claim_epoch_observer.h
	$(call link_with_deps,-DNS_EXIT_DUMPS_NO_DLADDR,tests/test_ofci_claim_epoch_observer.cpp ofci_claim_epoch_observer.cpp ns_exit_dumps.cpp)

test_nk_integrity_observer: tests/test_nk_integrity_observer.cpp \
                            nk_integrity_observer.cpp \
                            ../include/nk_integrity_observer.h
	$(call link_with_deps,-DNS_EXIT_DUMPS_NO_DLADDR,tests/test_nk_integrity_observer.cpp nk_integrity_observer.cpp ofci_claim_epoch_observer.cpp ns_exit_dumps.cpp)

# Real landed resolver prerequisite; deliberately not linked into the emulator.
test_disk_prime_transaction: tests/test_disk_prime_transaction.cpp disk_prime_transaction.cpp guest_tlb.cpp paged_mmu.cpp ../include/disk_prime_transaction.h ../include/guest_tlb.h ../include/paged_mmu.h
	$(call link_with_deps,-std=c++11 -Wall -Wextra -Werror -I../include,tests/test_disk_prime_transaction.cpp disk_prime_transaction.cpp guest_tlb.cpp paged_mmu.cpp)

# Real GDM source with synthetic RAM/ROM. Includes the caller's post-load
# validation; this is endpoint cost, not a guest throughput measurement.
.PHONY: bench-readable-span
bench-readable-span:
	@if [ "$$(uname -s)" != Darwin ]; then echo 'bench-readable-span requires macOS'; exit 2; fi
	@tmp=$$(mktemp -d); trap 'rm -rf "$$tmp"' EXIT; \
	$(CXX) $(CXXFLAGS) -O2 $(CPPFLAGS) -I../kpx_cpu -o "$$tmp/bench-readable-span" \
	  bench_readable_span.cpp ../kpx_cpu/guest_data_mmu_live.cpp core99_native_aperture.cpp guest_data_mmu.cpp \
	  paged_mmu.cpp paged_mmu_live.cpp mmio_bus.cpp machine_profile.cpp \
	  namespace_admission.cpp vm_data_realm.cpp || exit $$?; \
	NS_GDM_SPAN_ONCE=1 NS_MMIO_SPAN_FAST=1 NS_MMIO_SPAN_HULL=1 "$$tmp/bench-readable-span"

# Host-only production observer body and checked synthetic namespaces.
test_ns_loader_read_observer: tests/test_ns_loader_read_observer.cpp ../include/ns_loader_read_observer.h ../kpx_cpu/src/cpu/ppc/ppc-loader-read-observer.inc
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -o $@ tests/test_ns_loader_read_observer.cpp

# Opaque host storage tests have no ROM or emulator runtime dependencies.
test_nvram_image: tests/test_nvram_image.cpp nvram_image.cpp ../include/nvram_store.h ../include/rom_identity_digest.hpp
	$(call link_with_deps,,tests/test_nvram_image.cpp nvram_image.cpp)

test_nvram_store_unix: tests/test_nvram_store_unix.cpp nvram_image.cpp ../Unix/nvram_store_unix.cpp ../include/nvram_store.h ../include/rom_identity_digest.hpp
	$(call link_with_deps,,tests/test_nvram_store_unix.cpp nvram_image.cpp ../Unix/nvram_store_unix.cpp)

# Fixed physical-only Core99 route; synthetic CPU/device, real live facade.
test_core99_native_route: tests/test_core99_native_route.cpp core99_native_aperture.cpp ../kpx_cpu/guest_data_mmu_live.cpp guest_data_mmu.cpp paged_mmu.cpp paged_mmu_live.cpp mmio_bus.cpp machine_profile.cpp namespace_admission.cpp vm_data_realm.cpp ../include/core99_native_aperture.h ../include/core99_native_route.hpp
	$(call link_with_deps,-I../kpx_cpu,tests/test_core99_native_route.cpp core99_native_aperture.cpp ../kpx_cpu/guest_data_mmu_live.cpp guest_data_mmu.cpp paged_mmu.cpp paged_mmu_live.cpp mmio_bus.cpp machine_profile.cpp namespace_admission.cpp vm_data_realm.cpp)
# Synthetic ROM-client contract only; no production device or store linkage.
test_core99_rom_algorithm: tests/test_core99_rom_algorithm.cpp tests/core99_rom_client_test.h
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $< -o $@

test_nvram_micron_flash: tests/test_nvram_micron_flash.cpp nvram_micron_flash.cpp ../include/nvram_micron_flash.h
	$(call link_with_deps,,tests/test_nvram_micron_flash.cpp nvram_micron_flash.cpp)

# Test-only composition. Full 1 MiB candidate/complement checks for each of
# 8192 byte writes need optimization to stay practical under the CI default -O0.
# CHECK assertions remain active; this sets no emulator optimization policy.
test_core99_client_device: tests/test_core99_client_device.cpp tests/core99_rom_client_test.h nvram_micron_flash.cpp ../include/nvram_micron_flash.h
	$(call link_with_deps,-O2,tests/test_core99_client_device.cpp nvram_micron_flash.cpp)

# Real host durability adapter, still independent of emulator/ROM execution.
test_nvram_durable_flash: nvram_firmware_transaction.cpp ../include/nvram_firmware_transaction.h tests/test_nvram_durable_flash.cpp nvram_image.cpp nvram_micron_flash.cpp ../Unix/nvram_store_unix.cpp ../Unix/nvram_durable_flash.cpp ../include/nvram_store.h ../include/nvram_durable_flash.h ../include/nvram_micron_flash.h ../include/rom_identity_digest.hpp
	$(call link_with_deps,-pthread,nvram_firmware_transaction.cpp tests/test_nvram_durable_flash.cpp nvram_image.cpp nvram_micron_flash.cpp ../Unix/nvram_store_unix.cpp ../Unix/nvram_durable_flash.cpp)

# Pre-native virtual firmware transactions use the same real Store owner.
test_nvram_firmware_transaction: tests/test_nvram_firmware_transaction.cpp nvram_firmware_transaction.cpp nvram_image.cpp nvram_micron_flash.cpp ../Unix/nvram_store_unix.cpp ../Unix/nvram_durable_flash.cpp ../include/nvram_firmware_transaction.h ../include/nvram_durable_flash.h
	$(call link_with_deps,-pthread,tests/test_nvram_firmware_transaction.cpp nvram_firmware_transaction.cpp nvram_image.cpp nvram_micron_flash.cpp ../Unix/nvram_store_unix.cpp ../Unix/nvram_durable_flash.cpp)

# Explicit new-device virtual firmware producer; no runtime publication.
test_nvram_firmware_format: tests/test_nvram_firmware_format.cpp nvram_firmware_format.cpp ../include/nvram_firmware_format.h
	$(call link_with_deps,,tests/test_nvram_firmware_format.cpp nvram_firmware_format.cpp)

# Explicit lifecycle owner uses actual Store/bridge and inherited OS file locks.
test_nvram_launch_owner: ../include/rom_identity_digest.hpp $(wildcard ../include/nvram*.h) tests/test_nvram_launch_owner.cpp ../Unix/nvram_launch_owner.cpp ../include/nvram_launch_owner.h nvram_firmware_format.cpp nvram_firmware_transaction.cpp nvram_image.cpp nvram_micron_flash.cpp ../Unix/nvram_store_unix.cpp ../Unix/nvram_durable_flash.cpp
	$(call link_with_deps,-pthread,tests/test_nvram_launch_owner.cpp ../Unix/nvram_launch_owner.cpp nvram_firmware_format.cpp nvram_firmware_transaction.cpp nvram_image.cpp nvram_micron_flash.cpp ../Unix/nvram_store_unix.cpp ../Unix/nvram_durable_flash.cpp)

# Neutral cold ownership and independent facts; no formatter or repair in production recovery code.
test_nvram_recovery_owner: tests/test_nvram_recovery_owner.cpp tests/test_nvram_launch_owner.cpp ../Unix/nvram_recovery_owner.cpp ../include/nvram_recovery_owner.h ../include/rom_identity_digest.hpp $(wildcard ../include/nvram*.h) ../Unix/nvram_launch_owner.cpp nvram_firmware_format.cpp nvram_firmware_transaction.cpp nvram_image.cpp nvram_micron_flash.cpp ../Unix/nvram_store_unix.cpp ../Unix/nvram_durable_flash.cpp
	$(call link_with_deps,-pthread,tests/test_nvram_recovery_owner.cpp ../Unix/nvram_recovery_owner.cpp ../Unix/nvram_launch_owner.cpp nvram_firmware_format.cpp nvram_firmware_transaction.cpp nvram_image.cpp nvram_micron_flash.cpp ../Unix/nvram_store_unix.cpp ../Unix/nvram_durable_flash.cpp)

# Real single executor and borrowed native x8 endpoint; no emulator activation.
test_nvram_native_bridge: tests/test_nvram_native_bridge.cpp ../Unix/nvram_native_bridge.cpp ../include/nvram_native_bridge.h ../include/core99_native_aperture.h ../include/nvram_durable_flash.h ../include/nvram_store.h ../include/nvram_micron_flash.h nvram_firmware_transaction.cpp nvram_image.cpp nvram_micron_flash.cpp ../Unix/nvram_store_unix.cpp ../Unix/nvram_durable_flash.cpp
	$(call link_with_deps,-pthread,tests/test_nvram_native_bridge.cpp ../Unix/nvram_native_bridge.cpp nvram_firmware_transaction.cpp nvram_image.cpp nvram_micron_flash.cpp ../Unix/nvram_store_unix.cpp ../Unix/nvram_durable_flash.cpp)

# Strict admitted OF + real durable owner; no emulator launch or CPU provider.
test_ofci_nvram_strict: ../include/ofci_effect_authority.h ../include/ofci_interval_allocator.h tests/test_ofci_nvram_strict.cpp tests/test_openfirmware_ci_stubs.cpp trampoline_ofci_shim.cpp trampoline_ofci_strict.cpp openfirmware_ci.cpp nvram_firmware_transaction.cpp nvram_image.cpp nvram_micron_flash.cpp ../Unix/nvram_store_unix.cpp ../Unix/nvram_durable_flash.cpp ../include/ofci_guest_memory.h ../include/nvram_ofci_bridge.h ../include/openfirmware_ci.h ../include/trampoline_ofci_shim.h
	$(call link_with_deps,-pthread -DNS_EXIT_DUMPS_NO_DLADDR -I../Unix -DTRAMPOLINE_OFCI_SHIM_STANDALONE_TEST,tests/test_ofci_nvram_strict.cpp tests/test_openfirmware_ci_stubs.cpp trampoline_ofci_shim.cpp trampoline_ofci_strict.cpp openfirmware_ci.cpp ofci_claim_epoch_observer.cpp ns_exit_dumps.cpp ns_trace_buffer.cpp machine_profile.cpp nvram_firmware_transaction.cpp nvram_image.cpp nvram_micron_flash.cpp ../Unix/nvram_store_unix.cpp ../Unix/nvram_durable_flash.cpp)

# Closed live CPU RAM provider; synthetic CPU authority, no ROM or launch.
test_ofci_cpu_memory: tests/test_ofci_cpu_memory.cpp tests/test_core99_native_route.cpp ../kpx_cpu/ofci_guest_memory_live.hpp ../include/ofci_guest_memory.h core99_native_aperture.cpp ../kpx_cpu/guest_data_mmu_live.cpp guest_data_mmu.cpp paged_mmu.cpp paged_mmu_live.cpp mmio_bus.cpp machine_profile.cpp namespace_admission.cpp vm_data_realm.cpp
	$(call link_with_deps,-I../kpx_cpu,tests/test_ofci_cpu_memory.cpp core99_native_aperture.cpp ../kpx_cpu/guest_data_mmu_live.cpp guest_data_mmu.cpp paged_mmu.cpp paged_mmu_live.cpp mmio_bus.cpp machine_profile.cpp namespace_admission.cpp vm_data_realm.cpp)

# Real platform allocation/helper test; no replacement creator definitions.
test_fresh_placement_history: tests/test_fresh_placement_history.cpp fresh_placement_platform.cpp trampoline_loader.cpp ../include/fresh_placement_history.hpp ../include/trampoline_loader.h ../Unix/config.h
	$(call link_with_deps,-DTRAMPOLINE_LOADER_STANDALONE_TEST -DNS_PLACEMENT_REDUCER_TEST -DHAVE_CONFIG_H -I../Unix -I../CrossPlatform,tests/test_fresh_placement_history.cpp fresh_placement_platform.cpp trampoline_loader.cpp ../CrossPlatform/vm_alloc.cpp)

# Legacy nvram-only boundary + actual DurableFlash/Store; no CPU provider.
test_ofci_nvram_legacy: tests/test_ofci_nvram_legacy.cpp tests/test_openfirmware_ci_stubs.cpp trampoline_ofci_legacy_nvram.cpp trampoline_ofci_shim.cpp openfirmware_ci.cpp ofci_claim_epoch_observer.cpp ns_exit_dumps.cpp ns_trace_buffer.cpp machine_profile.cpp nvram_firmware_format.cpp nvram_firmware_transaction.cpp nvram_image.cpp nvram_micron_flash.cpp ../Unix/nvram_store_unix.cpp ../Unix/nvram_durable_flash.cpp ../include/trampoline_ofci_shim.h ../include/openfirmware_ci.h ../include/nvram_ofci_bridge.h ../include/nvram_durable_flash.h ../include/nvram_firmware_format.h ../include/nvram_firmware_transaction.h
	$(call link_with_deps,-pthread -DNS_EXIT_DUMPS_NO_DLADDR -I../Unix -DTRAMPOLINE_OFCI_SHIM_STANDALONE_TEST,tests/test_ofci_nvram_legacy.cpp tests/test_openfirmware_ci_stubs.cpp trampoline_ofci_legacy_nvram.cpp trampoline_ofci_shim.cpp openfirmware_ci.cpp ofci_claim_epoch_observer.cpp ns_exit_dumps.cpp ns_trace_buffer.cpp machine_profile.cpp nvram_firmware_format.cpp nvram_firmware_transaction.cpp nvram_image.cpp nvram_micron_flash.cpp ../Unix/nvram_store_unix.cpp ../Unix/nvram_durable_flash.cpp)

CHECKPOINT_SRC = ../Unix/nvram_bank_checkpoint.cpp ../Unix/nvram_durable_flash.cpp ../Unix/nvram_store_unix.cpp nvram_micron_flash.cpp nvram_image.cpp nvram_firmware_format.cpp nvram_firmware_transaction.cpp core99_native_aperture.cpp mmio_bus.cpp mmio_machfault.cpp a64_mmio_decode.cpp machine_profile.cpp
test_nvram_bank_checkpoint: tests/test_nvram_bank_checkpoint.cpp $(CHECKPOINT_SRC) ../include/nvram_bank_checkpoint.h ../include/nvram_durable_flash.h ../include/nvram_micron_flash.h ../include/mmio_bus.h
	$(call link_with_deps,-I../kpx_cpu/src -pthread,tests/test_nvram_bank_checkpoint.cpp $(CHECKPOINT_SRC))


# Composite lifecycle fixture, excluding the emulator wrapper only; binding is captured.
test_nvram_native_wire_shim.o: trampoline_ofci_shim.cpp ../include/trampoline_ofci_shim.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -DTRAMPOLINE_OFCI_SHIM_STANDALONE_TEST -c $< -o $@
WIRE_SRC = ../Unix/nvram_native_wire.cpp ../Unix/nvram_launch_owner.cpp trampoline_ofci_legacy_nvram.cpp openfirmware_ci.cpp ofci_claim_epoch_observer.cpp ns_exit_dumps.cpp ns_trace_buffer.cpp tests/test_openfirmware_ci_stubs.cpp
test_nvram_native_wire: tests/test_nvram_native_wire.cpp tests/test_nvram_launch_owner.cpp $(WIRE_SRC) $(CHECKPOINT_SRC) test_nvram_native_wire_shim.o ../include/nvram_native_wire.h ../include/mmio_bus.h ../include/core99_native_aperture.h ../CrossPlatform/vm_alloc.cpp ../Unix/config.h
	$(call link_with_deps,-DNS_EXIT_DUMPS_NO_DLADDR -DHAVE_CONFIG_H -I../Unix -I../CrossPlatform -pthread,tests/test_nvram_native_wire.cpp $(WIRE_SRC) $(CHECKPOINT_SRC) test_nvram_native_wire_shim.o ../CrossPlatform/vm_alloc.cpp)

# CheckLoad resource-loader bounds: actual-source guard-page regressions for
# find_rsrc_data, every patch's extent and the logical handle size.
.PHONY: check-rsrc-search check-rsrc-patch-bounds
check-rsrc-search:
	python3 tests/check_rsrc_search_test.py

check-rsrc-patch-bounds:
	python3 tests/check_rsrc_patch_bounds_test.py

# The historical oracle needs the exact base commit in the local Git store.
.PHONY: check-wp3-stage3
check-wp3-stage3:
	python3 -B wp3-stage3/check.py
	python3 -B wp3-stage3/check_candidate.py
	python3 -B wp3-stage3/check_wiring.py
	python3 -B wp3-stage3/check_sustained_ext.py

# Named CheckLoad (.AFPTranslator): actual-source regression that a zero-length
# or prefix Pascal name does not match, so an unrelated DRVR stays unpatched.
.PHONY: check-named-resource-match
check-named-resource-match:
	python3 tests/check_named_resource_match_test.py

# SDL3 display bridge: actual-source regression that a row shorter than the
# visible width, or a RAM end at 4 GiB, cannot read past the checked extent.
.PHONY: check-display-bridge-geometry
check-display-bridge-geometry:
	python3 tests/check_display_bridge_geometry_test.py

# SDL3 guest display readers: actual-source regressions against a bounded RAM
# array; a truncated ColorTable, handle or PixMap at the RAM end is refused.
.PHONY: check-sdl3-clut-bounds check-sdl3-pixmap-bounds
check-sdl3-clut-bounds:
	python3 tests/check_sdl3_clut_bounds_test.py

check-sdl3-pixmap-bounds:
	python3 tests/check_sdl3_pixmap_bounds_test.py

# Serial driver open/close: actual-source regressions for SerialOpen allocation
# ordering and SerialClose joining workers before freeing dt_store.
.PHONY: check-serial-open-alloc
check-serial-open-alloc:
	python3 tests/check_serial_open_alloc_test.py

# Unix serial backend lifecycle: actual-source regressions for open unwind,
# ~XSERDPort worker shutdown, worker sem_wait error handling, close() fd 0,
# open_pty slave fd/pid, and non-hanging failed-open pty child reaping.
.PHONY: check-serial-unix-open
check-serial-unix-open:
	python3 tests/check_serial_unix_open_test.py

# 2026-12 fork-audit hardening: actual-source regressions for SDL3 wheel
# accumulation and SDL_Init polarity, rotl/rotr at shift 0 under UBSan,
# PrefsRemoveItem head unlink, .mp3 type, and open_rsrc O_CREAT mode.
.PHONY: check-host-hardening
check-host-hardening:
	python3 tests/check_host_hardening_test.py

# #2937: etherhelper framed packet reader bounds, error return, and stream latch.
test_etherhelper_read_packet: tests/test_etherhelper_read_packet.cpp ../include/etherhelper_packet.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -Wextra -Werror -o $@ tests/test_etherhelper_read_packet.cpp

# #2938: CheckLoad XLATE staging deferred hybrid publication and guest ROM-range identity.
test_checkload_xlate_staging: tests/test_checkload_xlate_staging.cpp ../include/checkload_xlate_staging.h ../include/vm_hybrid_install.h ../ptch420_vm_off.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -Wextra -Werror -o $@ tests/test_checkload_xlate_staging.cpp

# #3239: Default-off AltiVec JIT->interpreter fallback per-form census.
test_ns_altivec_fallback_census: tests/test_ns_altivec_fallback_census.cpp ../include/ns_altivec_fallback_census.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -Wall -Wextra -Werror -o $@ tests/test_ns_altivec_fallback_census.cpp

# #2851: New Classic host-side AltiVec context save/restore state.
test_pk_vec_state: tests/test_pk_vec_state.cpp ../include/pk_vec_state.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -Wall -Wextra -Werror -o $@ tests/test_pk_vec_state.cpp

# #3736: New Classic pure packed device-tree builder/serializer and diagnostics.
test_pk_device_tree: tests/test_pk_device_tree.cpp pk_device_tree.cpp pk_device_tree.h ../include/ether_ndrv_patch.h ../EthernetDriverFull.i
	$(call link_with_deps,-Wall -Wextra -Werror,tests/test_pk_device_tree.cpp pk_device_tree.cpp)

test_pk_diagnostics: tests/test_pk_diagnostics.cpp pk_diagnostics.cpp pk_diagnostics.h ../include/pk_vec_state.h
	$(call link_with_deps,-Wall -Wextra -Werror,tests/test_pk_diagnostics.cpp pk_diagnostics.cpp)

# #3492: Single-page execute_load_string / execute_store_string fast-path equivalence & mutation checks.
.PHONY: check-string-fastpath
check-string-fastpath:
	python3 tests/check_string_fastpath_test.py

# #3541: Enforce explicit subprocess.run timeouts across machine Python test runners.
.PHONY: check-machine-py-timeouts
check-machine-py-timeouts:
	python3 tests/check_machine_py_timeouts_test.py

# Capture-only pointer provenance shares the actual TLS definition across TUs.
test_native_pointer_trace: tests/test_native_pointer_trace.cpp host_ext_input.cpp ../include/native_pointer_trace.h ../include/host_ext_input.hpp
	$(call link_with_deps,-pthread,tests/test_native_pointer_trace.cpp host_ext_input.cpp)

# Whole-machine VM snapshot bundle format, TLV container, disk binding, and CoW dual-alias proof.
test_vm_snapshot: tests/test_vm_snapshot.cpp vm_snapshot.cpp newworld_machine.cpp \
                  virt_clock.cpp guest_clock.cpp event_sched.cpp adb_stub.cpp \
                  dev_scc8530.cpp dev_via6522.cpp dev_cuda.cpp dev_pmu.cpp dev_keylargo_gpio.cpp host_battery.cpp \
                  dev_openpic.cpp dev_ata.cpp dev_atapi.cpp dev_dbdma.cpp dev_awacs.cpp \
                  dev_usb_ohci.cpp usb_mass_storage.cpp dev_display.cpp \
                  dev_gmac.cpp dev_pci_config.cpp dev_ati_rage128_probe.cpp \
                  mmio_bus.cpp machine_profile.cpp \
                  ../include/vm_snapshot.h ../include/device_state_codec.h ../include/newworld_machine.h ../include/dev_ata.h ../include/dev_awacs.h
	$(call link_with_deps,-pthread,tests/test_vm_snapshot.cpp vm_snapshot.cpp newworld_machine.cpp virt_clock.cpp guest_clock.cpp event_sched.cpp adb_stub.cpp dev_scc8530.cpp dev_via6522.cpp dev_cuda.cpp dev_pmu.cpp dev_keylargo_gpio.cpp host_battery.cpp dev_openpic.cpp dev_ata.cpp dev_atapi.cpp dev_dbdma.cpp dev_awacs.cpp dev_usb_ohci.cpp usb_mass_storage.cpp dev_display.cpp dev_gmac.cpp dev_pci_config.cpp dev_ati_rage128_probe.cpp mmio_bus.cpp machine_profile.cpp)

test_ram_cow_alias: tests/test_ram_cow_alias.cpp
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -Wall -Wextra -Werror -o $@ tests/test_ram_cow_alias.cpp

test_cpu_mmu_snapshot: tests/test_cpu_mmu_snapshot.cpp paged_mmu.cpp paged_mmu_live.cpp guest_tlb.cpp exc_core.cpp \
                       ../include/cpu_mmu_snapshot.h ../include/paged_mmu.h ../include/paged_mmu_live.h \
                       ../include/guest_tlb.h ../include/exc_core.h ../include/vm_shadow_map.h
	$(call link_with_deps,-Wall -Wextra -Werror,tests/test_cpu_mmu_snapshot.cpp paged_mmu.cpp paged_mmu_live.cpp guest_tlb.cpp exc_core.cpp)

test_cpu_pace: tests/test_cpu_pace.cpp ../include/cpu_pace.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -Wall -Wextra -Werror -o $@ tests/test_cpu_pace.cpp

test_classic_watch: tests/test_classic_watch.cpp ../include/classic_watch.h
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -Wall -Wextra -Werror -o $@ tests/test_classic_watch.cpp

-include $(wildcard *.d)
