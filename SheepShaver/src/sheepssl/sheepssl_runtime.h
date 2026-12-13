// SheepSSL runtime lifecycle, driven by the Unix Ethernet backend
// (ether_unix.cpp). Only built --with-sheepssl.
#pragma once
#include "sheepssl_policy.h"
#include "sheepssl_simplify.h"
#include <string>

namespace sheepssl {

// After slirp_init(). Prints the boot.log witness line. When d.on, loads or
// creates the per-host CA in state_dir and accepts hand-offs; on failure it
// prints state=off reason=init-failed and stays off. simplify (#47) is the
// HTML simplifier decision; its witness is printed only when the bridge runs.
void runtime_start(const SwitchDecision &d, const SimplifyDecision &simplify, const char *backend,
                   const std::string &state_dir);

// Same-PID guest Restart (EtherResetHostTransport): closes every bridge
// connection, forgets the DNS map and the session cache, and reopens the
// per-generation log budget. The CA and the switch stay as they were.
void runtime_restart();

// Emulator quit or Ethernet teardown, after the slirp thread has stopped:
// closes every connection and waits, bounded, for the bridge threads.
void runtime_stop();

} // namespace sheepssl
