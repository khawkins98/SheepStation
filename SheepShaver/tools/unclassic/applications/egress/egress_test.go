package main

import (
	"context"
	"encoding/binary"
	"fmt"
	"io"
	"net"
	"net/netip"
	"strings"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	"golang.org/x/net/dns/dnsmessage"
	"gvisor.dev/gvisor/pkg/tcpip"
	"gvisor.dev/gvisor/pkg/tcpip/adapters/gonet"
	"gvisor.dev/gvisor/pkg/tcpip/header"
	"gvisor.dev/gvisor/pkg/tcpip/link/channel"
	"gvisor.dev/gvisor/pkg/tcpip/link/ethernet"
	"gvisor.dev/gvisor/pkg/tcpip/network/arp"
	"gvisor.dev/gvisor/pkg/tcpip/network/ipv4"
	"gvisor.dev/gvisor/pkg/tcpip/stack"
	"gvisor.dev/gvisor/pkg/tcpip/transport/tcp"
	"gvisor.dev/gvisor/pkg/tcpip/transport/udp"
	"gvisor.dev/gvisor/pkg/buffer"
)

func TestPolicyIsBlockedIP(t *testing.T) {
	p := DefaultPolicy()
	cases := []struct {
		ip      string
		blocked bool
	}{
		{"127.0.0.1", true},
		{"127.255.255.254", true},
		{"::1", true},
		{"::ffff:127.0.0.1", true},
		{"0.0.0.0", true},
		{"0.1.2.3", true},
		{"::", true},
		{"10.0.0.1", true},
		{"10.0.2.2", true},
		{"172.16.0.1", true},
		{"172.31.255.255", true},
		{"172.15.255.255", false},
		{"172.32.0.1", false},
		{"192.168.0.1", true},
		{"192.168.127.1", true},
		{"169.254.169.254", true},
		{"fe80::1", true},
		{"100.64.0.1", true},
		{"100.127.255.254", true},
		{"100.128.0.1", false},
		{"fc00::1", true},
		{"fd12:3456:789a::1", true},
		{"224.0.0.1", true},
		{"ff02::1", true},
		{"240.0.0.1", true},
		{"198.18.0.1", true},
		{"2001:db8::1", true},
		{"::ffff:10.0.2.2", true},
		{"::ffff:169.254.169.254", true},
		{"::ffff:100.64.0.1", true},
		{"::ffff:1.1.1.1", false},
		{"1.1.1.1", false},
		{"8.8.8.8", false},
		{"93.184.216.34", false},
		{"2606:4700:4700::1111", false},
	}
	for _, tc := range cases {
		addr := netip.MustParseAddr(tc.ip)
		got := p.IsBlockedIP(addr)
		if got != tc.blocked {
			t.Fatalf("IsBlockedIP(%q) = %v, want %v", tc.ip, got, tc.blocked)
		}
	}
	if !p.IsBlockedIP(netip.Addr{}) {
		t.Fatal("expected invalid Addr to be blocked")
	}
}

func buildDNSResp(t *testing.T, qname string, qtype dnsmessage.Type, addRRs func(*dnsmessage.Builder)) []byte {
	t.Helper()
	name := dnsmessage.MustNewName(qname)
	b := dnsmessage.NewBuilder(nil, dnsmessage.Header{ID: 0x1234, Response: true, RecursionDesired: true, RecursionAvailable: true})
	_ = b.StartQuestions()
	_ = b.Question(dnsmessage.Question{Name: name, Type: qtype, Class: dnsmessage.ClassINET})
	_ = b.StartAnswers()
	addRRs(&b)
	raw, err := b.Finish()
	if err != nil {
		t.Fatalf("Finish DNS resp: %v", err)
	}
	return raw
}

