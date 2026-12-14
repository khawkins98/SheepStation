// An isolated Wayland application for the Unclassic RGB client.
package main

import (
	"bufio"
	"bytes"
	"context"
	"errors"
	"fmt"
	"io"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"strconv"
	"strings"
	"time"
)

const width, height = 512, 384

type frame [width * height / 8]byte

// A fixed compositor output keeps mouse and QuickDraw coordinates identical.
// Refuse to capture any pixels if an unexpected client acquires focus.
type node struct {
	ID       uint64
	PID      int
	Focused  bool
	Shell    string
	Rect     struct{ X, Y, Width, Height int }
	Nodes    []node
	Floating []node `json:"floating_nodes"`
}

func (n node) owns(pid int) bool {
	if len(n.Floating) > 0 {
		return false
	}
	if n.Focused {
		r := n.Rect
		return n.PID == pid && n.Shell == "xdg_shell" && r.X == 0 && r.Y == 0 && r.Width == width && r.Height == height
	}
	for _, child := range n.Nodes {
		if child.owns(pid) {
			return true
		}
	}
	return false
}

func invoke(name string, args ...string) ([]byte, error) {
	ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
	defer cancel()
	cmd := exec.CommandContext(ctx, name, args...)

	return cmd.Output()
}

// Single session, one dispatcher. Refuse a new toplevel even when
// the browser reuses the process and fullscreen dimensions.
var targetID uint64

func (n node) selected() uint64 {
	if n.Focused {
		return n.ID
	}
	for _, child := range n.Nodes {
		if id := child.selected(); id != 0 {
			return id
		}
	}
	return 0
}
func (n node) matches(pid int) bool {
	if !n.owns(pid) {
		return false
	}
	id := n.selected()
	if id == 0 {
		return false
	}
	if targetID == 0 {
		targetID = id
	}
	return id == targetID
}

// Single-view clients retain their original UR-only wire format. Their
// process check is authoritative and there is no separate dialog token.
const trackViews = false

func active(pid int) (focusInfo, bool)             { return focusInfo{}, focused(pid) }
func (last focusInfo) current(view focusInfo) bool { return last == view }

func focused(pid int) bool {
	tree, err := fetchTree()
	if err != nil {
		return false
	}
	if !rgb {
		return tree.owns(pid)
	}
	return tree.matches(pid)
}

func monochrome(data []byte) (frame, error) {
	var result frame
	prefix := []byte("P6\n512 384\n255\n")
	if !bytes.HasPrefix(data, prefix) || len(data) != len(prefix)+width*height*3 {
		return result, errors.New("unexpected capture format")
	}
	rgb := data[len(prefix):]
	for i := 0; i < width*height; i++ {
		p := rgb[i*3:]
		if 3*int(p[0])+6*int(p[1])+int(p[2]) < 1800 {
			result[i/8] |= 128 >> (i & 7)
		}
	}
	return result, nil
}

func capture(pid int) (frame, error) {
	if !focused(pid) {
		return frame{}, errors.New("application lost focus")
	}
	data, err := invoke("grim", "-g", "0,0 512x384", "-t", "ppm", "-")
	if err != nil {
		return frame{}, err
	}
	if !focused(pid) {
		return frame{}, errors.New("focus changed during capture")
	}
	return monochrome(data)
}

type point struct{ x, y uint32 }

// This demo's keys are button shortcuts for this exact galculator
// layout. No keyboard events or host shortcuts reach the compositor.
var keys = map[string]point{
	"7": {54, 195}, "8": {155, 195}, "9": {256, 195}, "divide": {357, 195},
	"4": {54, 248}, "5": {155, 248}, "6": {256, 248}, "multiply": {357, 248},
	"1": {54, 301}, "2": {155, 301}, "3": {256, 301}, "minus": {357, 301},
	"0": {54, 354}, "period": {155, 354}, "plus": {357, 354}, "enter": {459, 328},
	"clear": {419, 89}, "backspace": {480, 89},
}

