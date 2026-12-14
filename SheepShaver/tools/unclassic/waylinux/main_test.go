package main

import (
	"bytes"
	"encoding/binary"
	"io"
	"net"
	"testing"
	"time"
)

func TestParse(t *testing.T) {
	for _, bad := range []string{"", "UW", "UW GET 0 1", "UW KEY + 0", "UW KEY clear 1",
		"UW KEY enter 0 x", "UW CLICK -1 0", "UW CLICK 512 0", "UW CLICK 0 384",
		"UW CLICK 0 8;", "UW CLICK 0 1234567890", "uw CLICK 0 0"} {
		if verb, _, _ := parse(bad, false); verb != "" {
			t.Fatalf("accepted %q", bad)
		}
	}
	if verb, pos, _ := parse("UW CLICK 511 383", false); verb != "CLICK" || pos != (point{511, 383}) {
		t.Fatal("bad bounds")
	}
	if verb, _, _ := parse("UW GET 0 0", false); verb != "GET" {
		t.Fatal("GET")
	}
	buttons := make(map[point]bool)
	for _, key := range []string{"0", "1", "2", "3", "4", "5", "6", "7", "8", "9", "plus", "minus", "multiply", "divide", "enter", "clear", "backspace", "period"} {
		verb, pos, _ := parse("UW KEY "+key+" 0", false)
		if verb != "KEY" || pos.x >= width || pos.y >= height || buttons[pos] {
			t.Fatalf("invalid button %q", key)
		}
		buttons[pos] = true
	}
}

func TestQuickDraw(t *testing.T) {
	data := append([]byte("P6\n512 384\n255\n"), bytes.Repeat([]byte{255}, width*height*3)...)
	pix := data[len(data)-width*height*3:]
	for _, index := range []int{0, 7, 8, width*height - 1} {
		clear(pix[index*3 : index*3+3])
	}
	var expected frame
	expected[0], expected[1], expected[len(expected)-1] = 129, 128, 1
	if got, err := monochrome(data); err != nil || got != expected {
		t.Fatal("wrong bit order or geometry")
	}
	if _, err := monochrome(data[:len(data)-1]); err == nil {
		t.Fatal("accepted incomplete frame")
	}
	data[1] = '5'
	if _, err := monochrome(data); err == nil {
		t.Fatal("accepted unexpected format")
	}
}

func TestFocus(t *testing.T) {
	child := node{Focused: true, PID: 42, Shell: "xdg_shell"}
	child.Rect.Width, child.Rect.Height = 512, 384
	root := node{Nodes: []node{child}}
	if !root.owns(42) || root.owns(1) {
		t.Fatal("PID mismatch")
	}
	root.Floating = []node{child}
	if root.owns(42) {
		t.Fatal("floating window")
	}
	root.Floating = nil
	root.Nodes[0].Rect.X = 8
	if root.owns(42) {
		t.Fatal("incorrect window position")
	}
	root.Nodes[0].Rect.X = 0
	root.Nodes[0].Shell = "xwayland"
	if root.owns(42) {
		t.Fatal("unexpected protocol")
	}
	root.Nodes[0].Shell = "xdg_shell"
	root.Nodes[0].Focused = false
	if root.owns(42) {
		t.Fatal("missing focus")
	}
}

func TestClick(t *testing.T) {
	client, server := net.Pipe()
	defer client.Close()
	defer server.Close()
	server.SetDeadline(time.Now().Add(time.Second))
	done := make(chan error, 1)
	go func() { done <- click(client, 123, 54) }()
	// Motion and both button transitions need an explicit pointer frame.
	for _, packet := range [][]uint32{
		{4, 28<<16 | 1, 0, 123, 54, 512, 384}, {4, 8<<16 | 4},
		{4, 20<<16 | 2, 0, 0x110, 1}, {4, 8<<16 | 4},
		{4, 20<<16 | 2, 0, 0x110, 0}, {4, 8<<16 | 4},
	} {
		buf := make([]byte, len(packet)*4)
		if _, err := io.ReadFull(server, buf); err != nil {
			t.Fatal(err)
		}
		for i, want := range packet {
			if i != 2 && binary.NativeEndian.Uint32(buf[i*4:]) != want {
				t.Fatalf("unexpected packet %x", buf)
			}
		}
	}
	if err := <-done; err != nil {
		t.Fatal(err)
	}
}

