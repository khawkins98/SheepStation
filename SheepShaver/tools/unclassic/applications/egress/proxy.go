package main

import (
	"context"
	"fmt"
	"io"
	"net"
	"net/netip"
	"os"
	"sync"
	"time"

	"gvisor.dev/gvisor/pkg/tcpip"
	"gvisor.dev/gvisor/pkg/tcpip/adapters/gonet"
	"gvisor.dev/gvisor/pkg/tcpip/header"
	"gvisor.dev/gvisor/pkg/tcpip/network/arp"
	"gvisor.dev/gvisor/pkg/tcpip/network/ipv4"
	"gvisor.dev/gvisor/pkg/tcpip/stack"
	"gvisor.dev/gvisor/pkg/tcpip/transport/icmp"
	"gvisor.dev/gvisor/pkg/tcpip/transport/tcp"
	"gvisor.dev/gvisor/pkg/tcpip/transport/udp"
	"gvisor.dev/gvisor/pkg/waiter"
)

const (
	nicID          = tcpip.NICID(1)
	maxTCPFlows    = 256
	maxUDPFlows    = 256
	tcpDialTimeout = 15 * time.Second
	udpIdleTimeout = 60 * time.Second
)

// Proxy terminates guest L2/L3/L4 Ethernet traffic via gVisor and enforces Policy
// before opening any host socket.
type Proxy struct {
	policy  *Policy
	dns     *DNSProxy
	bridge  *StreamBridge
	stack   *stack.Stack
	verbose bool

	tcpSem chan struct{}
	udpMu  sync.Mutex
	udpNat map[udpFlowKey]struct{}
	logMu  sync.Mutex

	// Optional unexported dial hooks for in-process testing (nil in production).
	dialTCP func(ctx context.Context, addrPort netip.AddrPort) (net.Conn, error)
	dialUDP func(addrPort netip.AddrPort) (net.Conn, error)
}

type udpFlowKey struct {
	src netip.AddrPort
	dst netip.AddrPort
}

// NewProxy constructs a gVisor-backed egress firewall on rw.
func NewProxy(rw io.ReadWriteCloser, policy *Policy, dns *DNSProxy, verbose bool) (*Proxy, error) {
	if policy == nil {
		policy = DefaultPolicy()
	}
	if dns == nil {
		dns = NewDNSProxy(policy, nil, verbose)
	}
	s := stack.New(stack.Options{
		NetworkProtocols: []stack.NetworkProtocolFactory{
			ipv4.NewProtocol,
			arp.NewProtocol,
		},
		TransportProtocols: []stack.TransportProtocolFactory{
			tcp.NewProtocol,
			udp.NewProtocol,
			icmp.NewProtocol4,
		},
	})

	bridge := NewStreamBridge(rw, 1500)
	if err := s.CreateNIC(nicID, bridge.LinkEndpoint()); err != nil {
		return nil, fmt.Errorf("CreateNIC: %v", err)
	}
	if err := s.AddProtocolAddress(nicID, tcpip.ProtocolAddress{
		Protocol:          ipv4.ProtocolNumber,
		AddressWithPrefix: netip.PrefixFrom(gatewayIP, 24),
	}, stack.AddressProperties{}); err != nil {
		return nil, fmt.Errorf("AddProtocolAddress: %v", err)
	}
	if err := s.SetPromiscuousMode(nicID, true); err != nil {
		return nil, fmt.Errorf("SetPromiscuousMode: %v", err)
	}
	if err := s.SetSpoofing(nicID, true); err != nil {
		return nil, fmt.Errorf("SetSpoofing: %v", err)
	}
	s.SetRouteTable([]tcpip.Route{{
		Destination: header.IPv4EmptySubnet,
		NIC:         nicID,
	}})

	p := &Proxy{
		policy:  policy,
		dns:     dns,
		bridge:  bridge,
		stack:   s,
		verbose: verbose,
		tcpSem:  make(chan struct{}, maxTCPFlows),
		udpNat:  make(map[udpFlowKey]struct{}),
	}
	s.SetTransportProtocolHandler(tcp.ProtocolNumber, tcp.NewForwarder(s, 0, maxTCPFlows, p.handleTCP).HandlePacket)
	s.SetTransportProtocolHandler(udp.ProtocolNumber, udp.NewForwarder(s, p.handleUDP).HandlePacket)
	return p, nil
}