// Fixed Ctrl chords for the shared Firefox Edit and Navigate menus.
var firefoxActions = map[string]stroke{
	"location": {38, 4}, "find": {33, 4}, "next": {34, 4},
	"all": {30, 4}, "undo": {44, 4}, "cut": {45, 4},
	"copy": {46, 4}, "paste": {47, 4},
}

// Key interpretation is exclusive to the application that owns the seat.
// In particular, a calculator command must never become a browser click.
func parse(line string, browser bool) (string, point, stroke) {
	parts := strings.Split(line, " ")
	if len(parts) != 4 || parts[0] != "UW" {
		return "", point{}, stroke{}
	}
	switch parts[1] {
	case "GET":
		if parts[2] == "0" && parts[3] == "0" {
			return "GET", point{}, stroke{}
		}
	case "KEY":
		if parts[3] != "0" {
			break
		}
		if browser {
			// Shared Firefox only. Never accept raw Linux modifier masks
			// or give a standalone monochrome session new shortcuts.
			if rgb {
				if key, ok := firefoxActions[parts[2]]; ok {
					return "KEY", point{}, key
				}
			}
			if key := browserKey(parts[2]); key.code != 0 {
				return "KEY", point{}, key
			}
		} else if key, ok := keys[parts[2]]; ok {
			return "KEY", key, stroke{}
		}
	case "CLICK":
		x, e1 := strconv.ParseUint(parts[2], 10, 16)
		y, e2 := strconv.ParseUint(parts[3], 10, 16)
		if e1 == nil && e2 == nil && x < width && y < height {
			return "CLICK", point{uint32(x), uint32(y)}, stroke{}
		}
	}
	return "", point{}, stroke{}
}

// The single-outstanding-request stream establishes the previous frame.
// GET always supplies a full refresh. Keep each delta smaller than a full
// hex frame, including the three hex digits identifying each changed row.
func encodeUpdate(previous, current *frame, revision uint32, full bool) []byte {
	const stride = width / 8
	var line bytes.Buffer
	if !full && revision > 1 {
		fmt.Fprintf(&line, "UD %d ", revision)
		rows := 0
		for y := 0; y < height; y++ {
			start := y * stride
			row := current[start : start+stride]
			if !bytes.Equal(row, previous[start:start+stride]) {
				rows++
				if rows > 375 {
					break
				}
				fmt.Fprintf(&line, "%03x%x", y, row)
			}
		}
		if rows == 0 {
			line.WriteByte('-')
		}
		if rows <= 375 {
			line.WriteByte('\n')
			return line.Bytes()
		}
		line.Reset()
	}
	fmt.Fprintf(&line, "UW %d %x\n", revision, current[:])
	return line.Bytes()
}

func serve(ptr, keyboard net.Conn, pid int, in io.Reader, out io.Writer) error {
	first, err := capture(pid)
	if err != nil {
		return err
	}
	if first == (frame{}) {
		return errors.New("blank frame")
	}
	ready := "UW READY"
	if keyboard != nil {
		ready += " WEB"
	}
	if _, err := fmt.Fprintln(out, ready); err != nil {
		return err
	}
	if rgb {
		return colourServe(ptr, keyboard, pid, in, out, &appExit{})
	}
	r := bufio.NewScanner(in)
	r.Buffer(make([]byte, 64), 64)
	var revision uint32
	var previous frame
	for r.Scan() {
		verb, args, key := parse(r.Text(), keyboard != nil)
		if verb == "" {
			return errors.New("unexpected input")
		}
		if !focused(pid) {
			return errors.New("unexpected app")
		}
		if verb != "GET" {
			if key.code != 0 {
				if err := press(keyboard, key); err != nil {
					return err
				}
			} else if err := click(ptr, args.x, args.y); err != nil {
				return err
			}
			// Page navigation takes longer than GTK input. GET can force
			// another frame if the document is still rendering.
			delay := 90 * time.Millisecond
			if keyboard != nil && (verb == "CLICK" || key.mods != 0 || key.code == browserKey("reload").code) {
				delay = 300 * time.Millisecond
			}
			time.Sleep(delay)
		}
		pixels, err := capture(pid)
		if err != nil {
			return err
		}
		revision++
		if _, err := out.Write(encodeUpdate(&previous, &pixels, revision, verb == "GET")); err != nil {
			return err
		}
		previous = pixels
	}
	return r.Err()
}

