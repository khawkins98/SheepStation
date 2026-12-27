# ROM Inspector — standalone Mac ROM validator for SheepShaver
#
# Reports whether DecodeROM()/PatchROM() would accept a ROM file, without
# launching the emulator. Shares the decode + type-detection code with the
# emulator via src/include/rom_decode.hpp.

NS_CCACHE := $(wildcard ../tools/core/ns-ccache)
ifeq ($(origin CXX),default)
CXX      = $(if $(NS_CCACHE),$(NS_CCACHE) g++,g++)
endif
CXXFLAGS = -g -O2 -std=c++11 -Wall -Wno-unused-function -DTRAMPOLINE_LOADER_STANDALONE_TEST
INCLUDES = -I../src/include

DETECTED_EMULATED_PPC := $(shell if test -f ../src/Unix/config.h; then \
	if grep -q '^\#define EMULATED_PPC 1' ../src/Unix/config.h; then echo 1; else echo 0; fi; \
	elif uname -m | grep -Eq '^(ppc|powerpc)'; then echo 0; else echo 1; fi)
ROM_INSPECT_EMULATED_PPC ?= $(DETECTED_EMULATED_PPC)
CXXFLAGS += -DROM_INSPECT_EMULATED_PPC=$(ROM_INSPECT_EMULATED_PPC)

TRAMP_SRC = ../src/machine/trampoline_loader.cpp

ROM      ?=

SRCS     = rom-inspect.cpp
TEST     = test_rom_compat_plan
NATIVE_PROFILE_TEST = rom-inspect-native-profile
STUB_TEST = test_scrap_import_stub
MOUNT_TEST = test_volume_mount_stub

.PHONY: all clean run test

all: rom-inspect

rom-inspect: rom-inspect.cpp $(TRAMP_SRC) ../src/include/rom_decode.hpp ../src/include/rom_identity_digest.hpp ../src/include/rom_compat_plan.hpp ../src/include/adb_hle_callback_bytes.hpp ../src/include/scrap_import_stub_bytes.hpp ../src/include/volume_mount_stub_bytes.hpp ../src/include/emul_op_catalog.h ../src/include/newworld_ram_capacity.h
	$(CXX) $(CXXFLAGS) $(INCLUDES) -o $@ rom-inspect.cpp $(TRAMP_SRC)

$(TEST): test_rom_compat_plan.cpp $(TRAMP_SRC) ../src/include/rom_identity_digest.hpp ../src/include/rom_compat_plan.hpp ../src/include/adb_hle_callback_bytes.hpp ../src/include/scrap_import_stub_bytes.hpp ../src/include/volume_mount_stub_bytes.hpp ../src/include/emul_op_catalog.h ../src/include/newworld_ram_capacity.h
	$(CXX) $(CXXFLAGS) $(INCLUDES) -o $@ test_rom_compat_plan.cpp $(TRAMP_SRC)

$(NATIVE_PROFILE_TEST): rom-inspect.cpp $(TRAMP_SRC) ../src/include/rom_decode.hpp ../src/include/rom_identity_digest.hpp ../src/include/rom_compat_plan.hpp ../src/include/adb_hle_callback_bytes.hpp ../src/include/scrap_import_stub_bytes.hpp ../src/include/volume_mount_stub_bytes.hpp ../src/include/emul_op_catalog.h ../src/include/newworld_ram_capacity.h
	$(CXX) $(filter-out -DROM_INSPECT_EMULATED_PPC=%,$(CXXFLAGS)) \
		-DROM_INSPECT_EMULATED_PPC=0 $(INCLUDES) -o $@ rom-inspect.cpp $(TRAMP_SRC)

test: rom-inspect $(TEST) $(NATIVE_PROFILE_TEST) $(STUB_TEST) $(MOUNT_TEST)
	./$(TEST)
	./$(STUB_TEST)
	./$(MOUNT_TEST)
	@grep -q 'rom_compat_build_stage2_slice6(decoded' rom-inspect.cpp
	@grep -q 'rom_compat_apply_private_image(plan, decoded' rom-inspect.cpp
	@! grep -q 'rom_compat_build_stage2_slice5(decoded' rom-inspect.cpp
	@test "$$(./rom-inspect --print-build-profile)" = \
		"$(if $(filter 1,$(ROM_INSPECT_EMULATED_PPC)),emulated-ppc,native-ppc)"
	@test "$$(./$(NATIVE_PROFILE_TEST) --print-build-profile)" = "native-ppc"
	@./rom-inspect >/dev/null 2>&1; rc=$$?; test $$rc -eq 2

# #3741: offline 68k model of the GetScrap staged-import replay stub.
$(STUB_TEST): test_scrap_import_stub.cpp ../src/include/scrap_import_stub_bytes.hpp ../src/include/volume_mount_stub_bytes.hpp ../src/include/emul_op_catalog.h
	$(CXX) $(CXXFLAGS) $(INCLUDES) -o $@ test_scrap_import_stub.cpp

run: rom-inspect
	./rom-inspect $(ROM)

clean:
	rm -f rom-inspect $(TEST) $(NATIVE_PROFILE_TEST) $(STUB_TEST) $(MOUNT_TEST) test_rom_cutover_manifest

$(MOUNT_TEST): test_volume_mount_stub.cpp ../src/include/volume_mount_stub_bytes.hpp ../src/include/emul_op_catalog.h
	$(CXX) $(CXXFLAGS) $(INCLUDES) -o $@ test_volume_mount_stub.cpp

# Full exact-identity/postimage guard regression; proprietary ROMs stay external.
# Usage: make test-cutover-manifests ROMS='"/path/to/ROM" ...'
.PHONY: test-cutover-manifests
test-cutover-manifests: test_rom_cutover_manifest
	./test_rom_cutover_manifest $(ROMS)

test_rom_cutover_manifest: test_rom_cutover_manifest.cpp $(TRAMP_SRC) ../src/include/rom_compat_plan.hpp ../src/include/trampoline_loader.h ../src/include/emul_op_catalog.h ../src/include/volume_mount_stub_bytes.hpp ../src/include/newworld_nk_layout.h ../src/include/rom_decode.hpp ../src/include/rom_identity_digest.hpp ../src/include/adb_hle_callback_bytes.hpp ../src/include/scrap_import_stub_bytes.hpp ../src/include/newworld_ram_capacity.h
	$(CXX) $(CXXFLAGS) $(INCLUDES) -o $@ test_rom_cutover_manifest.cpp $(TRAMP_SRC)
