package main

import (
	"bytes"
	"errors"
	"io"
	"net"
	"os"
	"syscall"
	"time"
)

// https://wayland.app/protocols/virtual-keyboard-unstable-v1
// A single fixed layout makes Linux event codes independent of the Mac
// keyboard. The serial protocol never accepts raw key codes or modifiers.
const keymap = `xkb_keymap {
    xkb_keycodes { include "evdev+aliases(qwerty)" };
    xkb_types { include "complete" };
    xkb_compat { include "complete" };
    xkb_symbols { include "pc+us+inet(evdev)" };
};` + "\x00"

func bindKeyboard(c *net.UnixConn) error {
	if err := bind(c, "zwp_virtual_keyboard_manager_v1", "wl_seat"); err != nil {
		return err
	}
	if err := request(c, 3, 0, 4, 5); err != nil {
		return err
	}
	// keymap takes a memory-mappable descriptor via SCM_RIGHTS.
	f, err := os.CreateTemp(os.Getenv("XDG_RUNTIME_DIR"), "keymap-")
	if err != nil {
		return err
	}
	defer f.Close()
	if err := os.Remove(f.Name()); err != nil {
		return err
	}
	if _, err := f.WriteString(keymap); err != nil {
		return err
	}
	var packet bytes.Buffer
	if err := request(&packet, 5, 0, 1, uint32(len(keymap))); err != nil {
		return err
	}
	rights := syscall.UnixRights(int(f.Fd()))
	n, oob, err := c.WriteMsgUnix(packet.Bytes(), rights, nil)
	if err != nil {
		return err
	}
	if n != packet.Len() || oob != len(rights) {
		return io.ErrShortWrite
	}
	return nil
}

type stroke struct {
	code uint32
	alt  bool
}

func browserKey(name string) stroke {
	for _, row := range []struct {
		base    uint32
		letters string
	}{
		{2, "1234567890"}, {16, "qwertyuiop"}, {30, "asdfghjkl"}, {44, "zxcvbnm"},
	} {
		if len(name) != 1 {
			break
		}
		for i := range row.letters {
			if row.letters[i] == name[0] {
				return stroke{row.base + uint32(i), false}
			}
		}
	}
	return map[string]stroke{
		"space": {57, false}, "backspace": {14, false}, "enter": {28, false}, "escape": {1, false}, "tab": {15, false},
		"period": {52, false}, "minus": {12, false}, "up": {103, false}, "down": {108, false},
		"left": {105, false}, "right": {106, false}, "pageup": {104, false}, "pagedown": {109, false},
		"back": {105, true}, "forward": {106, true}, "reload": {63, false}, "home": {102, true},
	}[name]
}

func press(c net.Conn, key stroke) error {
	if key.code == 0 {
		return errors.New("unknown key")
	}
	c.SetWriteDeadline(time.Now().Add(time.Second))
	if key.alt {
		if err := request(c, 5, 2, 8, 0, 0, 0); err != nil {
			return err
		} // Mod1
	}
	for _, state := range []uint32{1, 0} {
		if err := request(c, 5, 1, uint32(time.Now().UnixMilli()), key.code, state); err != nil {
			return err
		}
	}
	if key.alt {
		return request(c, 5, 2, 0, 0, 0, 0)
	}
	return nil
}
