// The Mac relay owns the only session. After the ASCII HELLO and GO
// handshake the stream is binary. PTY text can never forge a control line.
package main

import "io"

// Never scan or read ahead. Even the first key can share a packet with GO.
func startRequested(r io.Reader) bool {
	var cmd [3]byte
	_, err := io.ReadFull(r, cmd[:])
	return err == nil && string(cmd[:]) == "GO\n"
}

// A zero-length frame means hang up. Continue parsing even while the PTY
// writer is stuck on a stopped program. On overflow, close the session
// rather than silently dropping a character from a command.
func inputs(r io.Reader, queue chan<- []byte) {
	defer close(queue)
	var size [1]byte
	for {
		if _, err := io.ReadFull(r, size[:]); err != nil || size[0] == 0 || size[0] > 128 {
			return
		}
		payload := make([]byte, size[0])
		if _, err := io.ReadFull(r, payload); err != nil {
			return
		}
		select {
		case queue <- payload:
		default:
			return
		}
	}
}

// virtio-serial leaves the QEMU chardev alive when the guest closes its
// end. Explicit EOF is therefore part of this single-writer protocol.
func output(w io.Writer, r io.Reader) {
	var frame [256]byte
	for {
		n, err := r.Read(frame[1:])
		if n > 0 {
			frame[0] = byte(n)
			if written, err := w.Write(frame[:n+1]); err != nil || written != n+1 {
				return
			}
		}
		if err != nil {
			_, _ = w.Write([]byte{0})
			return
		}
	}
}
