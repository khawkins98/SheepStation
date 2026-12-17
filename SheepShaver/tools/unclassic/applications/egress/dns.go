package main

import (
	"bufio"
	"encoding/binary"
	"fmt"
	"io"
	"net"
	"net/netip"
	"os"
	"os/exec"
	"slices"
	"strings"
	"sync"
	"time"

	"golang.org/x/net/dns/dnsmessage"
)

const (
	dnsMaxPacketBytes = 4096
	dnsMaxTCPBytes    = 65535
	dnsTimeout        = 5 * time.Second
	dnsRefreshTTL     = 30 * time.Second
)

// DNSProxy forwards guest DNS queries to public host resolvers and strips any
// DNS-rebinding answers pointing to blocked IP ranges.
type DNSProxy struct {
	policy            *Policy
	upstreams         []string
	explicitUpstreams bool
	loadUpstreams     func() []string
	nowFn             func() time.Time
	refreshTTL        time.Duration
	upstreamTimeout   time.Duration
	lastRefresh       time.Time
	mu                sync.Mutex
	verbose           bool
}

// NewDNSProxy constructs a DNS proxy using explicit upstreams or macOS host discovery.
func NewDNSProxy(policy *Policy, upstreams []string, verbose bool) *DNSProxy {
	explicit := len(upstreams) > 0
	var ups []string
	var lastRefresh time.Time
	if explicit {
		ups = slices.Clone(upstreams)
	} else {
		ups = discoverUpstreams()
		lastRefresh = time.Now()
	}
	return &DNSProxy{
		policy:            policy,
		upstreams:         ups,
		explicitUpstreams: explicit,
		loadUpstreams:     discoverUpstreams,
		nowFn:             time.Now,
		refreshTTL:        dnsRefreshTTL,
		lastRefresh:       lastRefresh,
		verbose:           verbose,
	}
}

func (d *DNSProxy) getUpstreams(forceRefresh bool) []string {
	d.mu.Lock()
	if d.explicitUpstreams {
		ups := slices.Clone(d.upstreams)
		d.mu.Unlock()
		return ups
	}
	nowFn := d.nowFn
	if nowFn == nil {
		nowFn = time.Now
	}
	ttl := d.refreshTTL
	if ttl <= 0 {
		ttl = dnsRefreshTTL
	}
	now := nowFn()
	needRefresh := forceRefresh || len(d.upstreams) == 0 || d.lastRefresh.IsZero() || now.Sub(d.lastRefresh) >= ttl
	loader := d.loadUpstreams
	if !needRefresh || loader == nil {
		ups := slices.Clone(d.upstreams)
		d.mu.Unlock()
		return ups
	}
	d.mu.Unlock()

	// Run host resolver discovery outside the mutex so slow scutil calls do not
	// block concurrent logging or readers.
	fresh := loader()

	d.mu.Lock()
	defer d.mu.Unlock()
	if len(fresh) > 0 {
		d.upstreams = slices.Clone(fresh)
	}
	d.lastRefresh = nowFn()
	return slices.Clone(d.upstreams)
}

func discoverUpstreams() []string {
	var found []string
	seen := make(map[string]bool)
	addIP := func(raw string) {
		raw = strings.TrimSpace(raw)
		if i := strings.IndexByte(raw, '%'); i >= 0 {
			raw = raw[:i]
		}
		addr, err := netip.ParseAddr(raw)
		if err != nil {
			return
		}
		addr = addr.Unmap()
		if !addr.Is4() {
			// Keep upstream UDP forwarder reliably routable from macOS hosts without IPv6 WAN.
			if DefaultPolicy().IsBlockedIP(addr) {
				return
			}
		}
		// Never forward guest queries directly to host loopback stubs, unless public DNS exists;
		// local router IPs (like 192.168.1.1) are common macOS DHCP resolvers when reaching public DNS.
		if addr.IsLoopback() || addr.IsUnspecified() || addr.IsMulticast() {
			return
		}
		hp := net.JoinHostPort(addr.String(), "53")
		if !seen[hp] {
			seen[hp] = true
			found = append(found, hp)
		}
	}

	if out, err := exec.Command("scutil", "--dns").Output(); err == nil {
		sc := bufio.NewScanner(strings.NewReader(string(out)))
		for sc.Scan() {
			line := strings.TrimSpace(sc.Text())
			if rest, ok := strings.CutPrefix(line, "nameserver["); ok {
				if _, after, ok := strings.Cut(rest, ":"); ok {
					addIP(after)
				}
			}
		}
	}
	if b, err := os.ReadFile("/etc/resolv.conf"); err == nil {
		sc := bufio.NewScanner(strings.NewReader(string(b)))
		for sc.Scan() {
			fields := strings.Fields(sc.Text())
			if len(fields) >= 2 && fields[0] == "nameserver" {
				addIP(fields[1])
			}
		}
	}
	if len(found) == 0 {
		return []string{"1.1.1.1:53", "8.8.8.8:53"}
	}
	return found
}

