package main

import (
	"fmt"
	"os"
	"path/filepath"
	"slices"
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
	for _, letter := range "WCMAGR" {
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
	for _, slot := range []string{"M", "A", "G", "R"} {
		parent := launchParent(slot)
		if parent != "/home/editor"+slot {
			t.Fatal(parent)
		}
		// Linux sockaddr_un.sun_path includes the trailing NUL. Budget
		// ten digits for MkdirTemp and both numeric sway socket fields.
		root := filepath.Join(parent, "launch-4294967295")
		for _, socket := range []string{"run/wayland-1", "run/sway-ipc.4294967295.4294967295.sock", "tmp/dbus-0123456789"} {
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
