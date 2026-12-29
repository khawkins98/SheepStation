# Host tool build, unit tests, and guest tooling disc targets.
# Included from SheepShaver/Makefile so changes stay out of the main emulator Makefile.

.PHONY: sheepssl-unit-test printer-unit-test guest-settings-unit-test guest-agent-unit-test host-service-unit-test host-shm-surface-unit-test hybrid-bridge-unit-test hybrid-worker hybrid-broker-unit-test hybrid-e2e-bridge-broker-unit-test webview-bridge-unit-test webview-helper webview-broker-unit-test guest-tools-disc guest-tools-launcher guest-testbench hosted-opengl-setup-disc \
	vde-reconnect-policy-test build-vde-guest-peer test-vde-reconnect test-vde-guest-recovery

# #3725: SheepSSL's pure parts (slirp hand-off decision, switch, CA route,
# DNS map) plus mutation controls and the slirp hook wiring. Offline, no TLS
# library; runs on default builds too.
sheepssl-unit-test:
	sh src/sheepssl/sheepssl-unit-test.sh

printer-unit-test:
	sh src/printer/printer-unit-test.sh

HOST_TEST_BIN_DIR ?= build/host-tests

guest-settings-unit-test:
	@mkdir -p $(HOST_TEST_BIN_DIR)
	$(CXX) -std=c++11 -pthread -Wall -Wextra -Werror -Isrc/include -o $(HOST_TEST_BIN_DIR)/guest_settings_bridge_test \
	    src/guest_settings_bridge.cpp src/guest_settings_bridge_test.cpp
	$(HOST_TEST_BIN_DIR)/guest_settings_bridge_test

guest-agent-unit-test:
	@mkdir -p $(HOST_TEST_BIN_DIR)
	$(CXX) -std=c++11 -pthread -Wall -Wextra -Werror -Isrc -Isrc/include -o $(HOST_TEST_BIN_DIR)/guest_agent_bridge_test \
	    src/guest_agent_bridge.cpp src/guest_agent_bridge_test.cpp
	$(HOST_TEST_BIN_DIR)/guest_agent_bridge_test

host-service-unit-test:
	@mkdir -p $(HOST_TEST_BIN_DIR)
	$(CXX) -std=c++17 -pthread -Wall -Wextra -Werror -Isrc -Isrc/include -o $(HOST_TEST_BIN_DIR)/host_service_test \
	    src/host_service.cpp src/host_service_test.cpp
	$(HOST_TEST_BIN_DIR)/host_service_test

host-shm-surface-unit-test:
	@mkdir -p $(HOST_TEST_BIN_DIR)
	$(CXX) -std=c++17 -O2 -pthread -Wall -Wextra -Werror -Isrc -Isrc/include -o $(HOST_TEST_BIN_DIR)/host_shm_surface_test \
	    src/host_shm_surface.cpp src/host_helper_supervisor.cpp src/host_shm_surface_test.cpp
	$(HOST_TEST_BIN_DIR)/host_shm_surface_test

hybrid-bridge-unit-test:
	@mkdir -p $(HOST_TEST_BIN_DIR)
	$(CXX) -std=c++17 -pthread -Wall -Wextra -Werror -Isrc -Isrc/include -o $(HOST_TEST_BIN_DIR)/hybrid_bridge_test \
	    src/host_service.cpp src/hybrid_bridge.cpp src/hybrid_bridge_test.cpp
	$(HOST_TEST_BIN_DIR)/hybrid_bridge_test

HYBRID_WORKER_DIR ?= build/hybrid
hybrid-worker:
	@mkdir -p $(HYBRID_WORKER_DIR)
	$(CXX) -std=c++17 -O2 -Wall -Wextra -Werror -Isrc/include \
	    -framework JavaScriptCore -o $(HYBRID_WORKER_DIR)/sheepstation-hybrid-worker src/hybrid_worker.cpp src/host_shm_surface.cpp
	cp src/hybrid_worker.sb $(HYBRID_WORKER_DIR)/hybrid_worker.sb
	codesign --force --sign - --options runtime --entitlements src/hybrid_worker.entitlements \
	    $(HYBRID_WORKER_DIR)/sheepstation-hybrid-worker

