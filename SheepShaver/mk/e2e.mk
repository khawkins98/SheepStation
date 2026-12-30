# Standalone, live, variation, benchmark, Rage128Ps, WebView, SheepStation e2e targets,
# and hardware-display game lifecycle gates.
# Included from SheepShaver/Makefile after SILICONSHEEP_DIR, NS_E2E_ADMIT,
# NS_E2E_ADMIT_EXCLUSIVE, NATIVE_NVRAM, NVRAM_CREATOR_BUILD, and NS_NVRAM_CREATOR_PREREQ.

.PHONY: e2e-newworld e2e-newclassic-smoke \
	e2e-audio-922 e2e-sound-panel-922 e2e-simpletext-922 e2e-clipboard-922 \
	e2e-net-fetch-922 e2e-net-vde-922 e2e-sheepssl-922 e2e-newworld-coherent-vmon e2e-ati-video \
	e2e-ati-pixel-witness e2e-host-opengl-pixel e2e-isa-conformance e2e-quake3-demo bench-quake3-demo \
	e2e-rage128ps-metal-aa e2e-rage128ps-metal-ab e2e-rage128ps-defer-aa \
	e2e-rage128ps-defer-ab e2e-rage128ps-defer-busy-aa e2e-rage128ps-defer-busy-ab \
	e2e-rage128ps-async-busy-aa e2e-rage128ps-async-busy-ab \
	e2e-rage128ps-chain-busy-aa e2e-rage128ps-chain-busy-ab \
	game-lifecycle-gate sacrifice-lifecycle-gate sacrifice-fatal-frontier-gate \
	e2e-newworld-workload e2e-newworld-workload-ab e2e-newworld-photoshop \
	e2e-newworld-photoshop-vmoff e2e-newworld-photoshop-aa e2e-newworld-photoshop-ab \
	e2e-newworld-photoshop-work-ab \
	e2e-newworld-appleworks e2e-newworld-appleworks-aa e2e-newworld-appleworks-ab \
	e2e-newworld-appleworks-work-ab \
	e2e-newworld-bench e2e-newworld-bench-ab e2e-newworld-bench-profile \
	e2e-newworld-jit-profile e2e-newworld-work-ab e2e-newworld-restart e2e-newworld-persistence \
	e2e-newworld-native-install e2e-installed-target e2e-hilite-persistence e2e-mcp-live \
	e2e-siliconsheep-native-install e2e-siliconsheep-install e2e-installer-canary \
	e2e-webview-variations e2e-webview-standard-resize e2e-webview-ati-resize \
	e2e-webview-ati-settings e2e-webview-host-3d-policy e2e-webview-install-completion \
	e2e-webview-launch-recovery e2e-webview-shutdown-stall \
	e2e-webview-console-optical e2e-webview-console-exchange e2e-webview-console-routing \
	e2e-webview-console-settings e2e-webview-console-performance \
	e2e-siliconsheep-webview e2e-siliconsheep-import e2e-siliconsheep-optical \
	e2e-software-stage e2e-siliconsheep-shared-folder e2e-siliconsheep-exchange-disk \
	e2e-siliconsheep-removable-import e2e-siliconsheep-combined-compat \
	e2e-pram-roundtrip e2e-finder-open e2e-uidump-live e2e-uidump-live-items \
	e2e-modifier-fidelity e2e-layout-fidelity e2e-guest-layout-fidelity \
	e2e-bench e2e-workload e2e-disk-repair e2e-hle-disk e2e-writable-volumes

# auto: native NVRAM only for a functional run of a *-v0228 profile (run_newworld.resolve_native_mode).
e2e-newworld: build-ss e2e/.venv/.installed $(NS_NVRAM_CREATOR_PREREQ)
	cd e2e && $(if $(E2E_NEWWORLD_ARGS),,$(NS_E2E_ADMIT)) .venv/bin/python run_newworld.py --runs $(if $(RUNS),$(RUNS),1) --native-nvram $(if $(filter off,$(NATIVE_NVRAM)),off,auto) $(E2E_NEWWORLD_ARGS)

# #3736: opt-in, non-gating New Classic smoke check on universal 9.2.2 ISO (v02.28).
e2e-newclassic-smoke: build-ss e2e/.venv/.installed
	cd e2e && $(NS_E2E_ADMIT) .venv/bin/python run_newworld.py --profile newclassic-iso-922 --runs 1 --native-nvram off

# #2087: the supported 9.2.2 arm's audio-out check. The `make e2e` lifecycle with sound on, the
# SDL disk driver capturing the host PCM (the speakers stay silent), the [AUDIO-OUT] receipt
# armed, and NS_QUIET_SHUTDOWN=0 so the guest's Shut Down alert sound is not muted. PASS needs
# the receipt and the captured PCM to agree; a missing receipt, device or stimulus is UNMEASURED.
e2e-audio-922: build-ss e2e/.venv/.installed $(NS_NVRAM_CREATOR_PREREQ)
	cd e2e && $(NS_E2E_ADMIT) .venv/bin/python run_audio_922.py --native-nvram $(NATIVE_NVRAM) $(E2E_AUDIO_922_ARGS)

# #2087: guest sound from a control panel (not the Shut Down alert) and a second app lifecycle.
# Both clone the productivity disk and follow the default guest VM policy (#3451) on the
# supported 9.2.2 profile. Shared admission lets the slot wrapper allocate separate run
# directories and VNC ports (#3227).
e2e-sound-panel-922: build-ss e2e/.venv/.installed $(NS_NVRAM_CREATOR_PREREQ)
	cd e2e && $(NS_E2E_ADMIT) .venv/bin/python run_apps_922.py sound-panel --native-nvram $(NATIVE_NVRAM) $(E2E_APPS_922_ARGS)

