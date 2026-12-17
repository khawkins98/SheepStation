package main

import (
	"encoding/binary"
	"net"
	"net/netip"
)

const (
	dhcpServerPort = 67
	dhcpClientPort = 68

	dhcpDiscover = 1
	dhcpOffer    = 2
	dhcpRequest  = 3
	dhcpAck      = 5
)

var (
	dhcpMagicCookie = [4]byte{99, 130, 83, 99}
	gatewayMAC      = net.HardwareAddr{0x5a, 0x94, 0xef, 0xe4, 0x0c, 0x01}
	gatewayIP       = netip.MustParseAddr("192.168.127.1")
	guestIP         = netip.MustParseAddr("192.168.127.2")
	subnetMask      = [4]byte{255, 255, 255, 0}
)

// maybeHandleDHCP inspects an inbound Ethernet frame and, if it is a DHCPv4
// Discover or Request for port 67, returns the raw Ethernet reply frame and true.
func maybeHandleDHCP(ethFrame []byte) ([]byte, bool) {
	if len(ethFrame) < 14+20+8+240 {
		return nil, false
	}
	ethType := binary.BigEndian.Uint16(ethFrame[12:14])
	if ethType != 0x0800 {
		return nil, false
	}
	ipStart := 14
	if ethFrame[ipStart]>>4 != 4 {
		return nil, false
	}
	ihl := int(ethFrame[ipStart]&0x0f) * 4
	if ihl < 20 || len(ethFrame) < ipStart+ihl+8+240 {
		return nil, false
	}
	if ethFrame[ipStart+9] != 17 { // UDP
		return nil, false
	}
	ipTotal := int(binary.BigEndian.Uint16(ethFrame[ipStart+2 : ipStart+4]))
	if ipTotal < ihl+8+240 || ipStart+ipTotal > len(ethFrame) {
		return nil, false
	}
	udpStart := ipStart + ihl
	srcPort := binary.BigEndian.Uint16(ethFrame[udpStart : udpStart+2])
	dstPort := binary.BigEndian.Uint16(ethFrame[udpStart+2 : udpStart+4])
	if dstPort != dhcpServerPort {
		return nil, false
	}
	dhcp := ethFrame[udpStart+8 : ipStart+ipTotal]
	if len(dhcp) < 240 || dhcp[0] != 1 { // BOOTREQUEST
		return nil, false
	}
	if [4]byte(dhcp[236:240]) != dhcpMagicCookie {
		return nil, false
	}

	msgType := byte(0)
	opts := dhcp[240:]
	for i := 0; i < len(opts); {
		code := opts[i]
		i++
		if code == 0 {
			continue
		}
		if code == 255 {
			break
		}
		if i >= len(opts) {
			break
		}
		olen := int(opts[i])
		i++
		if i+olen > len(opts) {
			break
		}
		if code == 53 && olen == 1 {
			msgType = opts[i]
		}
		i += olen
	}

	var replyType byte
	switch msgType {
	case dhcpDiscover:
		replyType = dhcpOffer
	case dhcpRequest:
		replyType = dhcpAck
	default:
		return nil, false
	}

	// Build BOOTP / DHCP reply payload.
	reply := make([]byte, 300)
	reply[0] = 2 // BOOTREPLY
	reply[1] = dhcp[1]
	reply[2] = dhcp[2]
	copy(reply[4:8], dhcp[4:8])     // xid
	copy(reply[10:12], dhcp[10:12]) // flags
	guest4 := guestIP.As4()
	gw4 := gatewayIP.As4()
	copy(reply[16:20], guest4[:]) // yiaddr
	copy(reply[20:24], gw4[:])    // siaddr
	copy(reply[28:44], dhcp[28:44])
	copy(reply[236:240], dhcpMagicCookie[:])

	o := 240
	writeOpt := func(code byte, val ...byte) {
		reply[o] = code
		reply[o+1] = byte(len(val))
		copy(reply[o+2:], val)
		o += 2 + len(val)
	}
	writeOpt(53, replyType)
	writeOpt(54, gw4[:]...)
	writeOpt(51, 0, 0, 0x0e, 0x10) // lease 3600s
	writeOpt(1, subnetMask[:]...)
	writeOpt(3, gw4[:]...)
	writeOpt(6, gw4[:]...)
	writeOpt(26, 0x05, 0xdc) // interface MTU 1500
	reply[o] = 255
	o++
	if o < 300 {
		o = 300
	}
	bootpPayload := reply[:o]

	// Wrap in UDP -> IPv4 -> Ethernet.
	totalLen := 14 + 20 + 8 + len(bootpPayload)
	frame := make([]byte, totalLen)
	// Broadcast to client MAC unless unicast-safe; broadcast matches all standard DHCP clients.
	clientMAC := ethFrame[6:12]
	if binary.BigEndian.Uint16(dhcp[10:12])&0x8000 != 0 {
		copy(frame[0:6], []byte{0xff, 0xff, 0xff, 0xff, 0xff, 0xff})
	} else {
		copy(frame[0:6], clientMAC)
	}
	copy(frame[6:12], gatewayMAC)
	binary.BigEndian.PutUint16(frame[12:14], 0x0800)

	ipHdr := frame[14 : 14+20]
	ipHdr[0] = 0x45
	ipTotalLen := 20 + 8 + len(bootpPayload)
	binary.BigEndian.PutUint16(ipHdr[2:4], uint16(ipTotalLen))
	binary.BigEndian.PutUint16(ipHdr[4:6], 1)
	ipHdr[8] = 64 // TTL
	ipHdr[9] = 17 // UDP
	copy(ipHdr[12:16], gw4[:])
	if frame[0] == 0xff {
		copy(ipHdr[16:20], []byte{255, 255, 255, 255})
	} else {
		copy(ipHdr[16:20], guest4[:])
	}
	binary.BigEndian.PutUint16(ipHdr[10:12], ipv4Checksum(ipHdr))

	udpHdr := frame[14+20 : 14+20+8]
	binary.BigEndian.PutUint16(udpHdr[0:2], dhcpServerPort)
	binary.BigEndian.PutUint16(udpHdr[2:4], srcPort)
	if srcPort == 0 {
		binary.BigEndian.PutUint16(udpHdr[2:4], dhcpClientPort)
	}
	udpLen := 8 + len(bootpPayload)
	binary.BigEndian.PutUint16(udpHdr[4:6], uint16(udpLen))
	copy(frame[14+20+8:], bootpPayload)
	binary.BigEndian.PutUint16(udpHdr[6:8], udpChecksum(ipHdr[12:16], ipHdr[16:20], frame[14+20:]))
	return frame, true
}