func TestFilterDNSResponse(t *testing.T) {
	p := DefaultPolicy()

	// 1. All private A records -> REFUSED + BlockedDNSRebind++.
	privA := buildDNSResp(t, "rebind.test.", dnsmessage.TypeA, func(b *dnsmessage.Builder) {
		_ = b.AResource(
			dnsmessage.ResourceHeader{Name: dnsmessage.MustNewName("rebind.test."), Type: dnsmessage.TypeA, Class: dnsmessage.ClassINET, TTL: 60},
			dnsmessage.AResource{A: [4]byte{127, 0, 0, 1}},
		)
	})
	out, blocked := FilterDNSResponse(privA, p)
	if !blocked {
		t.Fatal("expected private A response to be blocked")
	}
	var pr dnsmessage.Parser
	h, err := pr.Start(out)
	if err != nil || h.RCode != dnsmessage.RCodeRefused {
		t.Fatalf("expected RCodeRefused, got rcode=%v err=%v", h.RCode, err)
	}

	// 2. All private AAAA -> REFUSED.
	privAAAA := buildDNSResp(t, "v6.test.", dnsmessage.TypeAAAA, func(b *dnsmessage.Builder) {
		var ip [16]byte
		ip[15] = 1
		_ = b.AAAAResource(
			dnsmessage.ResourceHeader{Name: dnsmessage.MustNewName("v6.test."), Type: dnsmessage.TypeAAAA, Class: dnsmessage.ClassINET, TTL: 60},
			dnsmessage.AAAAResource{AAAA: ip},
		)
	})
	out, blocked = FilterDNSResponse(privAAAA, p)
	if !blocked {
		t.Fatal("expected ::1 AAAA to be blocked")
	}
	h, err = pr.Start(out)
	if err != nil || h.RCode != dnsmessage.RCodeRefused {
		t.Fatalf("expected RCodeRefused for AAAA, got %v err=%v", h.RCode, err)
	}

	// 3. Mixed public + private A -> private dropped, public preserved, RCodeSuccess.
	mixed := buildDNSResp(t, "mix.test.", dnsmessage.TypeA, func(b *dnsmessage.Builder) {
		nm := dnsmessage.MustNewName("mix.test.")
		_ = b.AResource(dnsmessage.ResourceHeader{Name: nm, Type: dnsmessage.TypeA, Class: dnsmessage.ClassINET, TTL: 60}, dnsmessage.AResource{A: [4]byte{10, 0, 2, 2}})
		_ = b.AResource(dnsmessage.ResourceHeader{Name: nm, Type: dnsmessage.TypeA, Class: dnsmessage.ClassINET, TTL: 60}, dnsmessage.AResource{A: [4]byte{93, 184, 216, 34}})
	})
	out, blocked = FilterDNSResponse(mixed, p)
	if !blocked {
		t.Fatal("expected stripped flag for mixed response")
	}
	h, _ = pr.Start(out)
	if h.RCode != dnsmessage.RCodeSuccess {
		t.Fatalf("expected RCodeSuccess for mixed response, got %v", h.RCode)
	}
	_, _ = pr.AllQuestions()
	var gotIPs []string
	for {
		rh, err := pr.AnswerHeader()
		if err == dnsmessage.ErrSectionDone {
			break
		}
		if err != nil {
			t.Fatalf("AnswerHeader: %v", err)
		}
		ar, err := pr.AResource()
		if err != nil {
			t.Fatalf("AResource: %v", err)
		}
		gotIPs = append(gotIPs, netip.AddrFrom4(ar.A).String())
		_ = rh
	}
	if len(gotIPs) != 1 || gotIPs[0] != "93.184.216.34" {
		t.Fatalf("unexpected filtered mixed A answers: %v", gotIPs)
	}

	// 4. HTTPS (65) RR with ipv4hint mixed private+public -> only public hint remains.
	rdata := []byte{
		0, 1, // SvcPriority 1
		0,    // TargetName "."
		0, 4, 0, 8, 127, 0, 0, 1, 1, 1, 1, 1, // ipv4hint: 127.0.0.1, 1.1.1.1
		0, 6, 0, 16, 0xfd, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, // ipv6hint: fd00::1
	}
	httpsResp := buildDNSResp(t, "svc.test.", dnsmessage.Type(typeHTTPS), func(b *dnsmessage.Builder) {
		_ = b.UnknownResource(
			dnsmessage.ResourceHeader{Name: dnsmessage.MustNewName("svc.test."), Type: dnsmessage.Type(typeHTTPS), Class: dnsmessage.ClassINET, TTL: 60},
			dnsmessage.UnknownResource{Type: dnsmessage.Type(typeHTTPS), Data: rdata},
		)
	})
	out, blocked = FilterDNSResponse(httpsResp, p)
	if !blocked {
		t.Fatal("expected blocked hints inside HTTPS RR to be stripped")
	}
	_, _ = pr.Start(out)
	_, _ = pr.AllQuestions()
	rh, err := pr.AnswerHeader()
	if err != nil || uint16(rh.Type) != typeHTTPS {
		t.Fatalf("expected HTTPS answer, got %v err=%v", rh, err)
	}
	ur, err := pr.UnknownResource()
	if err != nil {
		t.Fatalf("UnknownResource: %v", err)
	}
	wantSuffix := []byte{0, 1, 0, 0, 4, 0, 4, 1, 1, 1, 1}
	if string(ur.Data) != string(wantSuffix) {
		t.Fatalf("HTTPS hints mismatch: got %x want %x", ur.Data, wantSuffix)
	}
}