e2e-simpletext-922: build-ss e2e/.venv/.installed $(NS_NVRAM_CREATOR_PREREQ)
	cd e2e && $(NS_E2E_ADMIT) .venv/bin/python run_apps_922.py simpletext --native-nvram $(NATIVE_NVRAM) $(E2E_APPS_922_ARGS)

# #3741 (opt-in, not part of `make e2e`): host clipboard sharing ON, a styled (RTF) host copy
# pasted into SimpleText, saved and read back. It uses a private named pasteboard
# (NS_CLIPBOARD_PASTEBOARD_NAME) and never touches the host's general pasteboard.
e2e-clipboard-922: build-ss e2e/.venv/.installed $(NS_NVRAM_CREATOR_PREREQ)
	cd e2e && $(NS_E2E_ADMIT) .venv/bin/python run_apps_922.py clipboard --native-nvram $(NATIVE_NVRAM) $(E2E_APPS_922_ARGS)

# Installed media is user-supplied; the lane clones it before booting.
e2e-net-fetch-922: build-ss e2e/.venv/.installed $(NS_NVRAM_CREATOR_PREREQ)
	cd e2e && $(NS_E2E_ADMIT) .venv/bin/python run_net_fetch_922.py $(if $(SYSTEM),--system "$(SYSTEM)",) --native-nvram $(NATIVE_NVRAM) $(E2E_NET_FETCH_ARGS)

# #3580 One private clone and switch. Check availability before invoking the build.
e2e-net-vde-922:
	@test -n "$(SYSTEM)" && test -f "$(SYSTEM)" || { echo "E2E-NET-VDE-922: UNMEASURED supply SYSTEM=<owned installed 9.2.2 image>"; exit 3; }
	@command -v vde_switch >/dev/null || { echo "E2E-NET-VDE-922: UNMEASURED vde_switch is absent"; exit 3; }
	$(MAKE) build-ss e2e/.venv/.installed
	cd e2e && $(NS_E2E_ADMIT) .venv/bin/python -u run_net_vde_922.py --system "$(abspath $(SYSTEM))" $(E2E_NET_VDE_ARGS)

# #3757 SheepSSL qualification (opt-in, not in `make e2e`): one boot, one browser, one bridge
# setting, on a private disk-apps-922 clone with native NVRAM off. Needs an emulator configured
# --with-sheepssl (otherwise every bridge arm is UNMEASURED). Pass E2E_SHEEPSSL_ARGS, e.g.
# "--browser ie5" or "--bridge off". The window follows NS_E2E_HIDE_WINDOW like every lane.
e2e-sheepssl-922: build-ss e2e/.venv/.installed
	cd e2e && $(NS_E2E_ADMIT) .venv/bin/python -u run_sheepssl_922.py $(if $(SYSTEM),--system "$(abspath $(SYSTEM))",) $(E2E_SHEEPSSL_ARGS)

# #2871 Stage 4 (opt-in, default-OFF research lane): Coherent Memory VM-on lifecycle on
# Mac OS 9.2.2 (v02.28) -- interactive Memory Control Panel ON/OFF toggle, guest Restart,
# VM Storage persistence, File Mapping / VM Gestalt, and clean Shut Down on a private clone.
# Uses shared boot admission (`ns-boot-lock.sh shared`) and never mutates SYSTEM.
# Native NVRAM on by default (#3422 A): one private device covers all four legs, including
# both same-PID Restarts and leg-4 relaunch; NATIVE_NVRAM=off keeps the earlier wire-off launch unchanged.
e2e-newworld-coherent-vmon: build-ss e2e/.venv/.installed $(NS_NVRAM_CREATOR_PREREQ)
	cd e2e && $(NS_E2E_ADMIT) .venv/bin/python -u run_newworld_virtual_memory.py --coherent-vmon-lifecycle --no-admit --native-nvram $(NATIVE_NVRAM) $(if $(SYSTEM),--source "$(abspath $(SYSTEM))",) $(E2E_COHERENT_VMON_ARGS)

# auto: native NVRAM for the *-v0228 product ATI profile (sse2e.native_nvram.resolve_for_profile).
e2e-ati-video: build-ss e2e/.venv/.installed $(NS_NVRAM_CREATOR_PREREQ)
	cd e2e && $(NS_E2E_ADMIT) .venv/bin/python run_ati_video.py $(if $(SYSTEM),--system $(SYSTEM),) --native-nvram $(if $(filter off,$(NATIVE_NVRAM)),off,auto)

# In-guest OS 9 RAVE/OpenGL pixel-witness gate (Wave 2B).
e2e-ati-pixel-witness: build-ss guest-testbench e2e/.venv/.installed $(NS_NVRAM_CREATOR_PREREQ)
	cd e2e && $(NS_E2E_ADMIT) .venv/bin/python run_ati_pixel_witness.py $(if $(SYSTEM),--system "$(abspath $(SYSTEM))",) --native-nvram $(if $(filter off,$(NATIVE_NVRAM)),off,auto) $(E2E_ATI_PIXEL_WITNESS_ARGS)

# Uses a prepared hosted OpenGL disk and the optional Retro68 probe.
e2e-host-opengl-pixel: build-ss e2e/.venv/.installed
	cd e2e && $(NS_E2E_ADMIT) .venv/bin/python -u run_host_opengl_pixel.py --system "$(if $(SYSTEM),$(abspath $(SYSTEM)))" $(E2E_HOST_OPENGL_ARGS)