// Run runs the proxy until ctx cancels or the stream closes.
func (p *Proxy) Run(ctx context.Context) error {
	defer p.stack.Close()
	return p.bridge.Run(ctx)
}

func (p *Proxy) logf(format string, args ...any) {
	p.logMu.Lock()
	defer p.logMu.Unlock()
	fmt.Fprintf(os.Stderr, format+"\n", args...)
}

func (p *Proxy) handleTCP(r *tcp.ForwarderRequest) {
	id := r.ID()
	dstIP := id.Local.Addr().Unmap()
	dstPort := id.Local.Port()
	if !dstIP.IsValid() || dstPort == 0 {
		p.policy.BlockedTCP.Add(1)
		r.Complete(true)
		return
	}

	isDNS := dstIP == gatewayIP && dstPort == 53
	if !isDNS {
		if err := p.policy.CheckDial(dstIP); err != nil {
			p.policy.BlockedTCP.Add(1)
			if p.verbose {
				p.logf("[UC-EGRESS] blocked tcp %s:%d", dstIP, dstPort)
			}
			r.Complete(true)
			return
		}
	}

	select {
	case p.tcpSem <- struct{}{}:
	default:
		p.policy.BlockedTCP.Add(1)
		r.Complete(true)
		return
	}

	var wq waiter.Queue
	ep, tErr := r.CreateEndpoint(&wq)
	if tErr != nil {
		<-p.tcpSem
		r.Complete(true)
		return
	}
	r.Complete(false)

	go func() {
		defer func() { <-p.tcpSem }()
		guestConn := gonet.NewTCPConn(&wq, ep)
		defer guestConn.Close()

		if isDNS {
			p.policy.AllowedDNS.Add(1)
			p.dns.HandleTCP(guestConn)
			return
		}

		target := net.JoinHostPort(dstIP.String(), fmt.Sprintf("%d", dstPort))
		var hostConn net.Conn
		var err error
		if p.dialTCP != nil {
			ctx, cancel := context.WithTimeout(context.Background(), tcpDialTimeout)
			hostConn, err = p.dialTCP(ctx, netip.AddrPortFrom(dstIP, dstPort))
			cancel()
		} else {
			dialer := &net.Dialer{
				Timeout: tcpDialTimeout,
				Control: p.policy.DialControl,
			}
			hostConn, err = dialer.Dial("tcp", target)
		}
		if err != nil {
			return
		}
		p.policy.AllowedTCP.Add(1)
		defer hostConn.Close()

		const tcpIdleTimeout = 5 * time.Minute
		var wg sync.WaitGroup
		wg.Add(2)
		relay := func(dst io.Writer, src net.Conn, closeOther func()) {
			defer wg.Done()
			buf := make([]byte, 32*1024)
			for {
				_ = src.SetReadDeadline(time.Now().Add(tcpIdleTimeout))
				nr, rerr := src.Read(buf)
				if nr > 0 {
					nw, werr := dst.Write(buf[:nr])
					if werr != nil || nw != nr {
						_ = hostConn.Close()
						_ = guestConn.Close()
						return
					}
				}
				if rerr != nil {
					if ne, ok := rerr.(net.Error); ok && ne.Timeout() {
						_ = hostConn.Close()
						_ = guestConn.Close()
						return
					}
					break
				}
			}
			if closeOther != nil {
				closeOther()
			}
		}
		go relay(hostConn, guestConn, func() {
			if tc, ok := hostConn.(*net.TCPConn); ok {
				_ = tc.CloseWrite()
			}
		})
		go relay(guestConn, hostConn, func() {
			_ = guestConn.CloseWrite()
		})
		wg.Wait()
	}()
}

