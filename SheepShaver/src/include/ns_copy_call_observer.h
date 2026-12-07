#ifndef NS_COPY_CALL_OBSERVER_H
#define NS_COPY_CALL_OBSERVER_H
#include <stdint.h>
struct powerpc_registers;
extern "C" {
extern int ns_copy_call_observer_on;
void ns_copy_call_observer_init();
void ns_copy_call_observer_invalidate(const char *reason);
void ns_copy_call_observe(powerpc_registers *, uint32_t pc, uint32_t op, uint32_t lane);
}
#endif