# Quake III demo lives on the unified 9.2.2 reference disk (disk-ref-922) by default;
# pass SYSTEM=<path> to override. Every launch clones it again.
e2e-quake3-demo bench-quake3-demo: build-ss e2e/.venv/.installed $(NS_NVRAM_CREATOR_PREREQ)
	cd e2e && $(if $(filter bench-quake3-demo,$@),$(NS_E2E_ADMIT_EXCLUSIVE),$(NS_E2E_ADMIT)) .venv/bin/python -u run_quake3_demo.py $(if $(SYSTEM),--system "$(abspath $(SYSTEM))",) --native-nvram $(if $(filter off,$(NATIVE_NVRAM)),off,on) $(if $(filter bench-quake3-demo,$@),--benchmark --runs $(or $(RUNS),3),) $(E2E_QUAKE3_ARGS)

# In-guest 9.2.2 PEF ISA conformance capsule (JIT vs NS_JIT_INTERP_RANGE, Wave 3 WB-7).
e2e-isa-conformance: build-ss guest-testbench e2e/.venv/.installed $(NS_NVRAM_CREATOR_PREREQ)
	cd e2e && $(NS_E2E_ADMIT) .venv/bin/python run_isa_conformance.py $(if $(SYSTEM),--system "$(abspath $(SYSTEM))",) --native-nvram $(if $(filter off,$(NATIVE_NVRAM)),off,auto) $(E2E_ISA_CONFORMANCE_ARGS)

e2e-rage128ps-metal-aa: build-ss e2e/.venv/.installed
	cd e2e && .venv/bin/python run_rage128ps_metal_ab.py \
		--runs-per-arm $(if $(RUNS),$(RUNS),3) --aa-calibration

e2e-rage128ps-metal-ab: build-ss e2e/.venv/.installed
	cd e2e && .venv/bin/python run_rage128ps_metal_ab.py \
		--runs-per-arm $(if $(RUNS),$(RUNS),3) \
		--baseline-summary '$(abspath $(BASELINE_SUMMARY))'

e2e-rage128ps-defer-aa: build-ss e2e/.venv/.installed
	cd e2e && .venv/bin/python run_rage128ps_metal_ab.py \
		--treatment defer --runs-per-arm $(if $(RUNS),$(RUNS),3) \
		--aa-calibration

e2e-rage128ps-defer-ab: build-ss e2e/.venv/.installed
	cd e2e && .venv/bin/python run_rage128ps_metal_ab.py \
		--treatment defer --runs-per-arm $(if $(RUNS),$(RUNS),3) \
		--baseline-summary '$(abspath $(BASELINE_SUMMARY))'

e2e-rage128ps-defer-busy-aa: build-ss e2e/.venv/.installed
	cd e2e && .venv/bin/python run_rage128ps_metal_ab.py \
		--treatment defer --busy-host --runs-per-arm $(if $(RUNS),$(RUNS),3) \
		--aa-calibration

e2e-rage128ps-defer-busy-ab: build-ss e2e/.venv/.installed
	cd e2e && .venv/bin/python run_rage128ps_metal_ab.py \
		--treatment defer --busy-host --runs-per-arm $(if $(RUNS),$(RUNS),3) \
		--baseline-summary '$(abspath $(BASELINE_SUMMARY))'

e2e-rage128ps-async-busy-aa: build-ss e2e/.venv/.installed
	cd e2e && .venv/bin/python run_rage128ps_metal_ab.py \
		--treatment async --busy-host --runs-per-arm $(if $(RUNS),$(RUNS),3) \
		--aa-calibration

e2e-rage128ps-async-busy-ab: build-ss e2e/.venv/.installed
	cd e2e && .venv/bin/python run_rage128ps_metal_ab.py \
		--treatment async --busy-host --runs-per-arm $(if $(RUNS),$(RUNS),3) \
		--baseline-summary '$(abspath $(BASELINE_SUMMARY))'

e2e-rage128ps-chain-busy-aa: build-ss e2e/.venv/.installed
	cd e2e && .venv/bin/python run_rage128ps_metal_ab.py \
		--treatment chain --busy-host --runs-per-arm $(if $(RUNS),$(RUNS),3) \
		--aa-calibration --calibration-chain 1

e2e-rage128ps-chain-busy-ab: build-ss e2e/.venv/.installed
	cd e2e && .venv/bin/python run_rage128ps_metal_ab.py \
		--treatment chain --busy-host --runs-per-arm $(if $(RUNS),$(RUNS),3) \
		--baseline-summary '$(abspath $(BASELINE_SUMMARY))'

e2e-newworld-workload: build-ss e2e/.venv/.installed
	cd e2e && NS_E2E_WORKLOAD_RUNS=$(if $(RUNS),$(RUNS),1) \
		NS_E2E_HOST_SAMPLE_SECONDS=$(if $(HOST_SAMPLE_SECONDS),$(HOST_SAMPLE_SECONDS),0) \
		.venv/bin/python run_newworld_workload.py $(if $(WORKLOAD),$(WORKLOAD),pinball-smoke)

# Use the supported v02.28 product profile and the runner's Coherent VM-on
# witnesses. Take shared admission before the runner creates the private disk
# and NVRAM device. The VM-off smoke and timing targets keep their own recipes.
e2e-newworld-photoshop: build-ss e2e/.venv/.installed $(NS_NVRAM_CREATOR_PREREQ)
	cd e2e && $(NS_E2E_ADMIT) .venv/bin/python run_photoshop_smoke.py --coherent-vmon --native-nvram $(NATIVE_NVRAM)

e2e-newworld-photoshop-vmoff: build-ss e2e/.venv/.installed
	cd e2e && NS_E2E_PHOTOSHOP_VMON=0 .venv/bin/python run_photoshop_smoke.py

