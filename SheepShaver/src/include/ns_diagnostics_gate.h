/*
 * ns_diagnostics_gate.h - Compile-time diagnostics gate
 *
 * Defaults NS_ENABLE_DIAGNOSTICS=1 for dev/CI builds. Release builds pass
 * -DNS_ENABLE_DIAGNOSTICS=0 via CPPFLAGS to strip dev-only RPC handlers,
 * testbench hooks, and diagnostic observers while preserving shipping RPCs
 * and UI snapshot functionality.
 */

#ifndef NS_DIAGNOSTICS_GATE_H
#define NS_DIAGNOSTICS_GATE_H

#ifndef NS_ENABLE_DIAGNOSTICS
#define NS_ENABLE_DIAGNOSTICS 1
#endif

#endif /* NS_DIAGNOSTICS_GATE_H */
