package main

import (
	"encoding/binary"
	"net"
	"testing"
	"time"
)

func TestCalculatorPointerDelivery(t *testing.T) {
	for _, tc := range []struct {
		cmd  string
		x, y uint32
	}{
		{"UW KEY 6 0", 256, 248}, {"UW KEY multiply 0", 357, 248},
		{"UW KEY 7 0", 54, 195}, {"UW KEY enter 0", 459, 328},
		{"UW KEY clear 0", 419, 89}, {"UW CLICK 500 322", 500, 322},
	} {
		t.Run(tc.cmd, func(t *testing.T) {
			c, s := net.Pipe()
			defer c.Close()
			defer s.Close()
			s.SetDeadline(time.Now().Add(time.Second))
			done := make(chan error, 1)
			go func() {
				verb, pos, key := parse(tc.cmd, false)
				done <- deliver(c, nil, verb, pos, key)
			}()
			// Motion, pointer frame, press, pointer frame, release, pointer frame.
			var msgs [23]uint32
			if err := binary.Read(s, binary.NativeEndian, &msgs); err != nil {
				t.Fatal(err)
			}
			if msgs[0] != 4 || msgs[3] != tc.x || msgs[4] != tc.y || msgs[12] != 0x110 || msgs[13] != 1 || msgs[19] != 0x110 || msgs[20] != 0 {
				t.Fatal(msgs)
			}
			if err := <-done; err != nil {
				t.Fatal(err)
			}
		})
	}
}
func TestWrongAppDelivery(t *testing.T) {
	for _, tc := range []struct {
		browser bool
		cmd     string
	}{
		{false, "UW KEY back 0"}, {true, "UW KEY multiply 0"}, {false, "UW KEY home 0"}, {false, "UW ACK 1 0"},
	} {
		verb, pos, key := parse(tc.cmd, tc.browser)
		if verb != "" || deliver(nil, nil, verb, pos, key) == nil {
			t.Fatal(tc.cmd)
		}
	}
}
func TestFocusedChildWithFloatingDialog(t *testing.T) {
	n := node{Focused: true, PID: 42, Shell: "xdg_shell", ID: 50}
	n.Rect.Width = 512
	n.Rect.Height = 384
	n.Floating = []node{{PID: 42}}
	if n.owns(42) {
		t.Fatal("dialog was not rejected")
	}
}

func TestSharedBrowserActions(t *testing.T) {
	previous := rgb
	defer func() { rgb = previous }()
	for name, code := range map[string]uint32{"location": 38, "find": 33, "next": 34, "all": 30, "undo": 44} {
		cmd := "UW KEY " + name + " 0"
		rgb = false
		if verb, _, _ := parse(cmd, true); verb != "" {
			t.Fatal("standalone browser accepted", name)
		}
		rgb = true
		if verb, _, _ := parse(cmd, false); verb != "" {
			t.Fatal("calculator accepted", name)
		}
		if verb, _, key := parse(cmd, true); verb != "KEY" || key != (stroke{code, 4}) {
			t.Fatalf("wrong shared action %q: %v", name, key)
		}
	}
	for _, name := range []string{"save", "quit", "open", "window", "location 0", "ctrl"} {
		if verb, _, _ := parse("UW KEY "+name+" 0", true); verb != "" {
			t.Fatal("unexpected Firefox action", name)
		}
	}
}
