#ifndef NS_WP3_BRIDGE_H
#define NS_WP3_BRIDGE_H

#include <stdint.h>

namespace ns_wp3_bridge {

enum class Event { ready, shutdown_request, exit, opcode_test };

#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
extern bool enabled;
void init_from_env();
void emit(Event event);
void emit_phase(bool stop, uint64_t epoch);
void reset_for_test();
#else
inline void init_from_env() {}
inline void emit(Event) {}
inline void emit_phase(bool, uint64_t) {}
inline void reset_for_test() {}
#endif

} // namespace ns_wp3_bridge
#endif