// HandleUDP handles one DNS UDP datagram and returns the filtered DNS response wire bytes.
func (d *DNSProxy) HandleUDP(query []byte) ([]byte, error) {
	if len(query) < 12 || len(query) > dnsMaxPacketBytes {
		return nil, fmt.Errorf("invalid dns query size %d", len(query))
	}
	resp, err := d.exchangeUDP(query)
	if err != nil {
		return d.buildServFail(query), nil
	}
	filtered, blocked := FilterDNSResponse(resp, d.policy)
	if blocked && d.verbose {
		d.logf("[UC-EGRESS] blocked dns-rebind response")
	}
	return filtered, nil
}

// HandleTCP services DNS-over-TCP framing (RFC 7766) on one accepted guest TCP stream.
func (d *DNSProxy) HandleTCP(conn net.Conn) {
	defer conn.Close()
	_ = conn.SetDeadline(time.Now().Add(30 * time.Second))
	var hdr [2]byte
	for {
		if _, err := io.ReadFull(conn, hdr[:]); err != nil {
			return
		}
		qlen := int(binary.BigEndian.Uint16(hdr[:]))
		if qlen < 12 || qlen > dnsMaxTCPBytes {
			return
		}
		query := make([]byte, qlen)
		if _, err := io.ReadFull(conn, query); err != nil {
			return
		}
		resp, err := d.exchangeTCP(query)
		if err != nil {
			resp = d.buildServFail(query)
		} else {
			filtered, blocked := FilterDNSResponse(resp, d.policy)
			if blocked && d.verbose {
				d.logf("[UC-EGRESS] blocked tcp dns-rebind response")
			}
			resp = filtered
		}
		if len(resp) > dnsMaxTCPBytes {
			resp = d.buildServFail(query)
		}
		var outHdr [2]byte
		binary.BigEndian.PutUint16(outHdr[:], uint16(len(resp)))
		if _, err := conn.Write(outHdr[:]); err != nil {
			return
		}
		if _, err := conn.Write(resp); err != nil {
			return
		}
	}
}

func (d *DNSProxy) logf(format string, args ...any) {
	d.mu.Lock()
	defer d.mu.Unlock()
	fmt.Fprintf(os.Stderr, format+"\n", args...)
}

func (d *DNSProxy) dialTimeout() time.Duration {
	if d.upstreamTimeout > 0 {
		return d.upstreamTimeout
	}
	return dnsTimeout
}

func (d *DNSProxy) exchangeUDP(query []byte) ([]byte, error) {
	timeout := d.dialTimeout()
	ups := d.getUpstreams(false)
	resp, err := exchangeUDPList(query, ups, timeout)
	if err == nil || d.explicitUpstreams {
		return resp, err
	}
	// Host network changes (Wi-Fi/VPN handoff) can invalidate cached resolvers
	// before the periodic TTL expires; refresh immediately on lookup failure.
	fresh := d.getUpstreams(true)
	if len(fresh) == 0 || slices.Equal(fresh, ups) {
		return nil, err
	}
	return exchangeUDPList(query, fresh, timeout)
}

func exchangeUDPList(query []byte, upstreams []string, timeout time.Duration) ([]byte, error) {
	var lastErr error
	for _, up := range upstreams {
		c, err := net.DialTimeout("udp", up, timeout)
		if err != nil {
			lastErr = err
			continue
		}
		_ = c.SetDeadline(time.Now().Add(timeout))
		_, err = c.Write(query)
		if err != nil {
			_ = c.Close()
			lastErr = err
			continue
		}
		buf := make([]byte, dnsMaxPacketBytes)
		n, err := c.Read(buf)
		_ = c.Close()
		if err != nil {
			lastErr = err
			continue
		}
		return buf[:n], nil
	}
	if lastErr == nil {
		lastErr = fmt.Errorf("no upstream DNS servers")
	}
	return nil, lastErr
}

