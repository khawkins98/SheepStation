package main

import (
	"bytes"
	"encoding/hex"
	"io"
	"strings"
	"testing"
	"testing/iotest"
)

func exchange(t *testing.T, input io.Reader, headers ...string) []bitmap {
	t.Helper()
	var output bytes.Buffer
	serve(input, &output)
	frames := make([]bitmap, len(headers))
	for i, header := range headers {
		prefix := "UC " + header + " "
		if string(output.Next(len(prefix))) != prefix {
			t.Fatalf("reply %d expected %q", i, prefix)
		}
		record, err := output.ReadString('\n')
		if err != nil || len(record) < 8194 {
			t.Fatal("short record")
		}
		menu, data := record[:len(record)-8193], record[len(record)-8193:]
		expected := "STEP:Advance Sunrise|INVERT:Invert Landscape"
		if header[0] == '2' {
			expected = "STEP:Advance Orbit|INVERT:Invert Space"
		}
		if err != nil || (menu != expected+" " && menu != expected+"|RESET:Restore Original ") {
			t.Fatalf("reply %d wrong menu %q", i, menu)
		}

		if err != nil || len(data) != 8193 || data != strings.ToLower(data) {
			t.Fatalf("reply %d invalid framing", i)
		}
		if _, err := hex.Decode(frames[i][:], []byte(data[:8192])); err != nil {
			t.Fatal(err)
		}
	}
	if output.Len() != 0 {
		t.Fatal("unexpected output")
	}
	return frames
}

func TestSerial(t *testing.T) {
	input := "UC 1 GET 0 0\r\nUC 2 GET 0 0\nUC 2 INVERT 0 0\n" +
		"UC 1 STEP 0 0\nUC 1 STAMP 255 127\nUC 1 UNDO 0 0\n" +
		"UC 1 UNDO 0 0\nUC 2 RESET 0 0\nUC 2 UNDO 0 0\nUC 1 GET 0 0\n"
	f := exchange(t, iotest.OneByteReader(strings.NewReader(input)),
		"1 1 0 0", "2 1 0 0", "2 2 1 1", "1 2 1 0", "1 3 1 0", "1 4 0 0",
		"1 4 0 0", "2 3 1 0", "2 4 0 1", "1 4 0 0")
	for i, b := range f[1] {
		if f[2][i] != ^b {
			t.Fatal("INVERT did not complement every bit")
		}
	}
	if f[0] == f[1] || f[0] == f[3] || f[3] == f[4] || f[3] != f[5] || f[5] != f[6] || f[1] != f[7] || f[8] != f[2] || f[3] != f[9] {
		t.Fatal("unexpected scene after interaction")
	}
}

func TestClippingAndBitOrder(t *testing.T) {
	var b bitmap
	b.ink(0, 0, 16)
	b.ink(255, 127, 16)
	if b[0] != 128 || b[4095] != 1 {
		t.Fatal("wrong QuickDraw bit order")
	}
	b = bitmap{}
	b.spark(255, 127)
	if b[4095]&1 == 0 || b[0] != 0 || b[4096-32] != 0 {
		t.Fatal("corner wrapped")
	}
	b.spark(255, 127)
	if b != (bitmap{}) {
		t.Fatal("spark did not toggle off")
	}
}

func TestCycle(t *testing.T) {
	for _, id := range []int{1, 2} {
		var d document
		seen := make(map[bitmap]bool)
		original := d.view.render(id)
		for i := 0; i < 12; i++ {
			seen[d.view.render(id)] = true
			d.apply("STEP", 0, 0)
		}
		if len(seen) != 12 || d.view.render(id) != original {
			t.Fatalf("scene %d missing animation frames", id)
		}
	}
}

func TestIgnoreMalformed(t *testing.T) {
	input := "UC 0 GET 0 0\nUC 3 GET 0 0\nUC 1 STAMP 256 0\nUC 1 STAMP 0 128\n" +
		"UC 1 STAMP -1 0\nUC 1 STAMP 0 1 extra\nUC 1 BAD 0 0\nUC 2 STAMP 0 0\x00\n" +
		strings.Repeat("x", 128) + "UC 1 STEP 0 0\nUC 1 GET 0 0\nUC 2 INVERT 0 0"
	exchange(t, strings.NewReader(input), "1 1 0 0")
}

func TestMenuState(t *testing.T) {
	var d document
	for _, action := range []string{"STEP", "RESET", "INVERT", "UNDO"} {
		d.apply(action, 0, 0)
		if strings.Contains(d.menu(2), "RESET:") != (action == "STEP" || action == "INVERT") {
			t.Fatal(action)
		}
	}
}