func TestDHCPResponder(t *testing.T) {
	buildDHCP := func(msgType byte) []byte {
		pay := make([]byte, 300)
		pay[0] = 1
		pay[1] = 1
		pay[2] = 6
		binary.BigEndian.PutUint32(pay[4:8], 0xdeadbeef)
		copy(pay[28:34], []byte{0x5a, 0x94, 0xef, 0xe4, 0x0c, 0xee})
		copy(pay[236:240], dhcpMagicCookie[:])
		pay[240] = 53
		pay[241] = 1
		pay[242] = msgType
		pay[243] = 255

		frame := make([]byte, 14+20+8+len(pay))
		copy(frame[0:6], []byte{0xff, 0xff, 0xff, 0xff, 0xff, 0xff})
		copy(frame[6:12], []byte{0x5a, 0x94, 0xef, 0xe4, 0x0c, 0xee})
		binary.BigEndian.PutUint16(frame[12:14], 0x0800)
		frame[14] = 0x45
		binary.BigEndian.PutUint16(frame[16:18], uint16(20+8+len(pay)))
		frame[23] = 17
		binary.BigEndian.PutUint16(frame[34:36], 68)
		binary.BigEndian.PutUint16(frame[36:38], 67)
		binary.BigEndian.PutUint16(frame[38:40], uint16(8+len(pay)))
		copy(frame[42:], pay)
		return frame
	}

	for _, tc := range []struct{ req, want byte }{{dhcpDiscover, dhcpOffer}, {dhcpRequest, dhcpAck}} {
		reply, ok := maybeHandleDHCP(buildDHCP(tc.req))
		if !ok {
			t.Fatalf("expected DHCP msgType=%d reply", tc.req)
		}
		dhcp := reply[42:]
		if [4]byte(dhcp[16:20]) != guestIP.As4() {
			t.Fatalf("assigned yiaddr %v != %v", dhcp[16:20], guestIP)
		}
		if dhcp[242] != tc.want {
			t.Fatalf("reply DHCP option 53 = %d, want %d", dhcp[242], tc.want)
		}
	}
}

type netConnRWC struct {
	net.Conn
}

