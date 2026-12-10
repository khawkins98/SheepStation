/*
 *  printer.h - SheepStation in-process PDF printer and host-alias service
 *  router, C interface for slirp (Issue #13).
 *
 *  Always compiled (independent of ENABLE_SHEEPSSL). In Internet (NAT) / slirp
 *  mode, guest TCP connections to 10.0.2.2:515 (LPD/LPR, RFC 1179) are handed
 *  to an in-process worker thread over an AF_UNIX socketpair when the printer
 *  is enabled. No host port is bound.
 *
 *  All addresses and ports are in network byte order, matching slirp's
 *  struct socket fields.
 */
#ifndef SHEEPSTATION_PRINTER_H
#define SHEEPSTATION_PRINTER_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* RFC 1179 LPD TCP port on slirp's host alias (10.0.2.2:515). */
#define PRINTER_LPD_PORT 515

/* Product default for `printer` when pref and env are unset or `auto`. */
#define PRINTER_PRODUCT_DEFAULT_ON 1

enum host_service_route {
	HOST_SERVICE_NONE = 0,    /* slirp connects to host loopback as usual */
	HOST_SERVICE_PRINTER = 1  /* guest -> host alias 10.0.2.2:515 (LPD) */
};

/* Pure routing decision (printer_policy.cpp; unit-tested). special_addr is
 * slirp's 10.0.2.0 and alias_lastbyte its CTL_ALIAS (2). */
int host_service_route_decide(int printer_enabled, uint32_t faddr, uint16_t fport,
                              uint32_t special_addr, unsigned alias_lastbyte);

/* Sentinel returned by host_service_attach when the destination WAS matched
 * by an enabled host service, but the connection must be refused (e.g. at
 * concurrency cap) instead of falling through to host 127.0.0.1. */
#define HOST_SERVICE_ATTACH_REFUSED (-2)

/* Returns slirp's end of a new AF_UNIX socketpair owned by a host-service
 * worker thread, -1 if the destination is not intercepted or the service is
 * disabled (slirp falls through to normal connect()), or
 * HOST_SERVICE_ATTACH_REFUSED (-2) to refuse with ECONNREFUSED without
 * touching host loopback. Never blocks. */
int host_service_attach(uint32_t faddr, uint16_t fport, uint32_t special_addr,
                        unsigned alias_lastbyte);

#ifdef __cplusplus
}
#endif

#endif /* SHEEPSTATION_PRINTER_H */
