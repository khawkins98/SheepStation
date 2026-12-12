/*
 *  sheepssl.h - SheepSSL legacy-TLS bridge, C interface for slirp and the
 *  Ethernet backend (#3719, #3725 step 2).
 *
 *  SheepSSL lets 2001-era guest browsers (Navigator 4.77, IE5: SSL 3.0 only,
 *  no SNI) open modern https:// sites. slirp hands a guest TCP connection to
 *  port 443 to the bridge through an AF_UNIX socketpair; the bridge answers
 *  the guest's SSL 3.0 handshake with a leaf signed by a per-host local CA,
 *  fetches the real site through Network.framework with macOS system trust,
 *  and relays plaintext HTTP. Design and measurements:
 *  docs/dev/SHEEPSSL-BRIDGE-SPIKE.md.
 *
 *  Everything here exists only in builds configured --with-sheepssl
 *  (ENABLE_SHEEPSSL), where the bridge defaults on unless the `sheepssl` pref
 *  or NS_SHEEPSSL overrides it, with the slirp backend. slirp is C, hence the
 *  extern "C" surface. All addresses and ports are in network byte order,
 *  exactly as slirp stores them in struct socket.
 */
#ifndef SHEEPSSL_H
#define SHEEPSSL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum sheepssl_route {
	SHEEPSSL_ROUTE_NONE = 0, /* slirp connects as it always has */
	SHEEPSSL_ROUTE_TLS = 1,  /* guest -> any non-alias address, port 443 */
	SHEEPSSL_ROUTE_CA = 2    /* guest -> host alias 10.0.2.2, SHEEPSSL_CA_PORT */
};

/* The only intercepted destination port for TLS. */
#define SHEEPSSL_TLS_PORT 443
/* Plain-HTTP CA download, reachable from the guest as
 * http://10.0.2.2:4430/sheepssl-ca.crt (the slirp host alias). The port is
 * otherwise a host-loopback port; while SheepSSL is on, the bridge answers it
 * instead, so a host service on 127.0.0.1:4430 is hidden from the guest. */
#define SHEEPSSL_CA_PORT 4430
#define SHEEPSSL_CA_PATH "/sheepssl-ca.crt"

/* Pure hand-off decision (sheepssl_policy.cpp; unit-tested). special_addr is
 * slirp's 10.0.2.0 and alias_lastbyte its CTL_ALIAS (2). */
int sheepssl_route_decide(int enabled, uint32_t faddr, uint16_t fport,
                          uint32_t special_addr, unsigned alias_lastbyte);

#ifdef ENABLE_SHEEPSSL
/* What `sheepssl auto` (and an unset pref) means in a --with-sheepssl build.
 * The product default: on in --with-sheepssl builds (#3719, #3757). Flipping
 * it changes this line and the static NewSheep-Engine-SheepSSL-Auto marker;
 * builds without SheepSSL never see it and stay off. sheepssl-unit-test checks
 * that it stays 1 and inside ENABLE_SHEEPSSL. */
#define SHEEPSSL_PRODUCT_DEFAULT_ON 1
/* What `sheepssl_simplify auto` (and an unset pref) means while the bridge
 * runs: the #47 HTML simplifier is on by default (maintainer decision,
 * 2026-12-11). Flipping it changes this line and the static
 * NewSheep-Engine-SheepSSL-Simplify-Auto marker together; sheepssl-unit-test
 * checks that it stays 1 and inside ENABLE_SHEEPSSL. */
#define SHEEPSSL_SIMPLIFY_PRODUCT_DEFAULT_ON 1

/* Runtime (sheepssl_bridge.cpp). Safe to call when SheepSSL is off. */
int sheepssl_route(uint32_t faddr, uint16_t fport, uint32_t special_addr,
                   unsigned alias_lastbyte);
/* Returns slirp's end of a new socketpair now owned by a bridge thread, or
 * -1 (off, at the connection cap, or out of resources), in which case slirp
 * connects directly as before. Never blocks. */
int sheepssl_attach(int route, uint32_t faddr, uint16_t fport);
/* One raw DNS response (UDP payload) as relayed to the guest. */
void sheepssl_dns_observe(const uint8_t *msg, size_t len);
/* TEST ONLY (NS_SHEEPSSL_TEST_ANCHORS): rewrite 127.0.0.1 host_domain A
 * replies for *.localhost to kTestLoopbackRemapHostOrder (192.0.2.80). */
uint32_t sheepssl_test_dns_addr(const char *qname, uint32_t addr_be);
#endif

#ifdef __cplusplus
}
#endif

#endif /* SHEEPSSL_H */