func TestProxyBlocksPrivateAndAllowsPublicStream(t *testing.T) {
	var forbiddenHits atomic.Int64
	forbLn, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	defer forbLn.Close()
	forbPort := forbLn.Addr().(*net.TCPAddr).Port
	go func() {
		for {
			c, err := forbLn.Accept()
			if err != nil {
				return
			}
			forbiddenHits.Add(1)
			_ = c.Close()
		}
	}()

	echoTCPLn, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	defer echoTCPLn.Close()
	go func() {
		for {
			c, err := echoTCPLn.Accept()
			if err != nil {
				return
			}
			go func(cc net.Conn) {
				defer cc.Close()
				_, _ = io.Copy(cc, cc)
			}(c)
		}
	}()

	udpEchoHost, err := net.ListenPacket("udp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	defer udpEchoHost.Close()
	go func() {
		buf := make([]byte, 2048)
		for {
			n, addr, err := udpEchoHost.ReadFrom(buf)
			if err != nil {
				return
			}
			_, _ = udpEchoHost.WriteTo(buf[:n], addr)
		}
	}()

	// Upstream UDP DNS server that returns one public and one rebinding answer.
	upDNS, err := net.ListenPacket("udp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	defer upDNS.Close()
	go func() {
		buf := make([]byte, 2048)
		for {
			n, addr, err := upDNS.ReadFrom(buf)
			if err != nil {
				return
			}
			var p dnsmessage.Parser
			h, err := p.Start(buf[:n])
			if err != nil {
				continue
			}
			qs, _ := p.AllQuestions()
			if len(qs) == 0 {
				continue
			}
			ipBytes := [4]byte{93, 184, 216, 34}
			if strings.Contains(qs[0].Name.String(), "rebind") {
				ipBytes = [4]byte{169, 254, 169, 254}
			}
			b := dnsmessage.NewBuilder(nil, dnsmessage.Header{ID: h.ID, Response: true, RecursionDesired: h.RecursionDesired, RecursionAvailable: true})
			_ = b.StartQuestions()
			_ = b.Question(qs[0])
			_ = b.StartAnswers()
			_ = b.AResource(dnsmessage.ResourceHeader{Name: qs[0].Name, Type: dnsmessage.TypeA, Class: dnsmessage.ClassINET, TTL: 60}, dnsmessage.AResource{A: ipBytes})
			resp, _ := b.Finish()
			_, _ = upDNS.WriteTo(resp, addr)
		}
	}()

	// Use strict DefaultPolicy (zero exceptions!) for the entire live stack test:
	// redirect only post-policy public IP 93.184.216.34 to our local test echo server.
	pol := DefaultPolicy()
	dnsProxy := NewDNSProxy(pol, []string{upDNS.LocalAddr().String()}, false)
	proxyConn, guestWireConn := net.Pipe()
	proxy, err := NewProxy(netConnRWC{proxyConn}, pol, dnsProxy, false)
	if err != nil {
		t.Fatal(err)
	}
	publicTestIP := netip.MustParseAddr("93.184.216.34")
	proxy.dialTCP = func(ctx context.Context, ap netip.AddrPort) (net.Conn, error) {
		if ap.Addr() != publicTestIP {
			return nil, fmt.Errorf("unexpected target %s", ap)
		}
		var d net.Dialer
		return d.DialContext(ctx, "tcp", echoTCPLn.Addr().String())
	}
	proxy.dialUDP = func(ap netip.AddrPort) (net.Conn, error) {
		if ap.Addr() != publicTestIP {
			return nil, fmt.Errorf("unexpected udp target %s", ap)
		}
		return net.Dial("udp", udpEchoHost.LocalAddr().String())
	}

	ctx, cancel := context.WithCancel(context.Background())
	proxyErr := make(chan error, 1)
	go func() { proxyErr <- proxy.Run(ctx) }()

	guestMAC := tcpip.LinkAddress([]byte{0x5a, 0x94, 0xef, 0xe4, 0x0c, 0xee})
	guestCh := channel.New(256, 1500+14, guestMAC)
	guestEth := ethernet.New(guestCh)
	gs := stack.New(stack.Options{
		NetworkProtocols:   []stack.NetworkProtocolFactory{ipv4.NewProtocol, arp.NewProtocol},
		TransportProtocols: []stack.TransportProtocolFactory{tcp.NewProtocol, udp.NewProtocol},
	})
	if err := gs.CreateNIC(1, guestEth); err != nil {
		t.Fatal(err)
	}
	if err := gs.AddProtocolAddress(1, tcpip.ProtocolAddress{
		Protocol:          ipv4.ProtocolNumber,
		AddressWithPrefix: netip.PrefixFrom(guestIP, 24),
	}, stack.AddressProperties{}); err != nil {
		t.Fatal(err)
	}
	gs.SetRouteTable([]tcpip.Route{{Destination: header.IPv4EmptySubnet, Gateway: gatewayIP, NIC: 1}})

	var wg sync.WaitGroup
	wg.Add(2)
	go func() {
		defer wg.Done()
		for {
			pkt := guestCh.ReadContext(ctx)
			if pkt == nil {
				return
			}
			b := pkt.ToBuffer()
			frame := b.Flatten()
			b.Release()
			pkt.DecRef()
			var hdr [4]byte
			binary.BigEndian.PutUint32(hdr[:], uint32(len(frame)))
			if _, err := guestWireConn.Write(hdr[:]); err != nil {
				return
			}
			if _, err := guestWireConn.Write(frame); err != nil {
				return
			}
		}
	}()
	go func() {
		defer wg.Done()
		var hdr [4]byte
		for {
			if _, err := io.ReadFull(guestWireConn, hdr[:]); err != nil {
				return
			}
			n := binary.BigEndian.Uint32(hdr[:])
			frame := make([]byte, n)
			if _, err := io.ReadFull(guestWireConn, frame); err != nil {
				return
			}
			pkt := stack.NewPacketBuffer(stack.PacketBufferOptions{Payload: buffer.MakeWithData(frame)})
			guestCh.InjectInbound(0, pkt)
			pkt.DecRef()
		}
	}()

	// 1. Blocked non-loopback targets fail closed immediately with TCP RST (no martian delay).
	blockedTargets := []struct {
		ip   [4]byte
		port uint16
	}{
		{[4]byte{10, 0, 2, 2}, uint16(forbPort)},
		{[4]byte{169, 254, 169, 254}, 80},
		{[4]byte{192, 168, 127, 1}, 80},
		{[4]byte{100, 64, 0, 1}, 80},
	}
	for _, bt := range blockedTargets {
		c, err := gonet.DialTCP(gs, tcpip.FullAddress{
			NIC:  1,
			Addr: netip.AddrFrom4(bt.ip),
			Port: bt.port,
		}, ipv4.ProtocolNumber)
		if err == nil {
			_ = c.Close()
			t.Fatalf("expected TCP dial to blocked %v:%d to fail", bt.ip, bt.port)
		}
	}
	if err := pol.CheckDial(netip.MustParseAddr("127.0.0.1")); err == nil {
		t.Fatal("expected CheckDial(127.0.0.1) to fail")
	}
	if err := pol.DialControl("tcp", fmt.Sprintf("127.0.0.1:%d", forbPort), nil); err == nil {
		t.Fatal("expected DialControl(127.0.0.1) to fail")
	}
	if hits := forbiddenHits.Load(); hits != 0 {
		t.Fatalf("expected 0 hits on blocked 127.0.0.1 listener, got %d", hits)
	}
	if pol.BlockedTCP.Load() < uint64(len(blockedTargets)) {
		t.Fatalf("expected >=%d BlockedTCP, got %d", len(blockedTargets), pol.BlockedTCP.Load())
	}

	// 2. Public TCP (93.184.216.34:80) passes DefaultPolicy and echoes cleanly.
	tc, err := gonet.DialTCP(gs, tcpip.FullAddress{
		NIC:  1,
		Addr: publicTestIP,
		Port: 80,
	}, ipv4.ProtocolNumber)
	if err != nil {
		t.Fatalf("allowed public TCP dial failed: %v", err)
	}
	msg := "hello-egress-tcp"
	if _, err := io.WriteString(tc, msg); err != nil {
		t.Fatal(err)
	}
	_ = tc.CloseWrite()
	gotTCP, err := io.ReadAll(tc)
	_ = tc.Close()
	if err != nil || string(gotTCP) != msg {
		t.Fatalf("TCP echo = %q err=%v, want %q", string(gotTCP), err, msg)
	}

	// 3. Public UDP (93.184.216.34:5353) passes DefaultPolicy and echoes cleanly.
	uc, err := gonet.DialUDP(gs, nil, &tcpip.FullAddress{
		NIC:  1,
		Addr: publicTestIP,
		Port: 5353,
	}, ipv4.ProtocolNumber)
	if err != nil {
		t.Fatalf("DialUDP public: %v", err)
	}
	if _, err := uc.Write([]byte("ping-udp")); err != nil {
		t.Fatal(err)
	}
	_ = uc.SetReadDeadline(time.Now().Add(3 * time.Second))
	ubuf := make([]byte, 64)
	un, err := uc.Read(ubuf)
	_ = uc.Close()
	if err != nil || string(ubuf[:un]) != "ping-udp" {
		t.Fatalf("UDP echo = %q err=%v", string(ubuf[:un]), err)
	}

	// 4. DNS proxy on 192.168.127.1:53 passes public.test and refuses rebind.test.
	dnsConn, err := gonet.DialUDP(gs, nil, &tcpip.FullAddress{
		NIC:  1,
		Addr: gatewayIP,
		Port: 53,
	}, ipv4.ProtocolNumber)
	if err != nil {
		t.Fatal(err)
	}
	queryDomain := func(dom string) dnsmessage.RCode {
		t.Helper()
		b := dnsmessage.NewBuilder(nil, dnsmessage.Header{ID: 77, RecursionDesired: true})
		_ = b.StartQuestions()
		_ = b.Question(dnsmessage.Question{Name: dnsmessage.MustNewName(dom), Type: dnsmessage.TypeA, Class: dnsmessage.ClassINET})
		q, _ := b.Finish()
		if _, err := dnsConn.Write(q); err != nil {
			t.Fatal(err)
		}
		_ = dnsConn.SetReadDeadline(time.Now().Add(3 * time.Second))
		rbuf := make([]byte, 1024)
		rn, err := dnsConn.Read(rbuf)
		if err != nil {
			t.Fatal(err)
		}
		var p dnsmessage.Parser
		h, err := p.Start(rbuf[:rn])
		if err != nil {
			t.Fatal(err)
		}
		return h.RCode
	}
	if rc := queryDomain("public.test."); rc != dnsmessage.RCodeSuccess {
		t.Fatalf("expected RCodeSuccess for public.test, got %v", rc)
	}
	if rc := queryDomain("rebind.test."); rc != dnsmessage.RCodeRefused {
		t.Fatalf("expected RCodeRefused for rebind.test, got %v", rc)
	}
	_ = dnsConn.Close()

	cancel()
	gs.Close()
	_ = guestWireConn.Close()
	_ = proxyConn.Close()
	guestCh.Close()
	wg.Wait()
	_ = <-proxyErr
	fmt.Printf("E2E_STACK_OK blocked_tcp=%d allowed_tcp=%d allowed_udp=%d rebind=%d\n",
		pol.BlockedTCP.Load(), pol.AllowedTCP.Load(), pol.AllowedUDP.Load(), pol.BlockedDNSRebind.Load())
}

func TestDNSProxyRefreshesUpstreamsOnTTLAndLookupError(t *testing.T) {
	startStub := func(ip [4]byte) (net.PacketConn, string) {
		t.Helper()
		pc, err := net.ListenPacket("udp", "127.0.0.1:0")
		if err != nil {
			t.Fatal(err)
		}
		go func() {
			buf := make([]byte, 2048)
			for {
				n, addr, err := pc.ReadFrom(buf)
				if err != nil {
					return
				}
				var p dnsmessage.Parser
				h, err := p.Start(buf[:n])
				if err != nil {
					continue
				}
				qs, _ := p.AllQuestions()
				if len(qs) == 0 {
					continue
				}
				b := dnsmessage.NewBuilder(nil, dnsmessage.Header{
					ID:                 h.ID,
					Response:           true,
					RecursionDesired:   h.RecursionDesired,
					RecursionAvailable: true,
				})
				_ = b.StartQuestions()
				_ = b.Question(qs[0])
				_ = b.StartAnswers()
				_ = b.AResource(
					dnsmessage.ResourceHeader{
						Name:  qs[0].Name,
						Type:  dnsmessage.TypeA,
						Class: dnsmessage.ClassINET,
						TTL:   60,
					},
					dnsmessage.AResource{A: ip},
				)
				resp, _ := b.Finish()
				_, _ = pc.WriteTo(resp, addr)
			}
		}()
		return pc, pc.LocalAddr().String()
	}

	pcA, addrA := startStub([4]byte{1, 1, 1, 1})
	defer pcA.Close()
	pcB, addrB := startStub([4]byte{8, 8, 8, 8})
	defer pcB.Close()
	pcC, addrC := startStub([4]byte{9, 9, 9, 9})
	defer pcC.Close()

	var (
		clockMu sync.Mutex
		now     = time.Date(2026, 1, 1, 12, 0, 0, 0, time.UTC)
		curUps  = []string{addrA}
		loads   atomic.Int32
	)
	proxy := &DNSProxy{
		policy:          DefaultPolicy(),
		refreshTTL:      30 * time.Second,
		upstreamTimeout: 150 * time.Millisecond,
		nowFn: func() time.Time {
			clockMu.Lock()
			defer clockMu.Unlock()
			return now
		},
		loadUpstreams: func() []string {
			loads.Add(1)
			clockMu.Lock()
			defer clockMu.Unlock()
			return append([]string(nil), curUps...)
		},
	}

	queryA := func() [4]byte {
		t.Helper()
		b := dnsmessage.NewBuilder(nil, dnsmessage.Header{ID: 99, RecursionDesired: true})
		_ = b.StartQuestions()
		_ = b.Question(dnsmessage.Question{
			Name:  dnsmessage.MustNewName("example.org."),
			Type:  dnsmessage.TypeA,
			Class: dnsmessage.ClassINET,
		})
		q, err := b.Finish()
		if err != nil {
			t.Fatal(err)
		}
		resp, err := proxy.HandleUDP(q)
		if err != nil {
			t.Fatalf("HandleUDP: %v", err)
		}
		var p dnsmessage.Parser
		hdr, err := p.Start(resp)
		if err != nil || hdr.RCode != dnsmessage.RCodeSuccess {
			t.Fatalf("unexpected DNS reply rcode=%v err=%v", hdr.RCode, err)
		}
		_, _ = p.AllQuestions()
		if _, err := p.AnswerHeader(); err != nil {
			t.Fatalf("AnswerHeader: %v", err)
		}
		ar, err := p.AResource()
		if err != nil {
			t.Fatalf("AResource: %v", err)
		}
		return ar.A
	}

	// 1. Initial lookup loads upstream A.
	if got := queryA(); got != [4]byte{1, 1, 1, 1} {
		t.Fatalf("initial upstream = %v, want 1.1.1.1", got)
	}
	if loads.Load() != 1 {
		t.Fatalf("expected 1 load, got %d", loads.Load())
	}

	// 2. Before TTL expires, cached upstream A is reused without invoking loader.
	clockMu.Lock()
	curUps = []string{addrB}
	now = now.Add(10 * time.Second)
	clockMu.Unlock()
	if got := queryA(); got != [4]byte{1, 1, 1, 1} {
		t.Fatalf("expected cached upstream A before TTL, got %v", got)
	}
	if loads.Load() != 1 {
		t.Fatalf("expected cached lookup not to reload, got %d loads", loads.Load())
	}

	// 3. Advancing past TTL triggers periodic refresh to upstream B.
	clockMu.Lock()
	now = now.Add(25 * time.Second)
	clockMu.Unlock()
	if got := queryA(); got != [4]byte{8, 8, 8, 8} {
		t.Fatalf("expected refreshed upstream B after TTL, got %v", got)
	}
	if loads.Load() != 2 {
		t.Fatalf("expected 2 loads after TTL refresh, got %d", loads.Load())
	}

	// 4. Upstream failure triggers immediate refresh before TTL expires and retries against C.
	_ = pcB.Close()
	clockMu.Lock()
	curUps = []string{addrC}
	now = now.Add(5 * time.Second)
	clockMu.Unlock()
	if got := queryA(); got != [4]byte{9, 9, 9, 9} {
		t.Fatalf("expected error-triggered refresh to upstream C, got %v", got)
	}
	if loads.Load() != 3 {
		t.Fatalf("expected 3 loads after error-triggered refresh, got %d", loads.Load())
	}
}
