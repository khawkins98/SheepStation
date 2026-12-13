// The Mac relay owns the only session. After the ASCII HELLO and GO
// handshake the stream is binary. PTY text can never forge a control line.
package main

import (
	"errors"
	"fmt"
	"io"
	"syscall"
	"time"
)

const maxLaunches = 12

// Never scan for a delimiter inside arbitrary binary frame data. Only an
// exact ordered GO after the previous barrier creates another PTY.
func managed(port io.ReadWriter, launch func() bool) {
	for n := 1; n <= maxLaunches; n++ {
		want := fmt.Sprintf("GO %d\n", n)
		b := make([]byte, len(want))
		if _, err := io.ReadFull(port, b); err != nil || string(b) != want || !launch() {
			return
		}
		end := fmt.Sprintf("END %d\n", n)
		if sent, err := io.WriteString(port, end); err != nil || sent != len(end) {
			return
		}
	}
}

// Never scan or read ahead. Even the first key can share a packet with GO.
func startRequested(r io.Reader) bool {
	var cmd [3]byte
	_, err := io.ReadFull(r, cmd[:])
	return err == nil && string(cmd[:]) == "GO\n"
}

// A zero-length frame means hang up. Continue parsing even while the PTY
// writer is stuck on a stopped program. On overflow, close the session
// rather than silently dropping a character from a command.
func inputs(r io.Reader, queue chan<- []byte) bool {
	defer close(queue)
	var size [1]byte
	for {
		if _, err := io.ReadFull(r, size[:]); err != nil || size[0] > 128 {
			return false
		}
		if size[0] == 0 {
			return true
		}
		payload := make([]byte, size[0])
		if _, err := io.ReadFull(r, payload); err != nil {
			return false
		}
		select {
		case queue <- payload:
		default:
			return false
		}
	}
}

// virtio-serial leaves the QEMU chardev alive when the guest closes its
// end. Explicit EOF is therefore part of this single-writer protocol.
func output(w io.Writer, r io.Reader) bool {
	var frame [256]byte
	for {
		n, err := r.Read(frame[1:])
		if n > 0 {
			frame[0] = byte(n)
			if written, err := w.Write(frame[:n+1]); err != nil || written != n+1 {
				return false
			}
		}
		if err != nil {
			// Linux PTY masters signal EIO when the last slave closes.
			n, writeErr := w.Write([]byte{0})
			return n == 1 && writeErr == nil && (err == io.EOF || errors.Is(err, syscall.EIO))
		}
	}
}

// A completed virtio write can still be buffered behind a Classic menu.
// The host sends input EOF after consuming output EOF, or immediately on
// explicit Quit when it starts discarding output. Allow the same 120s menu
// and 45s ordinary grace as MenuClock, then bound cleanup independently.
func joinPumps(hangup, drained, written <-chan struct{}, after func(time.Duration) <-chan time.Time) bool {
	select {
	case <-hangup:
	case <-after(165 * time.Second):
		return false
	}
	timeout := after(5 * time.Second)
	for _, done := range []<-chan struct{}{drained, written} {
		select {
		case <-done:
		case <-timeout:
			return false
		}
	}
	return true
}
