# Host tool build, unit tests, and guest tooling disc targets.
# Included from SheepShaver/Makefile so changes stay out of the main emulator Makefile.

.PHONY: sheepssl-unit-test printer-unit-test guest-settings-unit-test guest-tools-disc guest-tools-launcher guest-testbench hosted-opengl-setup-disc \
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
guest-tools-launcher:
	mkdir -p "$(GUEST_TOOLS_LAUNCHER_DIR)"
	docker run --rm --platform linux/amd64 -v "$(CURDIR)/tools/guest-tools-launcher:/src:ro" \
	    -v "$(abspath $(GUEST_TOOLS_LAUNCHER_DIR)):/out" $(RETRO68_IMAGE) sh -lc \
	    'set -e; rm -rf /out/* && cmake -S /src -B /out -DCMAKE_BUILD_TYPE=Release \
	     -DCMAKE_TOOLCHAIN_FILE=/Retro68-build/toolchain/powerpc-apple-macos/cmake/retroppc.toolchain.cmake \
	     && cmake --build /out \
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
	test -f "$(GUEST_TOOLS_LAUNCHER_DIR)/SetupGuestTools.bin"
	test -f "$(GUEST_TOOLS_LAUNCHER_DIR)/SheepStationDock.bin"
	test -f "$(GUEST_TOOLS_LAUNCHER_DIR)/SetupPointer.bin"
	test -f "$(GUEST_TOOLS_LAUNCHER_DIR)/PointerExtension.bin"
	shasum -a 256 "$(GUEST_TOOLS_LAUNCHER_DIR)"/*.bin
GUEST_TESTBENCH_DIR ?= build/guest-testbench
guest-testbench:
	mkdir -p "$(GUEST_TESTBENCH_DIR)"
	docker run --rm --platform linux/amd64 \
	    -v "$(CURDIR)/tools/guest-testbench:/src:ro" \
	    -v "$(CURDIR)/tools/guest-tools-launcher:/guest-tools-launcher:ro" \
	    -v "$(abspath $(GUEST_TESTBENCH_DIR)):/out" $(RETRO68_IMAGE) sh -lc \
	    'set -e; rm -rf /out/* && cmake -S /src -B /out -DCMAKE_BUILD_TYPE=Release \
	     -DCMAKE_TOOLCHAIN_FILE=/Retro68-build/toolchain/powerpc-apple-macos/cmake/retroppc.toolchain.cmake \
	     && cmake --build /out'
	shasum -a 256 "$(GUEST_TESTBENCH_DIR)"/*.bin

guest-tools-disc:
	python3 tools/make-guest-tools-disc.py --out "$(GUEST_TOOLS_IMG)" \
	    $(if $(wildcard $(GUEST_TOOLS_LAUNCHER_DIR)/*.bin),--artifact-dir "$(GUEST_TOOLS_LAUNCHER_DIR)",--without-launcher) \
	    $(GUEST_TOOLS_ARGS)

HOSTED_OPENGL_SETUP_DIR ?= build/hosted-opengl-setup
hosted-opengl-setup-disc:
	@test -f "$(SHEEPRAZOR_OPENGL_MACBINARY)" || (echo "Set SHEEPRAZOR_OPENGL_MACBINARY to the v0.2.2 release's SheepRazor OpenGL.bin" >&2; exit 1)
	mkdir -p "$(HOSTED_OPENGL_SETUP_DIR)"
	docker run --rm --platform linux/amd64 \
	    -v "$(CURDIR)/tools/guest-testbench:/src:ro" \
	    -v "$(CURDIR)/tools/guest-tools-launcher:/guest-tools-launcher:ro" \
	    -v "$$(realpath "$(SHEEPRAZOR_OPENGL_MACBINARY)"):/release/OpenGL.bin:ro" \
	    -v "$$(realpath "$(HOSTED_OPENGL_SETUP_DIR)"):/out" $(RETRO68_IMAGE) sh -lc \
	    'cmake -S /src -B /out -DCMAKE_TOOLCHAIN_FILE=/Retro68-build/toolchain/powerpc-apple-macos/cmake/retroppc.toolchain.cmake \
	      -DSHEEPRAZOR_OPENGL_MACBINARY=/release/OpenGL.bin && \
	      cmake --build /out --target OpenGLSetupInstall_APPL OpenGLSetupRestore_APPL'
	python3 tools/make-guest-tools-disc.py --without-launcher --without-ca --manifest tools/guest-tools/hosted-opengl-setup.json \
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
	$(CXX) -std=c++11 -Wall -Wextra $$(pkg-config --cflags vdeplug) -o $(HOST_TEST_BIN_DIR)/vde_guest_peer tools/vde-guest-peer.cpp $$(pkg-config --libs vdeplug)

test-vde-reconnect: build-ss vde-reconnect-policy-test
	@tools/test-vde-reconnect.sh

test-vde-guest-recovery: test-vde-reconnect build-vde-guest-peer
	@tools/test-vde-guest-recovery.sh

# --- LibFuzzer + ASan targets (SavantEnvs/macemu 274123c42c reference) ---
# Apple Clang lacks libclang_rt.fuzzer_osx.a; prefer Homebrew LLVM on macOS.
FUZZ_LLVM_BIN ?= /opt/homebrew/opt/llvm/bin
FUZZ_CXX ?= $(if $(wildcard $(FUZZ_LLVM_BIN)/clang++),$(FUZZ_LLVM_BIN)/clang++,$(CXX))
FUZZ_CC ?= $(if $(wildcard $(FUZZ_LLVM_BIN)/clang),$(FUZZ_LLVM_BIN)/clang,$(CC))
FUZZ_BUILD_DIR ?= build/fuzz
FUZZ_FLAGS ?= -O1 -g -fno-omit-frame-pointer -fsanitize=fuzzer,address
FUZZ_RUNS ?= 1000

FUZZ_SLIRP_SRCS := \
	../shared/slirp/bootp.c ../shared/slirp/cksum.c ../shared/slirp/debug.c \
	../shared/slirp/if.c ../shared/slirp/ip_icmp.c ../shared/slirp/ip_input.c \
	../shared/slirp/ip_output.c ../shared/slirp/mbuf.c ../shared/slirp/misc.c \
	../shared/slirp/sbuf.c ../shared/slirp/slirp.c ../shared/slirp/socket.c \
	../shared/slirp/tcp_input.c ../shared/slirp/tcp_output.c ../shared/slirp/tcp_subr.c \
	../shared/slirp/tcp_timer.c ../shared/slirp/tftp.c ../shared/slirp/udp.c

.PHONY: fuzz-slirp-input fuzz-lpd-control fuzz-sheepssl-html build-fuzzers fuzz-smoke

fuzz-slirp-input: $(FUZZ_BUILD_DIR)/fuzz_slirp_input

$(FUZZ_BUILD_DIR)/fuzz_slirp_input: tools/fuzz/fuzz_slirp_input.cpp $(FUZZ_SLIRP_SRCS) tools/fuzz/slirp_inc/config.h
	@mkdir -p $(FUZZ_BUILD_DIR)/slirp_objs
	@for src in $(FUZZ_SLIRP_SRCS); do \
		obj="$(FUZZ_BUILD_DIR)/slirp_objs/$$(basename "$$src" .c).o"; \
		"$(FUZZ_CC)" $(FUZZ_FLAGS) -Itools/fuzz/slirp_inc -I../shared/slirp -Isrc/printer \
			-Wno-deprecated-non-prototype -Wno-pointer-sign -Wno-deprecated-declarations -c "$$src" -o "$$obj"; \
	done
	"$(FUZZ_CXX)" -std=c++14 $(FUZZ_FLAGS) -Wno-deprecated-register -Itools/fuzz/slirp_inc -I../shared/slirp \
		tools/fuzz/fuzz_slirp_input.cpp $(FUZZ_BUILD_DIR)/slirp_objs/*.o -o $@

fuzz-lpd-control: $(FUZZ_BUILD_DIR)/fuzz_lpd_control

$(FUZZ_BUILD_DIR)/fuzz_lpd_control: tools/fuzz/fuzz_lpd_control.cpp src/printer/printer_policy.cpp src/printer/printer_policy.h src/printer/printer.h
	@mkdir -p $(FUZZ_BUILD_DIR)
	"$(FUZZ_CXX)" -std=c++14 $(FUZZ_FLAGS) -Isrc/printer \
		tools/fuzz/fuzz_lpd_control.cpp src/printer/printer_policy.cpp -o $@

fuzz-sheepssl-html: $(FUZZ_BUILD_DIR)/fuzz_sheepssl_html

$(FUZZ_BUILD_DIR)/fuzz_sheepssl_html: tools/fuzz/fuzz_sheepssl_html.cpp src/sheepssl/sheepssl_html.cpp src/sheepssl/sheepssl_html.h src/sheepssl/sheepssl_css.cpp src/sheepssl/sheepssl_css.h src/sheepssl/sheepssl_policy.cpp src/sheepssl/sheepssl_http.cpp
	@mkdir -p $(FUZZ_BUILD_DIR)
	"$(FUZZ_CXX)" -std=c++14 $(FUZZ_FLAGS) -Isrc/sheepssl \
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
	c++ -std=c++11 -Wall -Wextra -Werror -Isrc/include src/station_disk_test.cpp -o "$$temp/test"; \
	"$$temp/test"