e2e-newworld-appleworks: build-ss e2e/.venv/.installed
	cd e2e && $(NS_E2E_ADMIT) .venv/bin/python run_appleworks_smoke.py --shared-slot

e2e-newworld-appleworks-aa: build-ss e2e/.venv/.installed
	cd e2e && NS_E2E_AA=1 NS_E2E_AB_ENV=NS_E2E_CALIBRATION_CONTROL \
		NS_E2E_AB_A=__UNSET__ NS_E2E_AB_B=__UNSET__ \
		NS_E2E_EXPERIMENT_ID='$(EXPERIMENT_ID)' \
		NS_E2E_APPLEWORKS_RUNS=$(if $(RUNS),$(RUNS),3) \
		.venv/bin/python run_appleworks_ab.py

e2e-newworld-appleworks-ab: build-ss e2e/.venv/.installed
ifeq ($(WORK_AB),1)
	cd e2e && NS_E2E_WORK_AB=1 NS_E2E_AB_ENV='$(AB_ENV)' NS_E2E_AB_A='$(AB_A)' \
		NS_E2E_AB_B='$(AB_B)' NS_E2E_EXPERIMENT_ID='$(EXPERIMENT_ID)' \
		NS_E2E_APPLEWORKS_RUNS=$(if $(RUNS),$(RUNS),3) \
		$(NS_E2E_ADMIT) .venv/bin/python run_appleworks_ab.py
else
	cd e2e && NS_E2E_AB_ENV='$(AB_ENV)' NS_E2E_AB_A='$(AB_A)' \
		NS_E2E_AB_B='$(AB_B)' NS_E2E_EXPERIMENT_ID='$(EXPERIMENT_ID)' \
		NS_E2E_APPLEWORKS_RUNS=$(if $(RUNS),$(RUNS),3) \
		.venv/bin/python run_appleworks_ab.py
endif

e2e-newworld-appleworks-work-ab: build-ss e2e/.venv/.installed
	cd e2e && NS_E2E_WORK_AB=1 NS_E2E_AB_ENV='$(AB_ENV)' NS_E2E_AB_A='$(AB_A)' \
		NS_E2E_AB_B='$(AB_B)' NS_E2E_EXPERIMENT_ID='$(EXPERIMENT_ID)' \
		NS_E2E_APPLEWORKS_RUNS=$(if $(RUNS),$(RUNS),3) \
		$(NS_E2E_ADMIT) .venv/bin/python run_appleworks_ab.py

e2e-newworld-photoshop-ab: build-ss e2e/.venv/.installed
ifeq ($(WORK_AB),1)
	cd e2e && NS_E2E_WORK_AB=1 NS_E2E_AB_ENV='$(AB_ENV)' NS_E2E_AB_A='$(AB_A)' \
		NS_E2E_AB_B='$(AB_B)' NS_E2E_EXPERIMENT_ID='$(EXPERIMENT_ID)' \
		NS_E2E_PHOTOSHOP_RUNS=$(if $(RUNS),$(RUNS),3) \
		$(NS_E2E_ADMIT) .venv/bin/python run_photoshop_ab.py
else
	cd e2e && NS_E2E_AB_ENV='$(AB_ENV)' NS_E2E_AB_A='$(AB_A)' \
		NS_E2E_AB_B='$(AB_B)' NS_E2E_EXPERIMENT_ID='$(EXPERIMENT_ID)' \
		NS_E2E_PHOTOSHOP_RUNS=$(if $(RUNS),$(RUNS),3) \
		.venv/bin/python run_photoshop_ab.py
endif

e2e-newworld-photoshop-work-ab: build-ss e2e/.venv/.installed
	cd e2e && NS_E2E_WORK_AB=1 NS_E2E_AB_ENV='$(AB_ENV)' NS_E2E_AB_A='$(AB_A)' \
		NS_E2E_AB_B='$(AB_B)' NS_E2E_EXPERIMENT_ID='$(EXPERIMENT_ID)' \
		NS_E2E_PHOTOSHOP_RUNS=$(if $(RUNS),$(RUNS),3) \
		$(NS_E2E_ADMIT) .venv/bin/python run_photoshop_ab.py

e2e-newworld-photoshop-aa: build-ss e2e/.venv/.installed
	cd e2e && NS_E2E_AA=1 NS_E2E_AB_ENV=NS_E2E_CALIBRATION_CONTROL \
		NS_E2E_AB_A=__UNSET__ NS_E2E_AB_B=__UNSET__ \
		NS_E2E_EXPERIMENT_ID='$(EXPERIMENT_ID)' \
		NS_E2E_PHOTOSHOP_RUNS=$(if $(RUNS),$(RUNS),3) \
		.venv/bin/python run_photoshop_ab.py

e2e-newworld-workload-ab: build-ss e2e/.venv/.installed
	cd e2e && NS_E2E_WORKLOAD_AB=1 NS_E2E_AB_ENV='$(AB_ENV)' \
		NS_E2E_AB_A='$(AB_A)' NS_E2E_AB_B='$(AB_B)' \
		NS_E2E_EXPERIMENT_ID='$(EXPERIMENT_ID)' \
		NS_E2E_WORKLOAD_RUNS=$(if $(RUNS),$(RUNS),3) \
		NS_E2E_HOST_SAMPLE_SECONDS=$(if $(HOST_SAMPLE_SECONDS),$(HOST_SAMPLE_SECONDS),0) \
		.venv/bin/python run_newworld_workload.py $(if $(WORKLOAD),$(WORKLOAD),pinball-smoke)

