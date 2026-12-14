package main

import (
	"bytes"
	"io"
	"os/exec"
	"testing"
)

func TestTrialIsNotManaged(t *testing.T) {
	for _, name := range []string{"kcalc"} {
		if _, err := editorTarget([]string{"--managed", name}); err == nil {
			t.Fatal("trial entered managed session", name)
		}
	}
}

func TestOnlyOneOwnedFocus(t *testing.T) {
	tile := node{PID: 7, Shell: "xdg_shell", ID: 5}
	front := node{PID: 7, Shell: "xdg_shell", ID: 8, Focused: true}
	tree := node{Nodes: []node{tile, {PID: 7, Shell: "xdg_shell", ID: 6}}, Floating: []node{front}}
	var f focusInfo
	if !tree.collect(7, false, &f) || f != (focusInfo{8, 2, 1}) {
		t.Fatal(f)
	}
	tree.Nodes[1].PID = 15
	if tree.collect(7, false, &focusInfo{}) {
		t.Fatal("foreign view")
	}
	tree.Nodes[1].PID = 7
	tree.Nodes[1].Focused = true
	if tree.collect(7, false, &focusInfo{}) {
		t.Fatal("two focused nodes")
	}
	tree.Nodes[1].Focused = false
	tree.Floating[0].Shell = "xwayland"
	if tree.collect(7, false, &focusInfo{}) {
		t.Fatal("other shell")
	}
}
func TestMenuAndKeyboard(t *testing.T) {
	for name, want := range map[string]stroke{"saveas": {31, 5}, "window": {49, 5}, "open": {24, 4}, "close": {17, 4}, "quit": {16, 4}, "escape": {1, 0}, "a": {30, 0}, "A": {30, 1}, "Z": {44, 1}, "z": {44, 0}} {
		kind, _, got := parse("UW KEY "+name+" 0", true)
		if kind != "KEY" || got != want {
			t.Fatal(name, got)
		}
	}
	for _, bad := range []string{"UW KEY refresh 0", "UW KEY alt 0", "UW KEY new 1", "UW KEY new 0 EXTRA", "UW CLICK 512 384"} {
		if action, _, _ := parse(bad, true); action != "" {
			t.Fatal(bad)
		}
	}
}

func TestRefreshRequiresLiveView(t *testing.T) {
	old := focusInfo{5, 1, 0}
	modal := focusInfo{6, 1, 1}
	if !old.current(old) || old.current(modal) || (focusInfo{}).current(focusInfo{}) {
		t.Fatal("stale refresh could reuse a former target")
	}
}

func TestClosedProfile(t *testing.T) {
	for _, bad := range []string{"", "Mousepad", "../mousepad", "mousepad\n", "mousepad --help", "/usr/bin/abiword", "sh"} {
		if _, err := selection(bad); err == nil {
			t.Fatalf("accepted %q", bad)
		}
	}
	for key, expected := range approved {
		if path, err := selection(key); err != nil || path != expected {
			t.Fatalf("unexpected executable for %q", key)
		}
	}
}

func TestLibrarySymbols(t *testing.T) {
	for _, row := range []struct {
		plain, shifted string
		first          uint32
	}{
		{"            ", "!@#$%^&*()_+", 2},
		{"=", " ", 13},
		{"[]", "{}", 26},
		{";'`", ":\"~", 39},
		{"\\", "|", 43},
		{", /", "<>?", 51},
	} {
		for mod, keys := range []string{row.plain, row.shifted} {
			for i, ch := range keys {
				if ch == ' ' {
					continue
				}
				command := "UW KEY " + string(ch) + " 0"
				verb, _, got := parse(command, true)
				want := stroke{row.first + uint32(i), uint32(mod)}
				if len(approved) == 0 {
					if verb != "" {
						t.Fatal("legacy accepted", command)
					}
				} else if verb != "KEY" || got != want {
					t.Fatalf("%s produced %v, want %v", command, got, want)
				}
				if verb, _, _ := parse(command, false); verb != "" {
					t.Fatal("keyboard disabled", command)
				}
			}
		}
	}
	for _, cmd := range []string{"UW KEY ++ 0", "UW KEY + 1", "UW KEY . 0", "UW KEY - 0", "UW KEY + 0 extra"} {
		if action, _, _ := parse(cmd, true); action != "" {
			t.Fatal("accepted", cmd)
		}
	}
}

