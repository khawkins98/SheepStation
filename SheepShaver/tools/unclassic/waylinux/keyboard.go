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
	mods uint32
}

func browserKey(name string) stroke {
	if k := commonKey(name); k.code != 0 {
		return k
	}
	return map[string]stroke{
		"back": {105, 8}, "forward": {106, 8}, "reload": {63, 0}, "home": {102, 8},
	}[name]
}

// Only keys with identical semantics in the browser and editor belong here.
func commonKey(name string) stroke {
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
				return stroke{row.base + uint32(i), 0}
			}
		}
	}
	return map[string]stroke{
		"space": {57, 0}, "backspace": {14, 0}, "enter": {28, 0}, "escape": {1, 0}, "tab": {15, 0},
		"period": {52, 0}, "minus": {12, 0}, "up": {103, 0}, "down": {108, 0},
		"left": {105, 0}, "right": {106, 0}, "pageup": {104, 0}, "pagedown": {109, 0},
	}[name]
}

func press(c net.Conn, key stroke) error {
	if key.code == 0 {
		return errors.New("unknown key")
	}
	c.SetWriteDeadline(time.Now().Add(time.Second))
	if key.mods != 0 {
		if err := request(c, 5, 2, key.mods, 0, 0, 0); err != nil {
			return err
		} // Fixed XKB layout, Ctrl=4, Mod1=8.
	}
	for _, state := range []uint32{1, 0} {
		if err := request(c, 5, 1, uint32(time.Now().UnixMilli()), key.code, state); err != nil {
			return err
		}
	}
	if key.mods != 0 {
		return request(c, 5, 2, 0, 0, 0, 0)
	}
	return nil
}