func ipv4Checksum(h []byte) uint16 {
	var sum uint32
	for i := 0; i < len(h); i += 2 {
		if i == 10 {
			continue
		}
		sum += uint32(binary.BigEndian.Uint16(h[i : i+2]))
	}
	for sum>>16 != 0 {
		sum = (sum & 0xffff) + (sum >> 16)
	}
	return ^uint16(sum)
}

func udpChecksum(src, dst, udpPacket []byte) uint16 {
	var sum uint32
	sum += uint32(binary.BigEndian.Uint16(src[0:2]))
	sum += uint32(binary.BigEndian.Uint16(src[2:4]))
	sum += uint32(binary.BigEndian.Uint16(dst[0:2]))
	sum += uint32(binary.BigEndian.Uint16(dst[2:4]))
	sum += 17 // UDP
	sum += uint32(len(udpPacket))
	for i := 0; i+1 < len(udpPacket); i += 2 {
		if i == 6 {
			continue
		}
		sum += uint32(binary.BigEndian.Uint16(udpPacket[i : i+2]))
	}
	if len(udpPacket)%2 == 1 {
		sum += uint32(udpPacket[len(udpPacket)-1]) << 8
	}
	for sum>>16 != 0 {
		sum = (sum & 0xffff) + (sum >> 16)
	}
	c := ^uint16(sum)
	if c == 0 {
		return 0xffff
	}
	return c
}
