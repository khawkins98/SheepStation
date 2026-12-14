package main

import (
	"bytes"
	"fmt"
	"io"
	"net"
	"os"
	"path/filepath"
	"slices"
	"syscall"
	"testing"
)

func TestManagedCommands(t *testing.T) {
	storage := map[string]string{
		"XDG_CONFIG_HOME": ".config",
		"XDG_DATA_HOME":   ".local/share",
		"XDG_CACHE_HOME":  ".cache",
		"XDG_STATE_HOME":  ".local/state",
	}
	for key := range storage {
		t.Setenv(key, "/mac/unsafe")
	}
	t.Setenv("HOME", "/home/original")
	t.Setenv("XDG_RUNTIME_DIR", "/run/original")
	tmp := t.TempDir()
	t.Setenv("TMPDIR", tmp)
	// Consume the same UPrf, action, label and package contract as the
	// Classic launcher and the host's synthetic Finder media.
	fixture, err := os.Open("../applications/testdata/slots.txt")
	if err != nil {
		t.Fatal(err)
	}
	defer fixture.Close()
	for _, letter := range "WCMAGRLP" {
		var profile, label, name string
		var action int
		if _, err := fmt.Fscan(fixture, &profile, &action, &label, &name); err != nil || len(profile) != 6 || profile[1] != byte(letter) {
			t.Fatal("invalid slot fixture", letter, err)
		}
		slot := string(letter)
		dir := t.TempDir()
		cmd, err := worker(slot, dir)
		if err != nil {
			t.Fatal(err)
		}
		legacy := name == "firefox" || name == "galculator"
		for key, leaf := range storage {
			want := filepath.Join(dir, "Home", leaf)
			if legacy {
				want = "/mac/unsafe"
			}
			if !slices.Contains(cmd.Environ(), key+"="+want) {
				t.Fatalf("slot %s needs %s=%s", slot, key, want)
			}
		}
		if legacy {
			want := []string{"/tmp/helper", "--rgb"}
			if name == "firefox" {
				want = append(want, "--browser")
			}
			if !slices.Equal(cmd.Args, want) || cmd.Dir != "" || launchParent(slot) != "/home/original" {
				t.Fatal(slot, cmd)
			}
			for _, entry := range []string{"HOME=" + dir, "XDG_RUNTIME_DIR=" + dir, "TMPDIR=" + tmp} {
				if !slices.Contains(cmd.Environ(), entry) {
					t.Fatal(slot, entry)
				}
			}
			continue
		}
		want := []string{"/usr/bin/dbus-run-session", "--", "/tmp/library-helper", "--managed", name}
		home := filepath.Join(dir, "Home")
		if !slices.Equal(cmd.Args, want) || cmd.Dir != home || !cmd.SysProcAttr.Setpgid {
			t.Fatal(slot, cmd)
		}
		for key, leaf := range map[string]string{"HOME": "Home", "PWD": "Home", "XDG_RUNTIME_DIR": "run", "TMPDIR": "tmp"} {
			path := filepath.Join(dir, leaf)
			if !slices.Contains(cmd.Environ(), key+"="+path) {
				t.Fatalf("slot %s needs a private %s", slot, key)
			}
			info, err := os.Lstat(path)
			if err != nil || !info.IsDir() || info.Mode().Perm() != 0700 {
				t.Fatalf("unexpected directory %s: %v, %v", path, info, err)
			}
		}
		if err := libraryProfile(launchHome(slot, dir), []byte("platinum"), true); err != nil {
			t.Fatal(err)
		}
		if _, err := os.Stat(filepath.Join(dir, ".config")); !os.IsNotExist(err) {
			t.Fatal("profile staged alongside Home")
		}
		if _, err := worker(slot, dir); !os.IsExist(err) {
			t.Fatal("must not reuse a launch directory", err)
		}
	}
	for _, slot := range []string{"", "m", "D", "N", "S", "T", "M ", "MA", "mousepad", "../M"} {
		if _, err := worker(slot, t.TempDir()); err == nil {
			t.Fatalf("unexpected worker for %q", slot)
		}
	}
}