func start(name string, args ...string) (*exec.Cmd, error) {
	cmd := exec.Command(name, args...)

	return cmd, cmd.Start()
}

func stop(cmd *exec.Cmd) {
	cmd.Process.Kill()
	cmd.Wait()
}

// Shared app workers use the credited stream. Standalone callers keep
// their original monochrome protocol and profile.
var rgb bool

func run() error {
	if os.Geteuid() == 0 {
		return errors.New("refusing privileged compositor")
	}
	sway, err := start("sway", "-c", "/tmp/sway.conf")
	if err != nil {
		return err
	}
	defer stop(sway)
	dir := os.Getenv("XDG_RUNTIME_DIR")
	for i := 0; ; i++ {
		ipc, _ := filepath.Glob(dir + "/sway-ipc.*.sock")
		display, _ := filepath.Glob(dir + "/wayland-?")
		if len(ipc) == 1 && len(display) == 1 {
			os.Setenv("SWAYSOCK", ipc[0])
			os.Setenv("WAYLAND_DISPLAY", filepath.Base(display[0]))
			break
		}
		if i == 100 {
			return errors.New("no compositor sockets")
		}
		time.Sleep(50 * time.Millisecond)
	}
	path := filepath.Join(dir, os.Getenv("WAYLAND_DISPLAY"))
	ptr, err := device(path, bindPointer)
	if err != nil {
		return err
	}
	defer ptr.Close()
	var keyboard net.Conn
	name, args, delay := "galculator", []string{}, 300*time.Millisecond
	if len(os.Args) == 2 && os.Args[1] == "--browser" {
		if rgb {
			// Only the credited Firefox helper has been measured at 120 Hz.
			// Request the shorter interval once before launching the client.
			// Unsupported modes keep the existing headless output. Neither the
			// Mac scanout nor the one-frame credit changes.
			_, _ = invoke("swaymsg", "output * mode 512x384@120Hz")
		}
		keyboard, err = device(path, bindKeyboard)
		if err != nil {
			return err
		}
		defer keyboard.Close()
		name = "firefox"
		args = []string{"-profile", filepath.Join(os.Getenv("HOME"), "profile"), "file:///tmp/www/index.html"}
		delay = 2 * time.Second
	}
	app, err := start(name, args...)
	if err != nil {
		return err
	}
	defer stop(app)
	for i := 0; i < 120; i++ {
		time.Sleep(100 * time.Millisecond)
		if focused(app.Process.Pid) {
			time.Sleep(delay)
			// Match the exact pinned Alpine executable before announcing the slot.
			// A title or a new window with a matching client name cannot prove identity.
			want := "/usr/bin/galculator"
			if keyboard != nil {
				want = "/usr/lib/firefox/firefox"
			}
			exe, err := os.Readlink(fmt.Sprintf("/proc/%d/exe", app.Process.Pid))
			if err != nil {
				return err
			}
			if exe != want {
				return errors.New("unexpected application executable")
			}
			if rgb {
				if _, err = fmt.Fprintf(os.Stdout, "APP %d %s\n", app.Process.Pid, exe); err != nil {
					return err
				}
			}
			return serve(ptr, keyboard, app.Process.Pid, os.Stdin, os.Stdout)
		}
	}
	return fmt.Errorf("%s pid %d did not map", name, app.Process.Pid)
}

func main() {
	if len(os.Args) == 3 && os.Args[1] == "--manager" {
		if err := manager(os.Args[2]); err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(1)
		}
		return
	}
	if len(os.Args) > 1 && os.Args[1] == "--rgb" {
		rgb = true
		os.Args = os.Args[1:]
	}
	if err := run(); err != nil {
		fmt.Fprintln(os.Stderr, "UW ERROR", err)
		os.Exit(1)
	}
}
