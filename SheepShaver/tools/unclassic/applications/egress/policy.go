package main

import (
	"fmt"
	"net/netip"
	"sync/atomic"
	"syscall"
)

const (
	typeSVCB  uint16 = 64
	typeHTTPS uint16 = 65
)

var defaultBlockedPrefixes = mustParsePrefixes(
	"0.0.0.0/8",
	"10.0.0.0/8",
	"100.64.0.0/10",
	"127.0.0.0/8",
	"169.254.0.0/16",
	"172.16.0.0/12",
	"192.0.0.0/24",
	"192.0.2.0/24",
	"192.168.0.0/16",
	"198.18.0.0/15",
	"198.51.100.0/24",
	"203.0.113.0/24",
	"224.0.0.0/4",
	"240.0.0.0/4",
	"::/128",
	"::1/128",
	"::ffff:0:0/96",
	"64:ff9b:1::/48",
	"100::/64",
	"2001:db8::/32",
	"fc00::/7",
	"fe80::/10",
	"ff00::/8",
)

func mustParsePrefixes(cidrs ...string) []netip.Prefix {
	out := make([]netip.Prefix, 0, len(cidrs))
	for _, s := range cidrs {
		out = append(out, netip.MustParsePrefix(s))
	}
	return out
}

// Policy enforces public-only egress and DNS rebinding restrictions at every
// transport accept, DNS answer filter, and host socket dial boundary.
type Policy struct {
	BlockedTCP       atomic.Uint64
	BlockedUDP       atomic.Uint64
	BlockedDNSRebind atomic.Uint64
	AllowedTCP       atomic.Uint64
	AllowedUDP       atomic.Uint64
	AllowedDNS       atomic.Uint64
}

// DefaultPolicy returns a fail-closed Policy with zero exceptions.
func DefaultPolicy() *Policy {
	return &Policy{}
}

// IsBlockedIP reports whether addr falls in any forbidden loopback, private,
// link-local, CGNAT, ULA, multicast, benchmark, documentation, or unspecified range.
func (p *Policy) IsBlockedIP(addr netip.Addr) bool {
	if !addr.IsValid() {
		return true
	}
	addr = addr.Unmap()
	if !addr.IsGlobalUnicast() || addr.IsPrivate() || addr.IsLinkLocalUnicast() || addr.IsLinkLocalMulticast() || addr.IsLoopback() || addr.IsMulticast() || addr.IsUnspecified() {
		return true
	}
	for _, pfx := range defaultBlockedPrefixes {
		if pfx.Contains(addr) {
			return true
		}
	}
	return false
}

// CheckDial returns an error if dst is blocked under this policy.
func (p *Policy) CheckDial(dst netip.Addr) error {
	if p.IsBlockedIP(dst) {
		return fmt.Errorf("egress blocked to %s", dst)
	}
	return nil
}

// DialControl enforces CheckDial at net.Dialer socket creation right before kernel connect().
func (p *Policy) DialControl(_ string, address string, _ syscall.RawConn) error {
	ap, err := netip.ParseAddrPort(address)
	if err != nil {
		addr, addrErr := netip.ParseAddr(address)
		if addrErr != nil {
			return fmt.Errorf("egress blocked invalid dial target %q: %w", address, err)
		}
		return p.CheckDial(addr)
	}
	return p.CheckDial(ap.Addr())
}