func TestEncodeUpdate(t *testing.T) {
	var a, b frame
	for _, full := range [][]byte{encodeUpdate(&a, &b, 1, false), encodeUpdate(&a, &b, 3, true)} {
		if len(full) != 49158 || !bytes.HasPrefix(full, []byte("UW ")) {
			t.Fatal("missing full refresh")
		}
	}
	if string(encodeUpdate(&a, &b, 2, false)) != "UD 2 -\n" {
		t.Fatal("unchanged frame")
	}
	b[0] = 255
	b[len(b)-1] = 0x42
	rows := encodeUpdate(&a, &b, 2, false)
	if len(rows) != 268 || string(rows[:10]) != "UD 2 000ff" || string(rows[136:139]) != "17f" || string(rows[265:]) != "42\n" {
		t.Fatal("wrong row encoding")
	}
	for y := 0; y < 374; y++ {
		b[y*64] = 1
	}
	if len(encodeUpdate(&a, &b, 2, false)) != 375*131+6 {
		t.Fatal("wrong delta threshold")
	}
	b[374*64] = 1
	if !bytes.HasPrefix(encodeUpdate(&a, &b, 2, false), []byte("UW ")) {
		t.Fatal("full fallback")
	}
}

func TestBrowserKeys(t *testing.T) {
	var names []string
	for _, c := range "abcdefghijklmnopqrstuvwxyz0123456789" {
		names = append(names, string(c))
	}
	names = append(names, "space", "backspace", "enter", "escape", "tab", "period", "minus", "up", "down", "left", "right", "pageup", "pagedown", "back", "forward", "reload", "home")
	unique := map[stroke]bool{}
	for _, name := range names {
		verb, pos, key := parse("UW KEY "+name+" 0", true)
		if verb != "KEY" || pos != (point{}) || key.code == 0 || unique[key] {
			t.Fatalf("invalid key %q", name)
		}
		unique[key] = true
		if (key.mods == 8) != (name == "back" || name == "forward" || name == "home") {
			t.Fatalf("unexpected modifier for %q", name)
		}
	}
	for _, bad := range []string{"UW KEY clear 0", "UW KEY multiply 0", "UW KEY plus 0", "UW KEY x 1", "UW KEY CTRL 0", "UW KEY alt 0", "UW KEY q 0 extra", "UW KEY Q 0", "UW KEY  0", "UW KEY 123 0"} {
		if verb, _, _ := parse(bad, true); verb != "" {
			t.Fatalf("accepted %q", bad)
		}
	}
	if verb, _, _ := parse("UW KEY back 0", false); verb != "" {
		t.Fatal("browser shortcut in calculator mode")
	}
}

func TestBrowserShortcutRelease(t *testing.T) {
	t.Run("history", func(t *testing.T) { checkShortcut(t, browserKey("back"), 8, 105) })
	t.Run("location", func(t *testing.T) { checkShortcut(t, firefoxActions["location"], 4, 38) })
	t.Run("cut", func(t *testing.T) { checkShortcut(t, firefoxActions["cut"], 4, 45) })
	t.Run("copy", func(t *testing.T) { checkShortcut(t, firefoxActions["copy"], 4, 46) })
	t.Run("paste", func(t *testing.T) { checkShortcut(t, firefoxActions["paste"], 4, 47) })
}

func checkShortcut(t *testing.T, key stroke, modifier, code uint32) {
	client, server := net.Pipe()
	defer client.Close()
	defer server.Close()
	server.SetDeadline(time.Now().Add(time.Second))
	done := make(chan error, 1)
	go func() { done <- press(client, key) }()
	// The modifier must be cleared before the next ordinary keystroke.
	for _, packet := range [][]uint32{
		{5, 24<<16 | 2, modifier, 0, 0, 0},
		{5, 20<<16 | 1, 0, code, 1},
		{5, 20<<16 | 1, 0, code, 0},
		{5, 24<<16 | 2, 0, 0, 0, 0},
	} {
		got := make([]uint32, len(packet))
		if err := binary.Read(server, binary.NativeEndian, got); err != nil {
			t.Fatal(err)
		}
		for i, want := range packet {
			if i == 2 && len(packet) == 5 {
				continue
			} // monotonic event order, variable timestamp
			if got[i] != want {
				t.Fatalf("unexpected packet %v", got)
			}
		}
	}
	if err := <-done; err != nil {
		t.Fatal(err)
	}
}

func TestSeatAdvertisedFirst(t *testing.T) {
	var events, writes, want bytes.Buffer
	advertise := func(id uint32, name string) []uint32 {
		size := len(name) + 1
		data := make([]byte, (size+3)&^3)
		copy(data, name)
		args := []uint32{id, uint32(size)}
		for i := 0; i < len(data); i += 4 {
			args = append(args, binary.NativeEndian.Uint32(data[i:]))
		}
		request(&events, 2, 0, append(args, 7)...)
		return args
	}
	const keyboard = "zwp_virtual_keyboard_manager_v1"
	seat := advertise(57, "wl_seat")
	manager := advertise(80, keyboard)
	request(&want, 1, 1, 2)
	request(&want, 2, 0, append(manager, 1, 3)...)
	request(&want, 2, 0, append(seat, 1, 4)...)
	conn := struct {
		io.Reader
		io.Writer
	}{&events, &writes}
	if err := bind(conn, keyboard, "wl_seat"); err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(writes.Bytes(), want.Bytes()) {
		t.Fatalf("bind order: got %x want %x", writes.Bytes(), want.Bytes())
	}
}
