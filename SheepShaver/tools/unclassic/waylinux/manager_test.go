package main

import (
	"os"
	"path/filepath"
	"slices"
	"testing"
)

func TestManagedCommands(t *testing.T) {
	for slot, name := range map[string]string{
		"M": "mousepad", "A": "abiword", "G": "gnumeric", "R": "ristretto",
	} {
		dir := t.TempDir()
		cmd, err := worker(slot, dir)
		if err != nil {
			t.Fatal(err)
		}
		want := []string{"/usr/bin/dbus-run-session", "--", "/tmp/library-helper", "--managed", name}
		if !slices.Equal(cmd.Args, want) || cmd.Dir != dir || !cmd.SysProcAttr.Setpgid {
			t.Fatal(slot, cmd)
		}
		for _, prefix := range []string{"HOME=", "XDG_RUNTIME_DIR=", "TMPDIR="} {
			if !slices.Contains(cmd.Environ(), prefix+dir) {
				t.Fatalf("slot %s needs a private %s", slot, prefix)
			}
		}
	}
	for slot, args := range map[string][]string{
		"W": {"/tmp/helper", "--rgb", "--browser"},
		"C": {"/tmp/helper", "--rgb"},
	} {
		cmd, err := worker(slot, t.TempDir())
		if err != nil || !slices.Equal(cmd.Args, args) {
			t.Fatal(slot, cmd, err)
		}
	}
	for _, slot := range []string{"", "m", "D", "N", "S", "T", "M ", "MA", "mousepad", "../M"} {
		if _, err := worker(slot, t.TempDir()); err == nil {
			t.Fatalf("unexpected worker for %q", slot)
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