func (p *Proxy) handleUDP(r *udp.ForwarderRequest) bool {
	id := r.ID()
	dstIP := id.Local.Addr().Unmap()
	dstPort := id.Local.Port()
	if !dstIP.IsValid() || dstPort == 0 {
		p.policy.BlockedUDP.Add(1)
		return true
	}

	isDNS := dstIP == gatewayIP && dstPort == 53
	if !isDNS {
		if err := p.policy.CheckDial(dstIP); err != nil {
			p.policy.BlockedUDP.Add(1)
			if p.verbose {
				p.logf("[UC-EGRESS] blocked udp %s:%d", dstIP, dstPort)
			}
			return true
		}
	}

	key := udpFlowKey{src: id.Remote, dst: id.Local}
	p.udpMu.Lock()
	if _, exists := p.udpNat[key]; exists || len(p.udpNat) >= maxUDPFlows {
		p.udpMu.Unlock()
		return true
	}
	p.udpNat[key] = struct{}{}
	p.udpMu.Unlock()

	var wq waiter.Queue
	ep, err := r.CreateEndpoint(&wq)
	if err != nil {
		p.udpMu.Lock()
		delete(p.udpNat, key)
		p.udpMu.Unlock()
		return true
	}
	guestConn := gonet.NewUDPConn(&wq, ep)

	go func() {
		defer func() {
			_ = guestConn.Close()
			p.udpMu.Lock()
			delete(p.udpNat, key)
			p.udpMu.Unlock()
		}()

		if isDNS {
			p.serveUDPDNS(guestConn)
			return
		}

		if err := p.policy.CheckDial(dstIP); err != nil {
			p.policy.BlockedUDP.Add(1)
			return
		}
		var hostConn net.Conn
		var err error
		if p.dialUDP != nil {
			hostConn, err = p.dialUDP(netip.AddrPortFrom(dstIP, dstPort))
		} else {
			raddr := &net.UDPAddr{IP: dstIP.AsSlice(), Port: int(dstPort)}
			hostConn, err = net.DialUDP("udp", nil, raddr)
		}
		if err != nil {
			return
		}
		defer hostConn.Close()
		p.policy.AllowedUDP.Add(1)

		var closeOnce sync.Once
		closeBoth := func() {
			closeOnce.Do(func() {
				_ = guestConn.Close()
				_ = hostConn.Close()
			})
		}
		var wg sync.WaitGroup
		wg.Add(2)
		go func() {
			defer wg.Done()
			defer closeBoth()
			buf := make([]byte, header.UDPMaximumSize)
			for {
				_ = guestConn.SetReadDeadline(time.Now().Add(udpIdleTimeout))
				n, err := guestConn.Read(buf)
				if err != nil {
					return
				}
				_ = hostConn.SetWriteDeadline(time.Now().Add(udpIdleTimeout))
				if _, err := hostConn.Write(buf[:n]); err != nil {
					return
				}
			}
		}()
		go func() {
			defer wg.Done()
			defer closeBoth()
			buf := make([]byte, header.UDPMaximumSize)
			for {
				_ = hostConn.SetReadDeadline(time.Now().Add(udpIdleTimeout))
				n, err := hostConn.Read(buf)
				if err != nil {
					return
				}
				_ = guestConn.SetWriteDeadline(time.Now().Add(udpIdleTimeout))
				if _, err := guestConn.Write(buf[:n]); err != nil {
					return
				}
			}
		}()
		wg.Wait()
	}()
	return true
}

func (p *Proxy) serveUDPDNS(guestConn *gonet.UDPConn) {
	buf := make([]byte, dnsMaxPacketBytes)
	for {
		_ = guestConn.SetReadDeadline(time.Now().Add(udpIdleTimeout))
		n, err := guestConn.Read(buf)
		if err != nil {
			return
		}
		resp, err := p.dns.HandleUDP(buf[:n])
		if err != nil {
			continue
		}
		_ = guestConn.SetWriteDeadline(time.Now().Add(udpIdleTimeout))
		_, _ = guestConn.Write(resp)
	}
}