hybrid-broker-unit-test: hybrid-worker
	@mkdir -p $(HOST_TEST_BIN_DIR)
	$(CXX) -std=c++17 -O2 -pthread -Wall -Wextra -Werror -Isrc -Isrc/include -o $(HOST_TEST_BIN_DIR)/hybrid_broker_test \
	    -framework Security -framework CoreFoundation \
	    src/host_shm_surface.cpp src/host_helper_supervisor.cpp src/hybrid_approval.cpp src/hybrid_broker.cpp src/hybrid_broker_test.cpp
	NS_HYBRID_WORKER_BIN=$(abspath $(HYBRID_WORKER_DIR)/sheepstation-hybrid-worker) \
	    NS_HYBRID_WORKER_SB=$(abspath $(HYBRID_WORKER_DIR)/hybrid_worker.sb) \
	    $(HOST_TEST_BIN_DIR)/hybrid_broker_test

hybrid-e2e-bridge-broker-unit-test: hybrid-worker
	@mkdir -p $(HOST_TEST_BIN_DIR)
	$(CXX) -std=c++17 -O2 -pthread -Wall -Wextra -Werror -Isrc -Isrc/include -o $(HOST_TEST_BIN_DIR)/hybrid_e2e_bridge_broker_test \
	    -framework Security -framework CoreFoundation \
	    src/host_service.cpp src/hybrid_bridge.cpp src/host_shm_surface.cpp src/host_helper_supervisor.cpp src/hybrid_approval.cpp src/hybrid_broker.cpp src/hybrid_e2e_bridge_broker_test.cpp
	NS_HYBRID_WORKER_BIN=$(abspath $(HYBRID_WORKER_DIR)/sheepstation-hybrid-worker) \
	    NS_HYBRID_WORKER_SB=$(abspath $(HYBRID_WORKER_DIR)/hybrid_worker.sb) \
	    $(HOST_TEST_BIN_DIR)/hybrid_e2e_bridge_broker_test

webview-bridge-unit-test:
	@mkdir -p $(HOST_TEST_BIN_DIR)
	$(CXX) -std=c++17 -pthread -Wall -Wextra -Werror -Isrc -Isrc/include -o $(HOST_TEST_BIN_DIR)/webview_bridge_test \
	    src/host_service.cpp src/webview_bridge.cpp src/webview_bridge_test.cpp
	$(HOST_TEST_BIN_DIR)/webview_bridge_test

WEBVIEW_HELPER_DIR ?= build/webview
webview-helper:
	@mkdir -p $(WEBVIEW_HELPER_DIR)
	$(CXX) -std=c++17 -O2 -fobjc-arc -Wall -Wextra -Werror -Wno-deprecated-declarations -Isrc/include \
	    -framework AppKit -framework WebKit -framework CoreGraphics \
	    -o $(WEBVIEW_HELPER_DIR)/sheepstation-web-helper src/webview_helper.mm src/host_shm_surface.cpp
	codesign --force --sign - --options runtime --entitlements src/webview_helper.entitlements \
	    $(WEBVIEW_HELPER_DIR)/sheepstation-web-helper

webview-broker-unit-test: webview-helper
	@mkdir -p $(HOST_TEST_BIN_DIR)
	$(CXX) -std=c++17 -O2 -pthread -Wall -Wextra -Werror -Isrc -Isrc/include -o $(HOST_TEST_BIN_DIR)/webview_broker_test \
	    src/host_shm_surface.cpp src/host_helper_supervisor.cpp src/webview_broker.cpp src/webview_broker_test.cpp
	NS_WEBVIEW_HELPER_BIN=$(abspath $(WEBVIEW_HELPER_DIR)/sheepstation-web-helper) \
	    $(HOST_TEST_BIN_DIR)/webview_broker_test

