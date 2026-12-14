// An isolated Wayland application for the Unclassic RGB client.
package main

import (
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

type node struct {
	ID       uint64
	PID      int
	Focused  bool
	Shell    string
	Nodes    []node
	Floating []node `json:"floating_nodes"`
}

const trackViews = true

func editorKey(name string) stroke {
	if len(name) == 1 && name[0] >= 'A' && name[0] <= 'Z' {
		key := commonKey(string(name[0] - 'A' + 'a'))
		key.mods = 1
		return key
	}
	if key := commonKey(name); key.code != 0 {
		return key
	}
	return map[string]stroke{
		"home": {102, 0}, "new": {49, 4}, "window": {49, 5}, "open": {24, 4},
		"save": {31, 4}, "saveas": {31, 5}, "close": {17, 4}, "quit": {16, 4},
		"undo": {44, 4}, "cut": {45, 4}, "copy": {46, 4}, "paste": {47, 4},
		"all": {30, 4}, "find": {33, 4},
	}[name]
}

func (n node) collect(pid int, floating bool, f *focusInfo) bool {
	if n.PID != 0 || n.Shell != "" {
		if n.PID != pid || n.Shell != "xdg_shell" || n.ID == 0 {
			return false
		}
		if floating {
			f.Floating++
		} else {
			f.Tiled++
		}
		if n.Focused {
			if f.ID != 0 {
				return false
			}
			f.ID = n.ID
		}
	}
	for _, c := range n.Nodes {
		if !c.collect(pid, floating, f) {
			return false
		}
	}
	for _, c := range n.Floating {
		if !c.collect(pid, true, f) {
			return false
		}
	}
	return true
}

func active(pid int) (focusInfo, bool) {
	tree, err := fetchTree()
	var f focusInfo
	ok := err == nil && tree.collect(pid, false, &f) && f.ID != 0
	return f, ok
}
func focused(pid int) bool { _, ok := active(pid); return ok }

type point struct{ x, y uint32 }

// Bind single punctuation bytes to the fixed US layout. The only modifier
// these can introduce is Shift. Period and minus remain named editor keys.
var symbols = map[string]stroke{
	"!": {2, 1}, "@": {3, 1}, "#": {4, 1}, "$": {5, 1}, "%": {6, 1},
	"^": {7, 1}, "&": {8, 1}, "*": {9, 1}, "(": {10, 1}, ")": {11, 1},
	"_": {12, 1}, "=": {13, 0}, "+": {13, 1},
	"[": {26, 0}, "{": {26, 1}, "]": {27, 0}, "}": {27, 1},
	";": {39, 0}, ":": {39, 1}, "'": {40, 0}, "\"": {40, 1},
	"`": {41, 0}, "~": {41, 1}, "\\": {43, 0}, "|": {43, 1},
	",": {51, 0}, "<": {51, 1}, ">": {52, 1}, "/": {53, 0}, "?": {53, 1},
}

func parse(line string, hasKeyboard bool) (string, point, stroke) {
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
		if hasKeyboard {
			if key, ok := symbols[parts[2]]; len(approved) != 0 && ok {
				return "KEY", point{}, key
			}
			if key := editorKey(parts[2]); key.code != 0 {
				return "KEY", point{}, key
			}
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

func start(name string, args ...string) (*exec.Cmd, error) {
	cmd := exec.Command(name, args...)

	return cmd, cmd.Start()
}

func stop(cmd *exec.Cmd) {
	cmd.Process.Kill()
	cmd.Wait()
}

func selection(profile string) (string, error) {
	if path, ok := approved[profile]; ok {
		return path, nil
	}
	return "", errors.New("unapproved application")
}

// A managed worker receives a fixed key from its per-slot manager. The
// standalone pilot still reads the private bootstrap profile, which has a
// different meaning in a shared VM and must never be its fallback.
func editorTarget(args []string) (string, error) {
	if len(args) == 2 && args[0] == "--managed" {
		return selection(args[1])
	}
	if len(args) != 0 {
		return "", errors.New("invalid editor arguments")
	}
	if len(approved) == 0 {
		return "/usr/bin/mousepad", nil
	}
	key, err := os.ReadFile("/tmp/profile")
	if err != nil {
		return "", err
	}
	// These profiles are private to the disposable bootstrap. Never
	// expand the shared desktop's managed selection table.
	switch string(key) {
	case "kcalc":
		// Native Wayland only. A missing platform plugin must fail
		// instead of attempting an X11 or desktop service fallback.
		os.Setenv("QT_QPA_PLATFORM", "wayland")
		os.Setenv("QT_STYLE_OVERRIDE", "Fusion")
		return "/usr/bin/kcalc", nil
	case "gnome-2048":
		return "/usr/bin/gnome-2048", nil
	case "libreoffice-writer":
		return "/usr/lib/libreoffice/program/soffice.bin", nil
	}
	return selection(string(key))
}

func run() error {
	if os.Geteuid() == 0 {
		return errors.New("refusing privileged compositor")
	}
	editor, err := editorTarget(os.Args[1:])
	if err != nil {
		return err
	}
	managed := len(os.Args) > 1
	var conn net.Conn
	if managed {
		// Connect to the manager's private stream socket instead of stdin/stdout
		// so D-Bus activated helpers (e.g. AT-SPI SpiRegistry) cannot inject
		// stdout noise into the framed protocol stream.
		c, err := net.Dial("unix", filepath.Join(os.Getenv("XDG_RUNTIME_DIR"), "uc.sock"))
		if err != nil {
			return err
		}
		defer c.Close()
		conn = c
	}
	config := "/tmp/sway.conf"
	if managed {
		config = "/tmp/editor-sway.conf"
	}
	sway, err := start("sway", "-c", config)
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
	keyboard, err := device(path, bindKeyboard)
	if err != nil {
		return err
	}
	defer keyboard.Close()
	// Start Writer directly so the mapped PID must be the exact child.
	// The usual shell launcher forks and cannot satisfy this invariant.
	var flags []string
	writer := editor == "/usr/lib/libreoffice/program/soffice.bin"
	if writer {
		os.Setenv("SAL_USE_VCLPLUGIN", "gtk3")
		flags = []string{"--writer", "--norestore", "--nologo", "--nofirststartwizard"}
	}
	app, err := start(editor, flags...)
	if err != nil {
		return err
	}
	var exit appExit
	// A new Writer home can request a restart (exit 81). Only the
	// pre-map child can do this, once. Never adopt another process.
	var firstExit chan error
	if writer {
		firstExit = make(chan error, 1)
		go func(first *exec.Cmd, done chan error) { done <- first.Wait() }(app, firstExit)
	}
	defer func() {
		if app == nil {
			return
		}
		if firstExit != nil {
			app.Process.Kill()
			<-firstExit
			return
		}
		if exit.done == nil {
			stop(app)
			return
		}
		// The watcher owns Wait even on a protocol error. Process.Kill
		// cannot signal an already reaped or recycled process.
		app.Process.Kill()
		<-exit.done
	}()
	pid := app.Process.Pid
	limit := 120
	if writer {
		limit = 240
	}
	for i := 0; i < limit; i++ {
		time.Sleep(100 * time.Millisecond)
		select {
		case cause := <-firstExit:
			firstExit = nil
			app = nil
			var ended *exec.ExitError
			if !errors.As(cause, &ended) || ended.ExitCode() != 81 {
				return errors.New("Writer exited before mapping")
			}
			next, err := start(editor, flags...)
			if err != nil {
				return err
			}
			app = next
			pid = app.Process.Pid
			continue
		default:
		}
		if !focused(pid) {
			continue
		}
		exe, err := os.Readlink(fmt.Sprintf("/proc/%d/exe", pid))
		if err != nil || exe != editor {
			return errors.New("unexpected application executable")
		}
		var in io.Reader = conn
		var out io.Writer = conn
		if !managed {
			// Standalone launch opens the port only after starting the
			// app. Managed launches use the private socket opened above.
			port, err := os.OpenFile("/run/uc-frames", os.O_RDWR, 0)
			if err != nil {
				return err
			}
			defer port.Close()
			in, out = port, port
		}
		marker := "MOUSEPAD"
		if len(approved) != 0 {
			marker = "LIBRARY"
		}
		if _, err = fmt.Fprintf(out, "%s %d %s\n", marker, pid, exe); err != nil {
			return err
		}
		if managed {
			// Only the mapped, executable-checked child can prove normal
			// exit. A Quit shortcut can instead open a save dialog.
			exit.done = make(chan struct{})
			if firstExit != nil {
				ch := firstExit
				firstExit = nil
				go func() {
					exit.err = <-ch
					close(exit.done)
				}()
			} else {
				go func() {
					exit.err = app.Wait()
					close(exit.done)
				}()
			}
		}
		return colourServe(ptr, keyboard, pid, in, out, &exit)
	}
	return errors.New("application did not map")
}

func main() {
	if err := run(); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}

// A manual GET cannot reissue an older image while a modal is appearing.
func (last focusInfo) current(active focusInfo) bool {
	return last.ID != 0 && last == active
}