e2e-newworld-bench: build-ss e2e/.venv/.installed
	cd e2e && NS_E2E_RUNS=$(if $(RUNS),$(RUNS),1) $(NS_E2E_ADMIT_EXCLUSIVE) .venv/bin/python run_newworld_benchmark.py

e2e-newworld-bench-ab: build-ss e2e/.venv/.installed
	cd e2e && NS_E2E_AB=1 NS_E2E_AB_ENV='$(AB_ENV)' NS_E2E_AB_A='$(AB_A)' \
		NS_E2E_AB_B='$(AB_B)' NS_E2E_EXPERIMENT_ID='$(EXPERIMENT_ID)' \
		NS_E2E_RUNS=$(if $(RUNS),$(RUNS),3) $(NS_E2E_ADMIT_EXCLUSIVE) .venv/bin/python run_newworld_benchmark.py

e2e-newworld-bench-profile: build-ss e2e/.venv/.installed
	cd e2e && NS_E2E_PHASE_PROFILE=1 \
		NS_E2E_HOST_SAMPLE_SECONDS=$(if $(HOST_SAMPLE_SECONDS),$(HOST_SAMPLE_SECONDS),0) \
		$(NS_E2E_ADMIT_EXCLUSIVE) .venv/bin/python run_newworld_benchmark.py

# #911 observer-cost protocol. Build explicitly before invoking this target:
# compiling as a Make prerequisite would happen before the Python runner owns
# the machine-wide lease and could perturb another contributor's active batch.
# The runner fails closed on a stale binary. OFF is genuine absence because
# NAME=0 would still arm presence-based observers and forge a control.
# Shared work-count A/B mode (WORK_AB=1 or e2e-newworld-work-ab) runs under
# $(NS_E2E_ADMIT) with NS_READY_CPU=1 and [JIT-FASTPATH] state=LIVE instead of
# --host-exclusive / HostExclusiveLease.
e2e-newworld-jit-profile:
ifeq ($(WORK_AB),1)
	cd e2e && $(NS_E2E_ADMIT) .venv/bin/python run_newworld.py \
		--profile $(if $(PROFILE),$(PROFILE),newworld-e2e-v0228) \
		--runs $(if $(RUNS),$(RUNS),3) \
		--ab-env '$(if $(AB_ENV),$(AB_ENV),NS_NO_CHAIN)' \
		$(if $(AB_A),--ab-off-value '$(AB_A)',) \
		$(if $(AB_B),--ab-on-value '$(AB_B)',) \
		--ab-kind observer-work
else
	cd e2e && .venv/bin/python run_newworld.py --profile newworld-e2e --runs 4 \
		--ab-env NS_JIT_PROFILE --ab-kind observer \
		--observer-campaign --host-exclusive
endif

e2e-newworld-work-ab: build-ss e2e/.venv/.installed
	cd e2e && $(NS_E2E_ADMIT) .venv/bin/python run_newworld.py \
		--profile $(if $(PROFILE),$(PROFILE),newworld-e2e-v0228) \
		--runs $(if $(RUNS),$(RUNS),3) \
		--ab-env '$(AB_ENV)' \
		$(if $(AB_A),--ab-off-value '$(AB_A)',) \
		$(if $(AB_B),--ab-on-value '$(AB_B)',) \
		--ab-kind observer-work

e2e-pram-roundtrip: build-ss e2e/.venv/.installed
	cd e2e && $(NS_E2E_ADMIT) .venv/bin/python run_pram_roundtrip.py

# Live gate for the Finder open-by-name primitive. Finder icons are not introspectable, so
# type-to-select + Command-O is the only handle -- this proves it CONVERGES on a genuinely
# closed window and fails loudly on a name that cannot exist. Read-only ISO medium.
e2e-finder-open: build-ss e2e/.venv/.installed
	cd e2e && $(NS_E2E_ADMIT) .venv/bin/python run_finder_open_smoke.py

# #1046 live gate (PRIMARY, green): read a REAL guest modal's default button as live/actionable and
# click it via the live-aware path (not a blind coordinate/Return) -- Speedometer's "choose a disk"
# dialog on the CI ROM 1.1 / Mac OS 9 mini-boot config. Captures the measured live fixture into
# the run's work dir; E2E_UIDUMP_LIVE_ARGS=--update-fixture replaces the committed
# tests/fixtures/uidump-live-choose-disk-dialog.json + .png (#2309). ~2-4 min; see
# run_uidump_live_speedometer.py's docstring and docs/UI-INTROSPECTION.md "Live item state".
e2e-uidump-live: build-ss e2e/.venv/.installed
	cd e2e && $(NS_E2E_ADMIT) .venv/bin/python run_uidump_live_speedometer.py $(E2E_UIDUMP_LIVE_ARGS)

# #1046 live gate (install-journey variant): the same proof on the REAL guest Setup Assistant quit
# alert (native-ATAPI 9.2.2 install journey), which additionally carries ParamText + a hidden item.
# Heavier and currently blocked at the installed-target boot (HFS+); tracked in #1156. Prefer
# `e2e-uidump-live` above for the fast, green live gate.
e2e-uidump-live-items: build-ss e2e/.venv/.installed
	cd e2e && $(NS_E2E_ADMIT) .venv/bin/python run_uidump_live_items.py

# #570 Gap B: right-hand Shift must reach the bus as its own Apple Extended Keyboard II
# code AND be honoured as Shift by the guest. Writable medium (creates/trashes one folder
# on a per-run pristine copy).
e2e-modifier-fidelity: build-ss e2e/.venv/.installed
	cd e2e && $(NS_E2E_ADMIT) .venv/bin/python run_modifier_fidelity.py

