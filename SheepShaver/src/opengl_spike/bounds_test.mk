# Run from a configured src/Unix with make -f ../opengl_spike/bounds_test.mk check-gl-bounds
include Makefile
.PHONY: check-gl-bounds
check-gl-bounds:
	@mkdir -p obj
	$(CXX) $(CPPFLAGS) $(DEFS) $(CXXFLAGS) -std=c++17 -UNDEBUG \
		../opengl_spike/bounds_test.cpp $(LDFLAGS) -Wl,-dead_strip -lSDL3 -o obj/check-gl-bounds
	obj/check-gl-bounds
