# Host tool build, unit tests, and guest tooling disc targets.
# Included from SheepShaver/Makefile so changes stay out of the main emulator Makefile.

.PHONY: sheepssl-unit-test printer-unit-test guest-settings-unit-test guest-tools-disc guest-tools-launcher guest-testbench \
	vde-reconnect-policy-test build-vde-guest-peer test-vde-reconnect test-vde-guest-recovery

# #3725: SheepSSL's pure parts (slirp hand-off decision, switch, CA route,
# DNS map) plus mutation controls and the slirp hook wiring. Offline, no TLS
# library; runs on default builds too.
sheepssl-unit-test:
	sh src/sheepssl/sheepssl-unit-test.sh

printer-unit-test:
	sh src/printer/printer-unit-test.sh

guest-settings-unit-test:
	c++ -std=c++11 -pthread -Wall -Wextra -Werror -Isrc/include -o /tmp/guest_settings_bridge_test \
	    src/guest_settings_bridge.cpp src/guest_settings_bridge_test.cpp
	/tmp/guest_settings_bridge_test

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
	     && (cd /out && /Retro68-build/toolchain/bin/Rez -I /Retro68-build/toolchain/m68k-apple-macos/RIncludes -I /out /src/hibernate-init/hibernate_init.r -o /out/HibernateExtension.bin -t INIT -c NSGT)'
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

vde-reconnect-policy-test:
	@bin="$$(mktemp "$${TMPDIR:-/tmp}/vde_reconnect_policy_test.XXXXXX")"; \
	trap 'rm -f "$$bin"' EXIT; \
	c++ -std=c++11 -Wall -Wextra -o "$$bin" src/Unix/vde_reconnect_test.cpp && "$$bin"

# This is deliberately a build-only target: a meaningful result requires a live
# VDE switch and a boot whose guest networking provider is known to be active.
build-vde-guest-peer:
	c++ -std=c++11 -Wall -Wextra $$(pkg-config --cflags vdeplug) -o /tmp/vde_guest_peer tools/vde-guest-peer.cpp $$(pkg-config --libs vdeplug)

test-vde-reconnect: build-ss vde-reconnect-policy-test
	@tools/test-vde-reconnect.sh

test-vde-guest-recovery: test-vde-reconnect build-vde-guest-peer
	@tools/test-vde-guest-recovery.sh
