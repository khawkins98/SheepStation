# Run from a configured src/Unix with make -f ../opengl_spike/bounds_test.mk check-gl-bounds
include Makefile
.PHONY: check-gl-bounds check-readback-abi-contracts
ifeq ($(shell uname -s),Darwin)
DEAD_STRIP_LDFLAGS ?= -Wl,-dead_strip
else
DEAD_STRIP_LDFLAGS ?= -Wl,--gc-sections
endif
check-gl-bounds:
	@mkdir -p obj
	$(CXX) $(CPPFLAGS) $(DEFS) $(CXXFLAGS) -std=c++17 -UNDEBUG \
		../opengl_spike/bounds_test.cpp $(LDFLAGS) $(DEAD_STRIP_LDFLAGS) -lSDL3 -o obj/check-gl-bounds
	obj/check-gl-bounds

check-readback-abi-contracts:
	@mkdir -p obj
	$(CXX) $(CPPFLAGS) $(DEFS) $(CXXFLAGS) -std=c++17 -UNDEBUG \
		../opengl_spike/readback_abi_contract_test.cpp $(LDFLAGS) $(DEAD_STRIP_LDFLAGS) -lSDL3 -o obj/check-readback-abi-contracts
	obj/check-readback-abi-contracts
