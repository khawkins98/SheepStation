package main

import (
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"net"
	"time"
)

// Wire format https://wayland.freedesktop.org/docs/html/ch04.html
// The client retains each virtual device so GTK always has a seat.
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

// Each connection owns a registry (2) and binds the requested globals at
// version 1. The compositor may announce them in any order.
func bind(c io.ReadWriter, names ...string) error {
	if err := request(c, 1, 1, 2); err != nil {
		return err
	} // wl_display.get_registry
	bindings := make([][]uint32, len(names))
	missing := make(map[string]int)
	for i, name := range names {
		missing[name] = i
	}
	var hdr [8]byte
	for len(missing) > 0 {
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
		if size < 1 || size > n-12 || n != 12+(size+3)&^3 || data[8+size-1] != 0 {
			return errors.New("bad registry name")
		}
		name := string(data[8 : 8+size-1])
		index, ok := missing[name]
		if !ok {
			continue
		}
		args := []uint32{}
		for i := 0; i < n-4; i += 4 {
			args = append(args, binary.NativeEndian.Uint32(data[i:]))
		}
		version := uint32(1)
		if name == "zwlr_screencopy_manager_v1" {
			if binary.NativeEndian.Uint32(data[n-4:]) < 2 {
				return errors.New("need screencopy v2")
			}
			version = 2
		}
		bindings[index] = append(args, version, uint32(index+3))
		delete(missing, name)
	}
	// The compositor allocates client object IDs consecutively. Bind in
	// request order even when the seat was advertised before its manager.
	for _, args := range bindings {
		if err := request(c, 2, 0, args...); err != nil {
			return err
		}
	}
	return nil
}

// https://wayland.app/protocols/wlr-virtual-pointer-unstable-v1
func bindPointer(c *net.UnixConn) error {
	if err := bind(c, "zwlr_virtual_pointer_manager_v1"); err != nil {
		return err
	}
	return request(c, 3, 0, 0, 4)
}

func device(path string, setup func(*net.UnixConn) error) (net.Conn, error) {
	c, err := net.DialTimeout("unix", path, 2*time.Second)
	if err != nil {
		return nil, err
	}
	c.SetDeadline(time.Now().Add(2 * time.Second))
	if err := setup(c.(*net.UnixConn)); err != nil {
		c.Close()
		return nil, fmt.Errorf("virtual input: %w", err)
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