func TestDocumentSocketPaths(t *testing.T) {
	t.Setenv("HOME", "/mac")
	for _, slot := range []string{"M", "A", "G", "R", "L", "P"} {
		parent := launchParent(slot)
		if parent != "/home/editor"+slot {
			t.Fatal(parent)
		}
		// Linux sockaddr_un.sun_path includes the trailing NUL. Budget
		// ten digits for MkdirTemp and both numeric sway socket fields.
		root := filepath.Join(parent, "launch-4294967295")
		for _, socket := range []string{"run/wayland-1", "run/sway-ipc.4294967295.4294967295.sock", "run/uc.sock", "tmp/dbus-0123456789"} {
			if path := filepath.Join(root, socket); len(path) >= 108 {
				t.Fatal("socket path too long", path)
			}
		}
	}
}

func TestLibraryBookmark(t *testing.T) {
	for _, sharing := range []bool{false, true} {
		dir := t.TempDir()
		if err := libraryProfile(dir, []byte("platinum"), sharing); err != nil {
			t.Fatal(err)
		}
		gtk := filepath.Join(dir, ".config/gtk-3.0")
		if data, err := os.ReadFile(filepath.Join(gtk, "gtk.css")); err != nil || string(data) != "platinum" {
			t.Fatal(string(data), err)
		}
		data, err := os.ReadFile(filepath.Join(gtk, "bookmarks"))
		if sharing {
			if err != nil || string(data) != "file:///mac Mac OS 9\n" {
				t.Fatal(string(data), err)
			}
		} else if !os.IsNotExist(err) {
			t.Fatal("bookmark without volume service")
		}
	}
}

func TestBridgeSocketIsolationAndClose(t *testing.T) {
	dir := t.TempDir()
	sock := filepath.Join(dir, "uc.sock")
	ln, err := net.Listen("unix", sock)
	if err != nil {
		t.Fatal(err)
	}
	requests := make(chan string, 1)
	var port bytes.Buffer
	done := make(chan error, 1)
	go func() { done <- bridgeSocket(ln, requests, &port) }()

	conn, err := net.Dial("unix", sock)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := io.WriteString(conn, "LIBRARY 42 /usr/bin/gnome-2048\n"); err != nil {
		t.Fatal(err)
	}
	requests <- "UW GET 0 0"
	buf := make([]byte, 32)
	n, err := conn.Read(buf)
	if err != nil || string(buf[:n]) != "UW GET 0 0\n" {
		t.Fatal(n, err, string(buf[:n]))
	}
	conn.Close()
	close(requests)
	if err := <-done; err != nil {
		t.Fatal(err)
	}
	if port.String() != "LIBRARY 42 /usr/bin/gnome-2048\n" {
		t.Fatal(port.String())
	}

	// Listener closing before worker dials unblocks cleanly with nil error.
	ln2, err := net.Listen("unix", filepath.Join(dir, "uc2.sock"))
	if err != nil {
		t.Fatal(err)
	}
	ln2.Close()
	req2 := make(chan string)
	close(req2)
	if err := bridgeSocket(ln2, req2, &bytes.Buffer{}); err != nil {
		t.Fatal(err)
	}

	// Peer reset after an unread request (ECONNRESET on SIGKILL) must return nil.
	ln3, err := net.Listen("unix", filepath.Join(dir, "uc3.sock"))
	if err != nil {
		t.Fatal(err)
	}
	req3 := make(chan string, 1)
	var port3 bytes.Buffer
	done3 := make(chan error, 1)
	go func() { done3 <- bridgeSocket(ln3, req3, &port3) }()
	conn3, err := net.Dial("unix", filepath.Join(dir, "uc3.sock"))
	if err != nil {
		t.Fatal(err)
	}
	raw, err := conn3.(*net.UnixConn).SyscallConn()
	if err != nil {
		t.Fatal(err)
	}
	_ = raw.Control(func(fd uintptr) {
		_ = syscall.SetsockoptLinger(int(fd), syscall.SOL_SOCKET, syscall.SO_LINGER, &syscall.Linger{Onoff: 1, Linger: 0})
	})
	req3 <- "UW GET 0 0"
	conn3.Close()
	close(req3)
	if err := <-done3; err != nil {
		t.Fatal(err)
	}
}