func (d *DNSProxy) exchangeTCP(query []byte) ([]byte, error) {
	timeout := d.dialTimeout()
	ups := d.getUpstreams(false)
	resp, err := exchangeTCPList(query, ups, timeout)
	if err == nil || d.explicitUpstreams {
		return resp, err
	}
	fresh := d.getUpstreams(true)
	if len(fresh) == 0 || slices.Equal(fresh, ups) {
		return nil, err
	}
	return exchangeTCPList(query, fresh, timeout)
}

func exchangeTCPList(query []byte, upstreams []string, timeout time.Duration) ([]byte, error) {
	var lastErr error
	for _, up := range upstreams {
		c, err := net.DialTimeout("tcp", up, timeout)
		if err != nil {
			lastErr = err
			continue
		}
		_ = c.SetDeadline(time.Now().Add(timeout))
		var hdr [2]byte
		binary.BigEndian.PutUint16(hdr[:], uint16(len(query)))
		if _, err := c.Write(hdr[:]); err != nil {
			_ = c.Close()
			lastErr = err
			continue
		}
		if _, err := c.Write(query); err != nil {
			_ = c.Close()
			lastErr = err
			continue
		}
		if _, err := io.ReadFull(c, hdr[:]); err != nil {
			_ = c.Close()
			lastErr = err
			continue
		}
		rlen := int(binary.BigEndian.Uint16(hdr[:]))
		if rlen < 12 || rlen > dnsMaxTCPBytes {
			_ = c.Close()
			lastErr = fmt.Errorf("bad upstream tcp dns len %d", rlen)
			continue
		}
		resp := make([]byte, rlen)
		if _, err := io.ReadFull(c, resp); err != nil {
			_ = c.Close()
			lastErr = err
			continue
		}
		_ = c.Close()
		return resp, nil
	}
	if lastErr == nil {
		lastErr = fmt.Errorf("no upstream DNS servers")
	}
	return nil, lastErr
}

func (d *DNSProxy) buildServFail(query []byte) []byte {
	return buildErrorDNS(query, dnsmessage.RCodeServerFailure)
}

func buildErrorDNS(query []byte, rcode dnsmessage.RCode) []byte {
	var p dnsmessage.Parser
	hdr, err := p.Start(query)
	if err != nil {
		out := make([]byte, 12)
		if len(query) >= 2 {
			copy(out[:2], query[:2])
		}
		binary.BigEndian.PutUint16(out[2:4], 0x8180|uint16(rcode))
		return out
	}
	qs, _ := p.AllQuestions()
	b := dnsmessage.NewBuilder(nil, dnsmessage.Header{
		ID:                 hdr.ID,
		Response:           true,
		OpCode:             hdr.OpCode,
		RecursionDesired:   hdr.RecursionDesired,
		RecursionAvailable: true,
		RCode:              rcode,
	})
	b.EnableCompression()
	_ = b.StartQuestions()
	for _, q := range qs {
		_ = b.Question(q)
	}
	out, err := b.Finish()
	if err != nil {
		out := make([]byte, 12)
		if len(query) >= 2 {
			copy(out[:2], query[:2])
		}
		binary.BigEndian.PutUint16(out[2:4], 0x8180|uint16(rcode))
		return out
	}
	return out
}