# #789: a physical key position must survive the RFB wire, so a non-US host
# layout stops deciding which Mac key the guest sees. Read-only w.r.t. the guest
# (no typing into any application) -- it reads the emulator's own input trace.
e2e-layout-fidelity: build-ss e2e/.venv/.installed
	cd e2e && $(NS_E2E_ADMIT) .venv/bin/python run_layout_fidelity.py

# #789 guest-consumer half: one German-style keysym/position is interpreted first
# by U.S. KCHR and then by guest-selected Swiss German. The gate also composes a
# real dead key and reads every result from the stopped per-run HFS clone.
e2e-guest-layout-fidelity: build-ss e2e/.venv/.installed
	cd e2e && $(NS_E2E_ADMIT) .venv/bin/python run_guest_layout_fidelity.py

e2e-newworld-persistence: build-ss e2e/.venv/.installed
	cd e2e && $(NS_E2E_ADMIT) .venv/bin/python run_newworld_persistence.py $(if $(KEEP_DISK),--keep-disk,)

# auto: a 9.2.2 run installs with v02.28 and native NVRAM, like the app's install path;
# NATIVE_NVRAM=off (or an explicit --rom v02.27) keeps the earlier v02.27 wire-off journey.
e2e-newworld-native-install: build-ss e2e/.venv/.installed $(NS_NVRAM_CREATOR_PREREQ)
	cd e2e && .venv/bin/python run_native_atapi_install.py --native-nvram $(if $(filter off,$(NATIVE_NVRAM)),off,auto) $(E2E_NATIVE_INSTALL_ARGS)

e2e-installed-target: build-ss e2e/.venv/.installed $(NS_NVRAM_CREATOR_PREREQ)
	@test -n "$(SYSTEM)" || { echo "usage: make e2e-installed-target SYSTEM=<installed 9.2.2 disk> [NATIVE_NVRAM=on|off] [E2E_INSTALLED_TARGET_ARGS=...]"; exit 2; }
	cd e2e && $(NS_E2E_ADMIT) .venv/bin/python run_installed_target_check.py --system "$(abspath $(SYSTEM))" --native-nvram $(NATIVE_NVRAM) $(E2E_INSTALLED_TARGET_ARGS)

# #2681 S4: highlight-colour persistence. Boots a private clone of SYSTEM with a private HOME
# shared by all launches, selects Highlight Color in Appearance (converging on the popup label
# and UIDUMP hiliteRGB), then same-PID Restart and a fresh launch, reading HiliteRGB
# each time. NS_E2E_ADMIT holds one shared boot token for the whole run, so --no-admit.
e2e-hilite-persistence: build-ss e2e/.venv/.installed $(NS_NVRAM_CREATOR_PREREQ)
	@test -n "$(SYSTEM)" || { echo "usage: make e2e-hilite-persistence SYSTEM=<installed 9.2.2 disk> [NATIVE_NVRAM=on|off] [E2E_HILITE_ARGS=...]"; exit 2; }
	cd e2e && $(NS_E2E_ADMIT) .venv/bin/python run_hilite_persistence.py --no-admit --system "$(abspath $(SYSTEM))" --native-nvram $(NATIVE_NVRAM) $(E2E_HILITE_ARGS)

# Builds what SheepStation/tools/mcp_guest.py needs: the emulator, the headless server and the bridge.
.PHONY: mcp-guest
mcp-guest: build-ss
	env -u CARGO_BUILD_TARGET cargo build --locked --bins --manifest-path ../SheepStation/core/Cargo.toml \
		--target-dir ../SheepStation/src-tauri/target

# #343: the MCP server drives a private clone of SYSTEM; UI snapshots, the boot log and the stopped
# disk decide the result. E2E_MCP_ARGS="--drop click" must FAIL.
e2e-mcp-live: mcp-guest e2e/.venv/.installed
	@test -n "$(SYSTEM)" || { echo "usage: make e2e-mcp-live SYSTEM=<installed 9.2.2 disk> [E2E_MCP_ARGS=...]"; exit 2; }
	cd e2e && $(NS_E2E_ADMIT) .venv/bin/python run_mcp_live_922.py --system "$(abspath $(SYSTEM))" $(E2E_MCP_ARGS)

e2e-siliconsheep-install e2e-siliconsheep-native-install: build-ss e2e/.venv/.installed
	cd ../SheepStation && pnpm build
	cd e2e && .venv/bin/python run_native_atapi_install.py --packaged $(E2E_NATIVE_INSTALL_ARGS)

e2e-installer-canary: build-ss e2e/.venv/.installed
	@test -n "$(INSTALLER_CANARY_SEED)" || { echo "usage: make $@ INSTALLER_CANARY_SEED=/path/to/preformatted.dsk"; exit 2; }
	cd ../SheepStation && pnpm build --bundles app
	bash tools/core/ns-boot-lock.sh exclusive --purpose "make $@ ($(CURDIR))" -- \
		e2e/.venv/bin/python -u e2e/run_installer_canary.py --seed "$(INSTALLER_CANARY_SEED)" $(INSTALLER_CANARY_ARGS)

# Focused packaged-WebView variations (#830). ati-settings is assets-free; the 12 guest phases
# create a disposable managed import from NS_E2E_NEWWORLD_IMPORT (install-completion and
# console-optical also resolve iso-922). None is silently added to the golden path: each extra
# boot is requested by name.
e2e-webview-variations:
	cd e2e && python3 run_webview_variation.py --list

