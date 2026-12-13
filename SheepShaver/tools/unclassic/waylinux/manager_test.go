package main

import (
	"fmt"
	"os"
	"path/filepath"
	"slices"
	"testing"
)

func TestManagedCommands(t *testing.T) {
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
		if name == "firefox" || name == "galculator" {
			want := []string{"/tmp/helper", "--rgb"}
			if name == "firefox" {
				want = append(want, "--browser")
			}
			if !slices.Equal(cmd.Args, want) {
				t.Fatal(slot, cmd)
			}
			continue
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