# SheepStation Guest Tools disc (#3719): an APM-wrapped HFS CD image (hfsutils, never mounted) with
# the Install Certificate program and per-browser documents that open Navigator's and IE5's
# own accept-CA dialog, this host's
# SheepSSL CA and a Read Me. Built per host and never committed (build/ is ignored).
# GUEST_TOOLS_ARGS: --state-dir DIR | --ca DER | --without-ca (default: the bridge's CA).
GUEST_TOOLS_IMG ?= build/guest-tools/sheepstation-guest-tools.img
# The "Install Certificate" launcher (tools/guest-tools-launcher): a PowerPC Retro68 program,
# built by guest-tools-launcher in the Retro68 image pinned below (the same digest as
# tools/experimental/newworld-ram and guest-file-mapping-probe; needs Docker). The binary is
# never committed. guest-tools-disc includes it when it has been built, and says so otherwise.
GUEST_TOOLS_LAUNCHER_DIR ?= build/guest-tools/launcher
GUEST_TOOLS_LAUNCHER ?= $(GUEST_TOOLS_LAUNCHER_DIR)/InstallCertificate.bin
RETRO68_IMAGE ?= ghcr.io/autc04/retro68@sha256:e8b6cc8ac3c0cf26dcb299d5396cc7055c102b6bc46b67e2df960453af8ae92b
SHEEPRAZOR_OPENGL_SHA256 := b2feb15c5984ec4b29678de4f122bec3e92d0dde4841fd58fb0b1d8c35c925cf
define RESOLVE_SHEEPRAZOR_OPENGL_MACBINARY
gl_bin="$(SHEEPRAZOR_OPENGL_MACBINARY)"; \
if [ -z "$$gl_bin" ]; then \
	for cand in \
	    "$$NS_SHEEPRAZOR_OPENGL_MACBINARY" \
	    "$$HOME/Library/Caches/SheepStation/sheeprazor-0.2.2/SheepRazor OpenGL.bin" \
	    "/Users/Shared/macemu/workloads/sheeprazor-quake3.q7uCqC/release/SheepRazor-0.2.2-macOS-universal/Guest Extensions/SheepRazor OpenGL.bin"; do \
		if [ -n "$$cand" ] && [ -f "$$cand" ]; then gl_bin="$$cand"; break; fi; \
	done; \
fi; \
test -n "$$gl_bin" && test -f "$$gl_bin" || { echo "Set SHEEPRAZOR_OPENGL_MACBINARY to the v0.2.2 release's SheepRazor OpenGL.bin (sha256 $(SHEEPRAZOR_OPENGL_SHA256))" >&2; exit 1; }; \
test "$$(shasum -a 256 "$$gl_bin" | awk '{print $$1}')" = "$(SHEEPRAZOR_OPENGL_SHA256)" || { echo "SHEEPRAZOR_OPENGL_MACBINARY sha256 mismatch (expected $(SHEEPRAZOR_OPENGL_SHA256))" >&2; exit 1; }
endef

define STAMP_GUEST_TOOLS_NSGT_MACBINARY
python3 -c 'import importlib.util, pathlib, sys; \
spec = importlib.util.spec_from_file_location("gt", "tools/core/make-guest-tools-disc.py"); \
gt = importlib.util.module_from_spec(spec); spec.loader.exec_module(gt); \
[p.write_bytes((lambda d: (lambda h: bytes(h) + d[128:])((lambda h: (h.__setitem__(slice(69, 73), b"NSGT"), h.__setitem__(slice(122, 124), b"\x81\x81"), h.__setitem__(slice(124, 126), gt._macbinary_crc16(h[:124]).to_bytes(2, "big")), h)[-1])(bytearray(d[:128]))))(p.read_bytes())) for p in map(pathlib.Path, sys.argv[1:])]'
endef