e2e-webview-standard-resize: WEBVIEW_VARIATION_PHASE := standard-resize
e2e-webview-ati-resize: WEBVIEW_VARIATION_PHASE := ati-resize
e2e-webview-ati-settings: WEBVIEW_VARIATION_PHASE := ati-settings
e2e-webview-host-3d-policy: WEBVIEW_VARIATION_PHASE := host-3d-policy
e2e-webview-install-completion: WEBVIEW_VARIATION_PHASE := install-completion
e2e-webview-launch-recovery: WEBVIEW_VARIATION_PHASE := launch-recovery
# #3013: the stalled Shut Down notice. Needs NS_RTC_EPOCH (declared clock diagnostic) and
# NS_SHUTDOWN_STALL_EXPECT=stall|healthy exported, and an as-installed source whose weekly
# Software Update check fires (stall) or does not (healthy) at that pinned time.
e2e-webview-shutdown-stall: WEBVIEW_VARIATION_PHASE := shutdown-stall
e2e-webview-shutdown-stall: WEBVIEW_VARIATION_ARGS ?= --guest-su-schedule as-installed
e2e-webview-console-optical: WEBVIEW_VARIATION_PHASE := console-optical
e2e-webview-console-exchange: WEBVIEW_VARIATION_PHASE := console-exchange
e2e-webview-console-routing: WEBVIEW_VARIATION_PHASE := console-routing
e2e-webview-console-settings: WEBVIEW_VARIATION_PHASE := console-settings
e2e-webview-console-performance: WEBVIEW_VARIATION_PHASE := console-performance
e2e-webview-standard-resize e2e-webview-ati-resize e2e-webview-ati-settings e2e-webview-host-3d-policy e2e-webview-install-completion e2e-webview-launch-recovery e2e-webview-shutdown-stall e2e-webview-console-optical e2e-webview-console-exchange e2e-webview-console-routing e2e-webview-console-settings e2e-webview-console-performance: build-ss e2e/.venv/.installed
	cd ../SheepStation && pnpm build:ui-test:app
	cd e2e && $(if $(filter console-performance,$(WEBVIEW_VARIATION_PHASE)),$(NS_E2E_ADMIT_EXCLUSIVE),$(NS_E2E_ADMIT)) ../tools/core/ns-host-lease gui --purpose "$@" -- .venv/bin/python -u run_webview_variation.py --phase $(WEBVIEW_VARIATION_PHASE) $(WEBVIEW_VARIATION_ARGS)

e2e-siliconsheep-webview: build-ss e2e/.venv/.installed
	cd ../SheepStation && pnpm build:ui-test
	cd e2e && ../tools/core/ns-host-lease gui --purpose "$@" -- .venv/bin/python run_siliconsheep_webview.py $(E2E_SILICONSHEEP_WEBVIEW_ARGS)

e2e-siliconsheep-import: build-ss e2e/.venv/.installed
	cd ../SheepStation && pnpm build
	cd e2e && $(NS_E2E_ADMIT) .venv/bin/python run_siliconsheep_import.py $(E2E_SILICONSHEEP_IMPORT_ARGS)

# The native console owner can delegate optical commands only to a ui-test package.
e2e-siliconsheep-optical: build-ss e2e/.venv/.installed
	cd ../SheepStation && pnpm build:ui-test:app
	cd e2e && $(NS_E2E_ADMIT) .venv/bin/python run_siliconsheep_optical.py $(E2E_SILICONSHEEP_OPTICAL_ARGS)

e2e-software-stage: build-ss e2e/.venv/.installed
	cd ../SheepStation && pnpm build
	cd e2e && $(NS_E2E_ADMIT) .venv/bin/python run_software_stage.py $(E2E_SOFTWARE_STAGE_ARGS)

e2e-siliconsheep-shared-folder: build-ss e2e/.venv/.installed
	cd ../SheepStation && pnpm build
	cd e2e && $(NS_E2E_ADMIT) .venv/bin/python run_siliconsheep_shared_folder.py $(E2E_SILICONSHEEP_SHARED_FOLDER_ARGS)

e2e-siliconsheep-exchange-disk: build-ss e2e/.venv/.installed
	cd ../SheepStation && pnpm build
	cd e2e && $(NS_E2E_ADMIT) .venv/bin/python run_siliconsheep_exchange_disk.py $(E2E_SILICONSHEEP_EXCHANGE_DISK_ARGS)

e2e-siliconsheep-removable-import: build-ss e2e/.venv/.installed
	cd ../SheepStation && pnpm build
	cd e2e && $(NS_E2E_ADMIT) .venv/bin/python run_siliconsheep_exchange_disk.py --attachment imported $(E2E_SILICONSHEEP_REMOVABLE_IMPORT_ARGS)

# Legacy combined-disk compatibility acceptance (#475): builds the .app, creates an isolated VM
# library, drives a fresh 9.2.2 install over the native console and UIDump, swaps p6/p7 through the
# production Mark-as-Installed path, proves guest-visible runtime optical insert/eject, then proves
# target boot -> two same-PID Restarts -> shutdown.
e2e-siliconsheep-combined-compat: build-ss e2e/.venv/.installed
	cd ../SheepStation && pnpm build:ui-test:app
	cd e2e && $(NS_E2E_ADMIT) .venv/bin/python run_siliconsheep_install.py $(E2E_SILICONSHEEP_COMBINED_ARGS)

e2e-bench: build-ss e2e/.venv/.installed
	cd e2e && $(NS_E2E_ADMIT_EXCLUSIVE) .venv/bin/python run_benchmark.py