// FilterDNSResponse removes A/AAAA RRs resolving to blocked IPs and strips blocked
// ipv4hint/ipv6hint parameters from SVCB/HTTPS RRs. If all address answers for an
// A/AAAA query were stripped, it returns RCodeRefused.
func FilterDNSResponse(raw []byte, policy *Policy) ([]byte, bool) {
	if policy == nil {
		return raw, false
	}
	var p dnsmessage.Parser
	hdr, err := p.Start(raw)
	if err != nil {
		policy.BlockedDNSRebind.Add(1)
		return buildErrorDNS(raw, dnsmessage.RCodeServerFailure), true
	}
	questions, err := p.AllQuestions()
	if err != nil {
		policy.BlockedDNSRebind.Add(1)
		return buildErrorDNS(raw, dnsmessage.RCodeServerFailure), true
	}

	b := dnsmessage.NewBuilder(make([]byte, 0, len(raw)+64), hdr)
	b.EnableCompression()
	if err := b.StartQuestions(); err != nil {
		policy.BlockedDNSRebind.Add(1)
		return buildErrorDNS(raw, dnsmessage.RCodeServerFailure), true
	}
	for _, q := range questions {
		if err := b.Question(q); err != nil {
			policy.BlockedDNSRebind.Add(1)
			return buildErrorDNS(raw, dnsmessage.RCodeServerFailure), true
		}
	}

	strippedAddrCount := 0
	keptAddrCount := 0
	anyStripped := false

	processSection := func(startFn func() error, nextFn func() (dnsmessage.ResourceHeader, error), countAddr bool) error {
		if err := startFn(); err != nil {
			return err
		}
		for {
			rh, err := nextFn()
			if err == dnsmessage.ErrSectionDone {
				return nil
			}
			if err != nil {
				return err
			}
			switch rh.Type {
			case dnsmessage.TypeA:
				r, err := p.AResource()
				if err != nil {
					return err
				}
				ip := netip.AddrFrom4(r.A)
				if policy.IsBlockedIP(ip) {
					anyStripped = true
					if countAddr {
						strippedAddrCount++
					}
					continue
				}
				if countAddr {
					keptAddrCount++
				}
				if err := b.AResource(rh, r); err != nil {
					return err
				}
			case dnsmessage.TypeAAAA:
				r, err := p.AAAAResource()
				if err != nil {
					return err
				}
				ip := netip.AddrFrom16(r.AAAA)
				if policy.IsBlockedIP(ip) {
					anyStripped = true
					if countAddr {
						strippedAddrCount++
					}
					continue
				}
				if countAddr {
					keptAddrCount++
				}
				if err := b.AAAAResource(rh, r); err != nil {
					return err
				}
			case dnsmessage.TypeNS:
				r, err := p.NSResource()
				if err != nil {
					return err
				}
				if err := b.NSResource(rh, r); err != nil {
					return err
				}
			case dnsmessage.TypeCNAME:
				r, err := p.CNAMEResource()
				if err != nil {
					return err
				}
				if err := b.CNAMEResource(rh, r); err != nil {
					return err
				}
			case dnsmessage.TypeSOA:
				r, err := p.SOAResource()
				if err != nil {
					return err
				}
				if err := b.SOAResource(rh, r); err != nil {
					return err
				}
			case dnsmessage.TypePTR:
				r, err := p.PTRResource()
				if err != nil {
					return err
				}
				if err := b.PTRResource(rh, r); err != nil {
					return err
				}
			case dnsmessage.TypeMX:
				r, err := p.MXResource()
				if err != nil {
					return err
				}
				if err := b.MXResource(rh, r); err != nil {
					return err
				}
			case dnsmessage.TypeTXT:
				r, err := p.TXTResource()
				if err != nil {
					return err
				}
				if err := b.TXTResource(rh, r); err != nil {
					return err
				}
			case dnsmessage.TypeSRV:
				r, err := p.SRVResource()
				if err != nil {
					return err
				}
				if err := b.SRVResource(rh, r); err != nil {
					return err
				}
			case dnsmessage.TypeOPT:
				r, err := p.OPTResource()
				if err != nil {
					return err
				}
				if err := b.OPTResource(rh, r); err != nil {
					return err
				}
			default:
				r, err := p.UnknownResource()
				if err != nil {
					return err
				}
				if uint16(rh.Type) == typeSVCB || uint16(rh.Type) == typeHTTPS {
					cleaned, hintStripped, ok := filterSVCBHints(r.Data, policy)
					if hintStripped {
						anyStripped = true
					}
					if !ok {
						anyStripped = true
						continue
					}
					r.Data = cleaned
				}
				if err := b.UnknownResource(rh, r); err != nil {
					return err
				}
			}
		}
	}

	if err := processSection(b.StartAnswers, p.AnswerHeader, true); err != nil {
		policy.BlockedDNSRebind.Add(1)
		return buildErrorDNS(raw, dnsmessage.RCodeServerFailure), true
	}
	if err := processSection(b.StartAuthorities, p.AuthorityHeader, false); err != nil {
		policy.BlockedDNSRebind.Add(1)
		return buildErrorDNS(raw, dnsmessage.RCodeServerFailure), true
	}
	if err := processSection(b.StartAdditionals, p.AdditionalHeader, false); err != nil {
		policy.BlockedDNSRebind.Add(1)
		return buildErrorDNS(raw, dnsmessage.RCodeServerFailure), true
	}

	isAddrQuery := false
	for _, q := range questions {
		if q.Type == dnsmessage.TypeA || q.Type == dnsmessage.TypeAAAA {
			isAddrQuery = true
		}
	}
	if isAddrQuery && strippedAddrCount > 0 && keptAddrCount == 0 {
		policy.BlockedDNSRebind.Add(1)
		return buildErrorDNS(raw, dnsmessage.RCodeRefused), true
	}

	out, err := b.Finish()
	if err != nil {
		policy.BlockedDNSRebind.Add(1)
		return buildErrorDNS(raw, dnsmessage.RCodeServerFailure), true
	}
	if anyStripped {
		policy.BlockedDNSRebind.Add(1)
	} else {
		policy.AllowedDNS.Add(1)
	}
	return out, anyStripped
}

