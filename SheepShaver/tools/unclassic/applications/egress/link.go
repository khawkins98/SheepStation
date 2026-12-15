package main

import (
	"context"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"sync"

	"gvisor.dev/gvisor/pkg/buffer"
	"gvisor.dev/gvisor/pkg/tcpip"
	"gvisor.dev/gvisor/pkg/tcpip/link/channel"
	"gvisor.dev/gvisor/pkg/tcpip/link/ethernet"
	"gvisor.dev/gvisor/pkg/tcpip/stack"
)

const (
	maxEthFrameBytes = 65536
	minEthFrameBytes = 14
)

// StreamBridge connects a QEMU `-netdev stream` byte stream (4-byte BE length
// prefixed Ethernet frames) to a gVisor ethernet/channel LinkEndpoint.
type StreamBridge struct {
	rw    io.ReadWriteCloser
	chEP  *channel.Endpoint
	ethEP *ethernet.Endpoint
	wmu   sync.Mutex
}

// NewStreamBridge creates a buffered Ethernet LinkEndpoint backed by rw.
func NewStreamBridge(rw io.ReadWriteCloser, mtu uint32) *StreamBridge {
	chEP := channel.New(256, mtu+14, tcpip.LinkAddress(gatewayMAC))
	ethEP := ethernet.New(chEP)
	return &StreamBridge{
		rw:    rw,
		chEP:  chEP,
		ethEP: ethEP,
	}
}

// LinkEndpoint returns the stack.LinkEndpoint to register with stack.CreateNIC.
func (b *StreamBridge) LinkEndpoint() stack.LinkEndpoint {
	return b.ethEP
}

// WriteFrame writes one raw Ethernet frame using QEMU's 4-byte BE length framing.
func (b *StreamBridge) WriteFrame(frame []byte) error {
	if len(frame) < minEthFrameBytes || len(frame) > maxEthFrameBytes {
		return fmt.Errorf("invalid ethernet frame length %d", len(frame))
	}
	b.wmu.Lock()
	defer b.wmu.Unlock()
	var hdr [4]byte
	binary.BigEndian.PutUint16(hdr[2:4], 0)
	binary.BigEndian.PutUint32(hdr[:], uint32(len(frame)))
	if _, err := b.rw.Write(hdr[:]); err != nil {
		return err
	}
	_, err := b.rw.Write(frame)
	return err
}

// Run blocks until ctx is canceled, EOF arrives from QEMU, or a fatal I/O error occurs.
func (b *StreamBridge) Run(ctx context.Context) error {
	errCh := make(chan error, 2)
	subCtx, cancel := context.WithCancel(ctx)
	defer cancel()

	// Egress frames from gVisor stack -> QEMU stream.
	go func() {
		for {
			pkt := b.chEP.ReadContext(subCtx)
			if pkt == nil {
				errCh <- nil
				return
			}
			buf := pkt.ToBuffer()
			frame := buf.Flatten()
			buf.Release()
			pkt.DecRef()
			if len(frame) < minEthFrameBytes {
				continue
			}
			if err := b.WriteFrame(frame); err != nil {
				errCh <- err
				return
			}
		}
	}()

	// Ingress frames from QEMU stream -> DHCP responder or gVisor stack.
	go func() {
		var hdr [4]byte
		for {
			if _, err := io.ReadFull(b.rw, hdr[:]); err != nil {
				if errors.Is(err, io.EOF) || errors.Is(err, io.ErrUnexpectedEOF) {
					errCh <- nil
				} else {
					errCh <- err
				}
				return
			}
			n := binary.BigEndian.Uint32(hdr[:])
			if n < minEthFrameBytes || n > maxEthFrameBytes {
				errCh <- fmt.Errorf("invalid framed ethernet packet len %d", n)
				return
			}
			frame := make([]byte, n)
			if _, err := io.ReadFull(b.rw, frame); err != nil {
				if errors.Is(err, io.EOF) || errors.Is(err, io.ErrUnexpectedEOF) {
					errCh <- nil
				} else {
					errCh <- err
				}
				return
			}
			if reply, ok := maybeHandleDHCP(frame); ok {
				if err := b.WriteFrame(reply); err != nil {
					errCh <- err
					return
				}
				continue
			}
			pkt := stack.NewPacketBuffer(stack.PacketBufferOptions{
				Payload: buffer.MakeWithData(frame),
			})
			b.chEP.InjectInbound(0, pkt)
			pkt.DecRef()
		}
	}()

	err := <-errCh
	cancel()
	_ = b.rw.Close()
	b.chEP.Close()
	return err
}
