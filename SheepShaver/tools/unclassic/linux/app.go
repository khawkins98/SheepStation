package main

import (
	"bufio"
	"bytes"
	"fmt"
	"io"
	"strconv"
	"strings"
)

type scene struct {
	phase    int
	inverted bool
	stamps   bitmap
}

type document struct {
	view, before scene
	undo         bool
	revision     uint32
}

func (d *document) apply(verb string, x, y int) bool {
	previous := d.view
	switch verb {
	case "GET":
		return true
	case "UNDO":
		if !d.undo {
			return true
		}
		d.view = d.before
	case "STAMP":
		d.view.stamps.spark(x, y)
	case "INVERT":
		d.view.inverted = !d.view.inverted
	case "RESET":
		d.view = scene{}
	case "STEP":
		d.view.phase = (d.view.phase + 1) % 12
	default:
		return false
	}
	if d.view != previous {
		d.before, d.undo = previous, verb != "UNDO"
		d.revision++
	}
	return true
}

func (s *scene) render(id int) bitmap {
	var frame bitmap
	if id == 1 {
		frame.alpine(s.phase)
	} else {
		frame.orbit(s.phase)
	}
	for i, mask := range s.stamps {
		frame[i] ^= mask
		if s.inverted {
			frame[i] = ^frame[i]
		}
	}
	return frame
}

func coord(s string, limit int) (int, bool) {
	n, err := strconv.ParseUint(s, 10, 8)
	return int(n), err == nil && int(n) < limit
}

func flag(b bool) int {
	if b {
		return 1
	}
	return 0
}

// Export the actions for this document together with its pixels. The
// Macintosh owns shortcuts and system menus, while Linux names the actions
// and suppresses Reset when the drawing already has its original state.
func (d *document) menu(id int) string {
	actions := "STEP:Advance Sunrise|INVERT:Invert Landscape"
	if id == 2 {
		actions = "STEP:Advance Orbit|INVERT:Invert Space"
	}
	if d.view != (scene{}) {
		actions += "|RESET:Restore Original"
	}
	return actions
}

func serve(in io.Reader, out io.Writer) {
	docs := [2]document{{revision: 1}, {revision: 1}}
	r := bufio.NewReaderSize(in, 64)
	discard := false
	for {
		line, err := r.ReadSlice('\n')
		// Discard the whole oversized request, even a plausible trailing command.
		if err == bufio.ErrBufferFull {
			discard = true
			continue
		}
		if err != nil {
			return
		}
		if discard {
			discard = false
			continue
		}
		cmd := strings.Split(string(bytes.TrimSuffix(line[:len(line)-1], []byte{'\r'})), " ")
		if len(cmd) != 5 || cmd[0] != "UC" || (cmd[1] != "1" && cmd[1] != "2") {
			continue
		}
		id := int(cmd[1][0] - '0')
		x, xok := coord(cmd[3], width)
		y, yok := coord(cmd[4], height)
		d := &docs[id-1]
		if !xok || !yok || !d.apply(cmd[2], x, y) {
			continue
		}
		frame := d.view.render(id)
		if _, err := fmt.Fprintf(out, "UC %d %d %d %d %s %x\n", id, d.revision, flag(d.undo), flag(d.view.inverted), d.menu(id), frame[:]); err != nil {
			return
		}
	}
}
