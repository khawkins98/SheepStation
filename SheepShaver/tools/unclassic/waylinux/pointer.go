package main

import (
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"net"
	"time"
)

// No physical devices exist in this isolated compositor. Keep a pointer
// present throughout the lifetime of the GTK client so it binds wl_pointer.
// Wire format https://wayland.freedesktop.org/docs/html/ch04.html
// Requests https://wayland.app/protocols/wlr-virtual-pointer-unstable-v1
// Client IDs are fixed because this single-use connection creates only a
// registry (2), a version-1 virtual pointer manager (3) and its pointer (4).
func request(w io.Writer, id, op uint32, args ...uint32) error {
	packet := make([]byte, 8+4*len(args))
	binary.NativeEndian.PutUint32(packet, id)
	binary.NativeEndian.PutUint32(packet[4:], uint32(len(packet))<<16|op)
	for i, a := range args {
		binary.NativeEndian.PutUint32(packet[8+i*4:], a)
	}
	_, err := w.Write(packet)
	return err
}

func bind(c net.Conn) error {
	const name = "zwlr_virtual_pointer_manager_v1"
	if err := request(c, 1, 1, 2); err != nil {
		return err
	} // wl_display.get_registry
	var hdr [8]byte
	for {
		if _, err := io.ReadFull(c, hdr[:]); err != nil {
			return err
		}
		id, tag := binary.NativeEndian.Uint32(hdr[:]), binary.NativeEndian.Uint32(hdr[4:])
		n := int(tag>>16) - 8
		if id != 2 || n < 0 || n%4 != 0 {
			return errors.New("bad registry response")
		}
		data := make([]byte, n)
		if _, err := io.ReadFull(c, data); err != nil {
			return err
		}
		if uint16(tag) != 0 || n < 12 {
			continue
		}
		size := int(binary.NativeEndian.Uint32(data[4:]))
		if size != len(name)+1 || n < 12+size || string(data[8:8+size]) != name+"\x00" {
			continue
		}
		// wl_registry.bind reuses the compositor's advertised interface name.
		args := []uint32{}
		for i := 0; i < n-4; i += 4 {
			args = append(args, binary.NativeEndian.Uint32(data[i:]))
		}
		if err := request(c, 2, 0, append(args, 1, 3)...); err != nil {
			return err
		}
		return request(c, 3, 0, 0, 4) // create_virtual_pointer for the default seat
	}
}

func pointer(path string) (net.Conn, error) {
	c, err := net.DialTimeout("unix", path, 2*time.Second)
	if err != nil {
		return nil, err
	}
	c.SetDeadline(time.Now().Add(2 * time.Second))
	if err := bind(c); err != nil {
		c.Close()
		return nil, fmt.Errorf("virtual pointer: %w", err)
	}
	c.SetDeadline(time.Time{})
	return c, nil
}

func click(c net.Conn, x, y uint32) error {
	c.SetWriteDeadline(time.Now().Add(time.Second))
	now := func() uint32 { return uint32(time.Now().UnixMilli()) }
	if err := request(c, 4, 1, now(), x, y, width, height); err != nil {
		return err
	}
	if err := request(c, 4, 4); err != nil {
		return err
	}
	for _, state := range []uint32{1, 0} {
		if err := request(c, 4, 2, now(), 0x110, state); err != nil {
			return err
		} // BTN_LEFT
		if err := request(c, 4, 4); err != nil {
			return err
		}
	}
	return nil
}
