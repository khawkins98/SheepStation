package main

import (
	"encoding/binary"
	"encoding/json"
	"errors"
	"io"
	"net"
	"os"
	"time"
)

// Every ownership check needs a new compositor snapshot, including the
// check after capture. Use one fresh socket per query so stale replies cannot
// cross checks, without starting swaymsg on the input and capture paths.
func fetchTree() (node, error) {
	deadline := time.Now().Add(3 * time.Second)
	d := net.Dialer{Deadline: deadline}
	c, err := d.Dial("unix", os.Getenv("SWAYSOCK"))
	if err != nil {
		return node{}, err
	}
	defer c.Close()
	if err := c.SetDeadline(deadline); err != nil {
		return node{}, err
	}

	// sway-ipc(7): magic, native uint32 payload length and type. GET_TREE
	// has no payload. Accept only the corresponding reply, never events.
	var header [14]byte
	copy(header[:], "i3-ipc")
	binary.NativeEndian.PutUint32(header[10:], 4)
	if _, err := c.Write(header[:]); err != nil {
		return node{}, err
	}
	return readTree(c)
}

func readTree(r io.Reader) (node, error) {
	var header [14]byte
	if _, err := io.ReadFull(r, header[:]); err != nil {
		return node{}, err
	}
	n := binary.NativeEndian.Uint32(header[6:])
	// A single application's layout should be small. Fail closed before
	// allocating for an implausibly large tree or parsing a partial one.
	if string(header[:6]) != "i3-ipc" || binary.NativeEndian.Uint32(header[10:]) != 4 || n == 0 || n > 1<<20 {
		return node{}, errors.New("invalid Sway GET_TREE reply")
	}
	data := make([]byte, n)
	if _, err := io.ReadFull(r, data); err != nil {
		return node{}, err
	}
	var tree node
	err := json.Unmarshal(data, &tree)
	return tree, err
}