# Real-world-app workload: boot the workload disk + apps disk, launch a real app and time its
# render via screenshot/pHash, export a per-workload perf-history row. WL overrides the workload
# (default fractal-carbon). Needs a GUI session + the workload/apps disks (see e2e/README.md).
e2e-workload: build-ss e2e/.venv/.installed
	cd e2e && NS_INPUT_LOCKOUT=1 $(NS_E2E_ADMIT) .venv/bin/python run_workload.py $(WL)

# #840 in-emulator Disk First Aid auto-confirm gate. Needs a real emulator + GUI session
# (dirties a disk image and boots it), so it lives with the other e2e targets, not the
# offline tier.
e2e-disk-repair: build-ss e2e/.venv/.installed
	cd e2e && $(NS_E2E_ADMIT) .venv/bin/python run_disk_repair.py

# #1010 HLE .Disk gate. Two arms on the NewWorld native-display profile: flag OFF must be
# completely inert, flag ON must install the classic .Disk driver, mount a fixture volume,
# give it an icon, get a Desktop DB built on it, and leave ExtFS I/O working. Needs a real
# emulator + the heavy-finder assets, so it sits with the other e2e targets.
e2e-hle-disk: build-ss e2e/.venv/.installed
	cd e2e && $(NS_E2E_ADMIT) .venv/bin/python run_hle_disk.py $(E2E_HLE_DISK_ARGS)

# #1012 writable-volumes gate. ONE boot with a disc inserted: a second volume
# attaches over RPC after the driver is open, coexists with the disc, takes a
# host write through the unmount/re-present coherence window (verified
# STRUCTALLY, not by a directory listing), refuses the window with a file held
# open (boundary B1), and detaches. Needs a real emulator, the heavy-finder
# assets and an optical fixture.
e2e-writable-volumes: build-ss e2e/.venv/.installed
	cd e2e && $(if $(E2E_WRITABLE_VOLUMES_ARGS),,$(NS_E2E_ADMIT)) .venv/bin/python run_writable_volumes.py $(E2E_WRITABLE_VOLUMES_ARGS)

# Game lifecycle gate (#992): launch -> menu -> quit -> Finder -> relaunch.
# NOT offline. It needs a logged-in GUI session, the games disk, and the pinned
# Rage128Ps NDRV (provenance and dd recipe in
# docs/planning/newsheep/ASSETS-AND-TOOLING.md), so it is deliberately absent
# from test-all-offline.
# NS_M18_AUDIO_REFILL=1 explicitly asserts the now-default callback-backed pull
# chain and mirrors its real PCM to the host. This gate proves the fix without
# the silent passthrough escape hatch. Override the slot with NS_LIFECYCLE_SLOT=N.
# Runs from the REPO ROOT: the census script resolves the ROM/Trampoline assets
# relative to it, and invoking from SheepShaver/ fails late with the misleading
# "ERROR: Unsupported ROM type" instead of naming the missing asset.
game-lifecycle-gate:
	cd .. && NS_E2E_VNC_CALL_TIMEOUT=120 \
	NS_M18_RAGE128PS_3D_BACKEND=metal \
	NS_M18_AUDIO_REFILL=1 \
	NS_M18_AUDIO_CENSUS=1 \
	SheepShaver/e2e/.venv/bin/python3 SheepShaver/tools/diagnostics/ss-rage128ps-game-census.py deus-ex \
	  --slot $(or $(NS_LIFECYCLE_SLOT),5) --fast-iteration --hold-seconds 8 \
	  --close-game-before-shutdown --relaunch-after-quit \
	  --ready-timeout 240 --control-timeout-scale 6

# #1036 final product acceptance: prove the exact Ps-backed Sacrifice launch,
# return to Finder, and guest-authored shutdown as one fail-closed journey.
# Like game-lifecycle-gate, this is deliberately absent from offline suites and
# must run from the repository root so the pinned ROM/Trampoline assets resolve.
sacrifice-lifecycle-gate:
	cd .. && NS_E2E_VNC_CALL_TIMEOUT=120 \
	NS_M18_RAGE128PS_3D_BACKEND=metal \
	SheepShaver/e2e/.venv/bin/python3 SheepShaver/tools/diagnostics/ss-rage128ps-game-census.py sacrifice \
	  --slot $(or $(NS_LIFECYCLE_SLOT),5) --fast-iteration \
	  --require-sacrifice-lifecycle \
	  --repair-readiness-seconds $(or $(NS_SACRIFICE_REPAIR_READINESS_SECONDS),1200) \
	  --lifecycle-remaining-seconds $(or $(NS_SACRIFICE_REMAINING_SECONDS),1200) \
	  --control-timeout-scale 6

# #681 first post-boundary rung: authenticate the exact application-owned fatal,
# prove that it precedes 3D submission, archive clone-local file changes, and
# retain the same Finder-return/authentic-shutdown contract as the lifecycle gate.
sacrifice-fatal-frontier-gate:
	cd .. && NS_E2E_VNC_CALL_TIMEOUT=120 \
	NS_M18_RAGE128PS_3D_BACKEND=metal \
	SheepShaver/e2e/.venv/bin/python3 SheepShaver/tools/diagnostics/ss-rage128ps-game-census.py sacrifice \
	  --slot $(or $(NS_LIFECYCLE_SLOT),5) --fast-iteration \
	  --sacrifice-fatal-frontier \
	  --repair-readiness-seconds $(or $(NS_SACRIFICE_REPAIR_READINESS_SECONDS),1200) \
	  --lifecycle-remaining-seconds $(or $(NS_SACRIFICE_REMAINING_SECONDS),1200) \
	  --control-timeout-scale 6

e2e-newworld-restart: build-ss
	@cd e2e && $(NS_E2E_ADMIT) python3 run_newworld_restart.py --cycles=2
