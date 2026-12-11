#ifndef NS_NVRAM_NATIVE_WIRE_H
#define NS_NVRAM_NATIVE_WIRE_H
#include "trampoline_ofci_shim.h"
#include <cstddef>
#include <cstdint>
#include <signal.h>
#include <vector>
namespace ns_nvram {
// One opt-in owns the complete experiment. No Store is opened by option parsing.
bool native_wire_parse(int &argc, char **argv);
bool native_wire_enabled();
void native_wire_backing(void *host, unsigned size, unsigned page);
of_ci_context *native_wire_create(bool exact_v0228, const TrampOfciFlatRam &);
bool native_wire_bind(of_ci_context *);
bool native_wire_failed();
bool native_wire_context_active();
bool native_wire_save_banks(std::vector<uint8_t> *out);
bool native_wire_restore_active_bank(const uint8_t *banks, size_t banks_len);
// Same-PID Restart reset (#3360): CPU unwound/stopped, before device rebind.
// Drains and unbinds BankCheckpoint while it is still last on MMIOBus, tears
// down the per-generation OF context/bridge, and reopens DurableFlash to
// firmware phase while keeping LaunchOwner locks continuously held. Returns
// false (with fatal exit code 70) on any durability or reopen failure.
bool native_wire_reset_for_restart();
bool native_wire_handle_sigterm(); // Normal sigwait thread; request existing CPU unwind.
// After the first TERM: wait for each further SIGTERM in `set` and turn it into another unwind
// request (#2985). Blocks in sigwait; returns only if sigwait fails. Never ends the process.
void native_wire_further_sigterms(const sigset_t *set);
void native_wire_poll();
void native_wire_report();
// CPU stopped, shim detached, bank mapping restored. Destroys its OF context; owner closes last.
void native_wire_close();
}
#endif