func TestManagedEditorTarget(t *testing.T) {
	for _, args := range [][]string{
		{"--managed"}, {"mousepad"}, {"--managed", "mousepad", "extra"},
		{"--managed", "/usr/bin/mousepad"}, {"--managed", "sh"}, {"--managed", "M"},
	} {
		if _, err := editorTarget(args); err == nil {
			t.Fatal("unexpected managed launch", args)
		}
	}
	if len(approved) == 0 {
		if got, err := editorTarget(nil); err != nil || got != "/usr/bin/mousepad" {
			t.Fatal(got, err)
		}
		if _, err := editorTarget([]string{"--managed", "mousepad"}); err == nil {
			t.Fatal("standalone helper entered managed mode")
		}
		return
	}
	for app, want := range map[string]string{
		"mousepad":           "/usr/bin/mousepad",
		"abiword":            "/usr/bin/abiword",
		"gnumeric":           "/usr/bin/gnumeric-1.12.60",
		"ristretto":          "/usr/bin/ristretto",
		"libreoffice-writer": "/usr/lib/libreoffice/program/soffice.bin",
		"gnome-2048":         "/usr/bin/gnome-2048",
	} {
		if got, err := editorTarget([]string{"--managed", app}); err != nil || got != want {
			t.Fatal(app, got, err)
		}
	}
}

// Simulate the manager retiring its input after receiving the marker.
type exitPipe struct {
	bytes.Buffer
	input chan string
}

func (p *exitPipe) Write(b []byte) (int, error) {
	close(p.input)
	return p.Buffer.Write(b)
}

func TestManagedExitCredit(t *testing.T) {
	for _, pending := range []bool{false, true} {
		out := &exitPipe{input: make(chan string, 2)}
		g := gate{seq: 7, pending: pending}
		if pending {
			out.input <- "UW KEY quit 0"
			out.input <- "UW ACK 7 0"
		}
		x := appExit{done: make(chan struct{})}
		app := exec.Command("/usr/bin/true")
		if err := app.Start(); err != nil {
			t.Fatal(err)
		}
		go func() {
			x.err = app.Wait()
			close(x.done)
		}()
		err := x.finish(lostView, 123, &g, out.input, nil, out)
		if err != io.EOF || g.pending || out.String() != "UE CLOSED 123\n" {
			t.Fatal(err, g.pending, out.String())
		}
	}
}

func TestManagedExitRejected(t *testing.T) {
	for _, why := range []string{"standalone", "running", "failed", "disconnect", "output", "invalid", "uncredited", "premature", "capture"} {
		t.Run(why, func(t *testing.T) {
			x := appExit{done: make(chan struct{})}
			g := gate{seq: 2}
			input := make(chan string, 1)
			failed := make(chan error, 1)
			cause := lostView
			switch why {
			case "standalone":
				x.done = nil
			case "running":
				// A user request to quit may still be waiting on a save dialog.
				input <- "UW KEY quit 0"
			case "failed":
				x.err = exec.Command("/usr/bin/false").Run()
				if _, ok := x.err.(*exec.ExitError); !ok {
					t.Fatal(x.err)
				}
			case "disconnect":
				close(input)
			case "output":
				failed <- io.ErrClosedPipe
			case "invalid":
				g.pending = true
				input <- "UW ACK 1 0"
			case "uncredited":
				g.pending = true
				close(input)
			case "premature":
				g.seq = 0
			case "capture":
				cause = io.ErrUnexpectedEOF
			}
			if x.done != nil && why != "running" {
				close(x.done)
			}
			out := &exitPipe{input: input}
			if err := x.finish(cause, 123, &g, input, failed, out); err == nil || out.Len() != 0 {
				t.Fatal(err, out.String())
			}
		})
	}
}