# SheepStation-Apps builds some of the programs. The pinned bundle is checked before Docker starts
# (its icons go into the wizard) and again when its programs join the ones built here.
guest-tools-launcher:
	@$(RESOLVE_SHEEPRAZOR_OPENGL_MACBINARY); \
	guest_apps="$$(python3 tools/core/guest_apps.py path)" || exit 1; \
	mkdir -p "$(GUEST_TOOLS_LAUNCHER_DIR)"; \
	docker run --rm --platform linux/amd64 \
	    -v "$(CURDIR)/tools/guest-tools-launcher:/src:ro" \
	    -v "$(CURDIR)/tools/guest-tools-launcher:/guest-tools-launcher:ro" \
	    -v "$(CURDIR)/tools/guest-testbench:/testbench:ro" \
	    -v "$$guest_apps:/guest-apps:ro" \
	    -v "$$(realpath "$$gl_bin"):/release/OpenGL.bin:ro" \
	    -v "$(abspath $(GUEST_TOOLS_LAUNCHER_DIR)):/out" $(RETRO68_IMAGE) sh -lc \
	    'set -e; rm -rf /out/* && cmake -S /src -B /out -DCMAKE_BUILD_TYPE=Release \
	     -DCMAKE_TOOLCHAIN_FILE=/Retro68-build/toolchain/powerpc-apple-macos/cmake/retroppc.toolchain.cmake \
	     -DNS_GUEST_APPS_DIR=/guest-apps \
	     && cmake --build /out \
	     && cmake -S /testbench -B /tmp/gl-setup -DCMAKE_BUILD_TYPE=Release \
	        -DCMAKE_TOOLCHAIN_FILE=/Retro68-build/toolchain/powerpc-apple-macos/cmake/retroppc.toolchain.cmake \
	        -DSHEEPRAZOR_OPENGL_MACBINARY=/release/OpenGL.bin \
	     && cmake --build /tmp/gl-setup --target OpenGLSetupInstall_APPL OpenGLSetupRestore_APPL \
	     && cp /tmp/gl-setup/OpenGLSetupInstall.bin /tmp/gl-setup/OpenGLSetupRestore.bin /out/ \
	     && /Retro68-build/toolchain/bin/m68k-apple-macos-gcc -Os -m68020 -mpcrel -fno-builtin -ffreestanding -Wall -Wextra -Werror -c /src/hibernate-init/hibernate_init.c -o /out/hibernate_init.o \
	     && /Retro68-build/toolchain/bin/m68k-apple-macos-ld -T /src/hibernate-init/hibernate_init.ld /out/hibernate_init.o -o /out/hibernate_init.elf \
	     && test -z "$$(/Retro68-build/toolchain/bin/m68k-apple-macos-readelf -r /out/hibernate_init.elf | grep -E "R_68K_")" \
	     && /Retro68-build/toolchain/bin/m68k-apple-macos-objcopy -O binary /out/hibernate_init.elf /out/hibernate_init.code.bin \
	     && /Retro68-build/toolchain/bin/powerpc-apple-macos-gcc -Os -Wall -Wextra -Werror -nostartfiles -nodefaultlibs -Wl,-e,hibernate_patch_main /src/hibernate-init/hibernate_patch_ppc.c -lInterfaceLib -o /out/hibernate_patch.xcoff \
	     && /Retro68-build/toolchain/bin/MakePEF /out/hibernate_patch.xcoff -o /out/hibernate_patch.pef \
	     && (cd /out && /Retro68-build/toolchain/bin/Rez -I /Retro68-build/toolchain/m68k-apple-macos/RIncludes -I /out /src/hibernate-init/hibernate_init.r -o /out/HibernateExtension.bin -t INIT -c NSGT) \
	     && /Retro68-build/toolchain/bin/m68k-apple-macos-gcc -Os -m68020 -mpcrel -fno-builtin -ffreestanding -Wall -Wextra -Werror -c /src/webcam-vdig/webcam_init.c -o /out/webcam_init.o \
	     && /Retro68-build/toolchain/bin/m68k-apple-macos-ld -T /src/webcam-vdig/webcam_init.ld /out/webcam_init.o -o /out/webcam_init.elf \
	     && test -z "$$(/Retro68-build/toolchain/bin/m68k-apple-macos-readelf -r /out/webcam_init.elf | grep -E "R_68K_")" \
	     && /Retro68-build/toolchain/bin/m68k-apple-macos-objcopy -O binary /out/webcam_init.elf /out/webcam_init.code.bin \
	     && /Retro68-build/toolchain/bin/powerpc-apple-macos-gcc -Os -Wall -Wextra -Werror -nostartfiles -nodefaultlibs -Wl,-e,webcam_vdig_init_main /src/webcam-vdig/webcam_vdig_ppc.c -lInterfaceLib -o /out/webcam_vdig.xcoff \
	     && /Retro68-build/toolchain/bin/MakePEF /out/webcam_vdig.xcoff -o /out/webcam_vdig.pef \
	     && (cd /out && /Retro68-build/toolchain/bin/Rez -I /Retro68-build/toolchain/m68k-apple-macos/RIncludes -I /out /src/webcam-vdig/webcam_init.r -o /out/WebcamExtension.bin -t INIT -c NSGT) \
	     && /Retro68-build/toolchain/bin/m68k-apple-macos-gcc -Os -m68020 -mpcrel -fno-builtin -ffreestanding -Wall -Wextra -Werror -c /src/pointer-init/pointer_init.c -o /out/pointer_init.o \
	     && /Retro68-build/toolchain/bin/m68k-apple-macos-ld -T /src/pointer-init/pointer_init.ld /out/pointer_init.o -o /out/pointer_init.elf \
	     && test -z "$$(/Retro68-build/toolchain/bin/m68k-apple-macos-readelf -r /out/pointer_init.elf | grep -E "R_68K_")" \
	     && /Retro68-build/toolchain/bin/m68k-apple-macos-objcopy -O binary /out/pointer_init.elf /out/pointer_init.code.bin \
	     && /Retro68-build/toolchain/bin/powerpc-apple-macos-gcc -Os -Wall -Wextra -Werror -nostartfiles -nodefaultlibs -Wl,-e,pointer_patch_main /src/pointer-init/pointer_ppc.c -lInterfaceLib -o /out/pointer_patch.xcoff \
	     && /Retro68-build/toolchain/bin/MakePEF /out/pointer_patch.xcoff -o /out/pointer_patch.pef \
	     && (cd /out && /Retro68-build/toolchain/bin/Rez -I /Retro68-build/toolchain/m68k-apple-macos/RIncludes -I /out /src/pointer-init/pointer_init.r -o /out/PointerExtension.bin -t INIT -c NSGT)'
	$(STAMP_GUEST_TOOLS_NSGT_MACBINARY) \
	    "$(GUEST_TOOLS_LAUNCHER_DIR)/OpenGLSetupInstall.bin" \
	    "$(GUEST_TOOLS_LAUNCHER_DIR)/OpenGLSetupRestore.bin" \
	    "$(GUEST_TOOLS_LAUNCHER_DIR)/SetupAgent.bin"
	python3 tools/core/guest_apps.py stage "$(GUEST_TOOLS_LAUNCHER_DIR)"
	test -f "$(GUEST_TOOLS_LAUNCHER_DIR)/SetupGuestTools.bin"
	test -f "$(GUEST_TOOLS_LAUNCHER_DIR)/SheepStationDock.bin"
	test -f "$(GUEST_TOOLS_LAUNCHER_DIR)/SetupAgent.bin"
	test -f "$(GUEST_TOOLS_LAUNCHER_DIR)/SheepStationAgent.bin"
	test -f "$(GUEST_TOOLS_LAUNCHER_DIR)/SetupPointer.bin"
	test -f "$(GUEST_TOOLS_LAUNCHER_DIR)/PointerExtension.bin"
	test -f "$(GUEST_TOOLS_LAUNCHER_DIR)/OpenGLSetupInstall.bin"
	test -f "$(GUEST_TOOLS_LAUNCHER_DIR)/OpenGLSetupRestore.bin"
	shasum -a 256 "$(GUEST_TOOLS_LAUNCHER_DIR)"/*.bin
GUEST_TESTBENCH_DIR ?= build/guest-testbench
guest-testbench:
	@mkdir -p "$(GUEST_TESTBENCH_DIR)"; \
	gl_bin="$(SHEEPRAZOR_OPENGL_MACBINARY)"; \
	if [ -z "$$gl_bin" ]; then \
		for cand in \
		    "$$NS_SHEEPRAZOR_OPENGL_MACBINARY" \
		    "$$HOME/Library/Caches/SheepStation/sheeprazor-0.2.2/SheepRazor OpenGL.bin" \
		    "/Users/Shared/macemu/workloads/sheeprazor-quake3.q7uCqC/release/SheepRazor-0.2.2-macOS-universal/Guest Extensions/SheepRazor OpenGL.bin"; do \
			if [ -n "$$cand" ] && [ -f "$$cand" ]; then gl_bin="$$cand"; break; fi; \
		done; \
	fi; \
	gl_mount=""; gl_cmake=""; \
	if [ -n "$$gl_bin" ] && [ -f "$$gl_bin" ]; then \
		test "$$(shasum -a 256 "$$gl_bin" | awk '{print $$1}')" = "$(SHEEPRAZOR_OPENGL_SHA256)" || { echo "SHEEPRAZOR_OPENGL_MACBINARY sha256 mismatch (expected $(SHEEPRAZOR_OPENGL_SHA256))" >&2; exit 1; }; \
		gl_mount="-v $$(realpath "$$gl_bin"):/release/OpenGL.bin:ro"; \
		gl_cmake="-DSHEEPRAZOR_OPENGL_MACBINARY=/release/OpenGL.bin"; \
	fi; \
	if [ -n "$$gl_bin" ] && [ -f "$$gl_bin" ]; then \
		docker run --rm --platform linux/amd64 \
		    -v "$(CURDIR)/tools/guest-testbench:/src:ro" \
		    -v "$(CURDIR)/tools/guest-tools-launcher:/guest-tools-launcher:ro" \
		    -v "$$(realpath "$$gl_bin"):/release/OpenGL.bin:ro" \
		    -v "$(abspath $(GUEST_TESTBENCH_DIR)):/out" $(RETRO68_IMAGE) sh -lc \
		    "set -e; rm -rf /out/* && cmake -S /src -B /out -DCMAKE_BUILD_TYPE=Release \
		     -DCMAKE_TOOLCHAIN_FILE=/Retro68-build/toolchain/powerpc-apple-macos/cmake/retroppc.toolchain.cmake \
		     $$gl_cmake && cmake --build /out"; \
	else \
		docker run --rm --platform linux/amd64 \
		    -v "$(CURDIR)/tools/guest-testbench:/src:ro" \
		    -v "$(CURDIR)/tools/guest-tools-launcher:/guest-tools-launcher:ro" \
		    -v "$(abspath $(GUEST_TESTBENCH_DIR)):/out" $(RETRO68_IMAGE) sh -lc \
		    'set -e; rm -rf /out/* && cmake -S /src -B /out -DCMAKE_BUILD_TYPE=Release \
		     -DCMAKE_TOOLCHAIN_FILE=/Retro68-build/toolchain/powerpc-apple-macos/cmake/retroppc.toolchain.cmake \
		     && cmake --build /out'; \
	fi
	shasum -a 256 "$(GUEST_TESTBENCH_DIR)"/*.bin

guest-tools-disc:
	python3 tools/core/make-guest-tools-disc.py --out "$(GUEST_TOOLS_IMG)" \
	    $(if $(wildcard $(GUEST_TOOLS_LAUNCHER_DIR)/*.bin),--artifact-dir "$(GUEST_TOOLS_LAUNCHER_DIR)",--without-launcher) \
	    $(GUEST_TOOLS_ARGS)

HOSTED_OPENGL_SETUP_DIR ?= build/hosted-opengl-setup
hosted-opengl-setup-disc:
	@$(RESOLVE_SHEEPRAZOR_OPENGL_MACBINARY); \
	mkdir -p "$(HOSTED_OPENGL_SETUP_DIR)"; \
	docker run --rm --platform linux/amd64 \
	    -v "$(CURDIR)/tools/guest-testbench:/src:ro" \
	    -v "$(CURDIR)/tools/guest-tools-launcher:/guest-tools-launcher:ro" \
	    -v "$$(realpath "$$gl_bin"):/release/OpenGL.bin:ro" \
	    -v "$$(realpath "$(HOSTED_OPENGL_SETUP_DIR)"):/out" $(RETRO68_IMAGE) sh -lc \
	    'set -e; rm -rf /out/* && cmake -S /src -B /out -DCMAKE_BUILD_TYPE=Release \
	      -DCMAKE_TOOLCHAIN_FILE=/Retro68-build/toolchain/powerpc-apple-macos/cmake/retroppc.toolchain.cmake \
	      -DSHEEPRAZOR_OPENGL_MACBINARY=/release/OpenGL.bin && \
	      cmake --build /out --target OpenGLSetupInstall_APPL OpenGLSetupRestore_APPL'
	$(STAMP_GUEST_TOOLS_NSGT_MACBINARY) \
	    "$(HOSTED_OPENGL_SETUP_DIR)/OpenGLSetupInstall.bin" \
	    "$(HOSTED_OPENGL_SETUP_DIR)/OpenGLSetupRestore.bin"
	python3 tools/core/make-guest-tools-disc.py --without-launcher --without-ca --manifest tools/guest-tools/hosted-opengl-setup.json \
	    --out "$(HOSTED_OPENGL_SETUP_DIR)/Hosted OpenGL Setup.iso" \
	    --artifact "install-hosted-opengl=$(HOSTED_OPENGL_SETUP_DIR)/OpenGLSetupInstall.bin" \
	    --artifact "restore-apple-opengl=$(HOSTED_OPENGL_SETUP_DIR)/OpenGLSetupRestore.bin"

vde-reconnect-policy-test:
	@mkdir -p $(HOST_TEST_BIN_DIR)
	$(CXX) -std=c++11 -Wall -Wextra -o $(HOST_TEST_BIN_DIR)/vde_reconnect_policy_test src/Unix/vde_reconnect_test.cpp
	$(HOST_TEST_BIN_DIR)/vde_reconnect_policy_test

# This is deliberately a build-only target: a meaningful result requires a live
# VDE switch and a boot whose guest networking provider is known to be active.
build-vde-guest-peer:
	@mkdir -p $(HOST_TEST_BIN_DIR)
	$(CXX) -std=c++11 -Wall -Wextra $$(pkg-config --cflags vdeplug) -o $(HOST_TEST_BIN_DIR)/vde_guest_peer tools/core/vde-guest-peer.cpp $$(pkg-config --libs vdeplug)

test-vde-reconnect: build-ss vde-reconnect-policy-test
	@tools/tests/test-vde-reconnect.sh

test-vde-guest-recovery: test-vde-reconnect build-vde-guest-peer
	@tools/tests/test-vde-guest-recovery.sh "$(abspath $(HOST_TEST_BIN_DIR)/vde_guest_peer)"

# --- LibFuzzer + ASan targets (SavantEnvs/macemu 274123c42c reference) ---
# Apple Clang lacks libclang_rt.fuzzer_osx.a; prefer Homebrew LLVM on macOS.
FUZZ_LLVM_BIN ?= /opt/homebrew/opt/llvm/bin
FUZZ_CXX ?= $(if $(wildcard $(FUZZ_LLVM_BIN)/clang++),$(FUZZ_LLVM_BIN)/clang++,$(CXX))
FUZZ_CC ?= $(if $(wildcard $(FUZZ_LLVM_BIN)/clang),$(FUZZ_LLVM_BIN)/clang,$(CC))
FUZZ_BUILD_DIR ?= build/fuzz
FUZZ_FLAGS ?= -O1 -g -fno-omit-frame-pointer -fsanitize=fuzzer,address
FUZZ_RUNS ?= 1000

FUZZ_SLIRP_SRCS := \
	src/slirp/bootp.c src/slirp/cksum.c src/slirp/debug.c \
	src/slirp/if.c src/slirp/ip_icmp.c src/slirp/ip_input.c \
	src/slirp/ip_output.c src/slirp/mbuf.c src/slirp/misc.c \
	src/slirp/sbuf.c src/slirp/slirp.c src/slirp/socket.c \
	src/slirp/tcp_input.c src/slirp/tcp_output.c src/slirp/tcp_subr.c \
	src/slirp/tcp_timer.c src/slirp/tftp.c src/slirp/udp.c

.PHONY: fuzz-slirp-input fuzz-lpd-control fuzz-sheepssl-html build-fuzzers fuzz-smoke

fuzz-slirp-input: $(FUZZ_BUILD_DIR)/fuzz_slirp_input

$(FUZZ_BUILD_DIR)/fuzz_slirp_input: tools/fuzz/fuzz_slirp_input.cpp $(FUZZ_SLIRP_SRCS) tools/fuzz/slirp_inc/config.h
	@mkdir -p $(FUZZ_BUILD_DIR)/slirp_objs
	@for src in $(FUZZ_SLIRP_SRCS); do \
		obj="$(FUZZ_BUILD_DIR)/slirp_objs/$$(basename "$$src" .c).o"; \
		$(FUZZ_CC) $(FUZZ_FLAGS) -Itools/fuzz/slirp_inc -Isrc/slirp -Isrc/printer \
			-Wno-deprecated-non-prototype -Wno-pointer-sign -Wno-deprecated-declarations -c "$$src" -o "$$obj"; \
	done
	$(FUZZ_CXX) -std=c++14 $(FUZZ_FLAGS) -Wno-deprecated-register -Itools/fuzz/slirp_inc -Isrc/slirp \
		tools/fuzz/fuzz_slirp_input.cpp $(FUZZ_BUILD_DIR)/slirp_objs/*.o -o $@

fuzz-lpd-control: $(FUZZ_BUILD_DIR)/fuzz_lpd_control

$(FUZZ_BUILD_DIR)/fuzz_lpd_control: tools/fuzz/fuzz_lpd_control.cpp src/printer/printer_policy.cpp src/printer/printer_policy.h src/printer/printer.h
	@mkdir -p $(FUZZ_BUILD_DIR)
	$(FUZZ_CXX) -std=c++14 $(FUZZ_FLAGS) -Isrc/printer \
		tools/fuzz/fuzz_lpd_control.cpp src/printer/printer_policy.cpp -o $@

fuzz-sheepssl-html: $(FUZZ_BUILD_DIR)/fuzz_sheepssl_html

$(FUZZ_BUILD_DIR)/fuzz_sheepssl_html: tools/fuzz/fuzz_sheepssl_html.cpp src/sheepssl/sheepssl_html.cpp src/sheepssl/sheepssl_html.h src/sheepssl/sheepssl_css.cpp src/sheepssl/sheepssl_css.h src/sheepssl/sheepssl_policy.cpp src/sheepssl/sheepssl_http.cpp
	@mkdir -p $(FUZZ_BUILD_DIR)
	$(FUZZ_CXX) -std=c++14 $(FUZZ_FLAGS) -Isrc/sheepssl \
		tools/fuzz/fuzz_sheepssl_html.cpp src/sheepssl/sheepssl_html.cpp \
		src/sheepssl/sheepssl_css.cpp src/sheepssl/sheepssl_policy.cpp \
		src/sheepssl/sheepssl_http.cpp -o $@

build-fuzzers: fuzz-slirp-input fuzz-lpd-control fuzz-sheepssl-html

fuzz-smoke: build-fuzzers
	@set -e; tmp="$$(mktemp -d "$${TMPDIR:-/tmp}/sheep-fuzz-smoke.XXXXXX")"; \
	trap 'rm -rf "$$tmp"' EXIT; \
	for pair in \
		"fuzz_slirp_input:slirp_input" \
		"fuzz_lpd_control:lpd_control" \
		"fuzz_sheepssl_html:sheepssl_html"; do \
		bin="$${pair%%:*}"; \
		corpus="tools/fuzz/corpus/$${pair#*:}"; \
		work="$$tmp/$$bin"; \
		mkdir -p "$$work"; \
		cp "$$corpus"/* "$$work"/; \
		echo "=== fuzz-smoke: $$bin (-runs=$(FUZZ_RUNS)) ==="; \
		"$(FUZZ_BUILD_DIR)/$$bin" "$$work" -artifact_prefix="$$work/" -runs=$(FUZZ_RUNS); \
	done

.PHONY: station-disk-unit-test
station-disk-unit-test:
	@set -e; temp=$$(mktemp -d); trap 'rm -f "$$temp/test"; rmdir "$$temp"' EXIT; \
	$(CXX) -std=c++11 -Wall -Wextra -Werror -Isrc/include src/station_disk_test.cpp -o "$$temp/test"; \
	"$$temp/test"