// filterSVCBHints parses RFC 9460 SVCB/HTTPS RDATA and strips forbidden IPs from
// SvcParam keys 4 (ipv4hint) and 6 (ipv6hint). Returns (newData, strippedAny, valid).
func filterSVCBHints(data []byte, policy *Policy) ([]byte, bool, bool) {
	if len(data) < 3 {
		return nil, false, false
	}
	pos := 2 // SvcPriority
	// Walk uncompressed TargetName labels per RFC 9460 section 2.2.
	for {
		if pos >= len(data) {
			return nil, false, false
		}
		llen := int(data[pos])
		pos++
		if llen == 0 {
			break
		}
		if llen >= 64 || pos+llen > len(data) {
			return nil, false, false
		}
		pos += llen
	}
	out := make([]byte, pos, len(data))
	copy(out, data[:pos])
	stripped := false
	for pos < len(data) {
		if pos+4 > len(data) {
			return nil, stripped, false
		}
		key := binary.BigEndian.Uint16(data[pos : pos+2])
		vlen := int(binary.BigEndian.Uint16(data[pos+2 : pos+4]))
		pos += 4
		if pos+vlen > len(data) {
			return nil, stripped, false
		}
		val := data[pos : pos+vlen]
		pos += vlen

		switch key {
		case 4: // ipv4hint
			if vlen == 0 || vlen%4 != 0 {
				return nil, stripped, false
			}
			var kept []byte
			for i := 0; i < vlen; i += 4 {
				var ip4 [4]byte
				copy(ip4[:], val[i:i+4])
				if policy.IsBlockedIP(netip.AddrFrom4(ip4)) {
					stripped = true
					continue
				}
				kept = append(kept, val[i:i+4]...)
			}
			if len(kept) > 0 {
				var kh [4]byte
				binary.BigEndian.PutUint16(kh[0:2], key)
				binary.BigEndian.PutUint16(kh[2:4], uint16(len(kept)))
				out = append(out, kh[:]...)
				out = append(out, kept...)
			}
		case 6: // ipv6hint
			if vlen == 0 || vlen%16 != 0 {
				return nil, stripped, false
			}
			var kept []byte
			for i := 0; i < vlen; i += 16 {
				var ip6 [16]byte
				copy(ip6[:], val[i:i+16])
				if policy.IsBlockedIP(netip.AddrFrom16(ip6)) {
					stripped = true
					continue
				}
				kept = append(kept, val[i:i+16]...)
			}
			if len(kept) > 0 {
				var kh [4]byte
				binary.BigEndian.PutUint16(kh[0:2], key)
				binary.BigEndian.PutUint16(kh[2:4], uint16(len(kept)))
				out = append(out, kh[:]...)
				out = append(out, kept...)
			}
		default:
			var kh [4]byte
			binary.BigEndian.PutUint16(kh[0:2], key)
			binary.BigEndian.PutUint16(kh[2:4], uint16(vlen))
			out = append(out, kh[:]...)
			out = append(out, val...)
		}
	}
	return out, stripped, true
}
