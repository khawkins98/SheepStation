package main

import (
	"bufio"
	"context"
	"encoding/base64"
	"encoding/json"
	"errors"
	"net"
	"os"
	"path/filepath"
	"reflect"
	"slices"
	"strings"
	"sync"
	"testing"
)

type recordedCall struct {
	name string
	args []string
}

type fakeRunner struct {
	mu    sync.Mutex
	calls []recordedCall
	fn    func(name string, args []string) ([]byte, []byte, error)
}

func (f *fakeRunner) Run(_ context.Context, name string, args ...string) ([]byte, []byte, error) {
	f.mu.Lock()
	f.calls = append(f.calls, recordedCall{name: name, args: slices.Clone(args)})
	fn := f.fn
	f.mu.Unlock()
	if fn != nil {
		return fn(name, args)
	}
	return nil, nil, nil
}

func TestValidFlatpakID(t *testing.T) {
	good := []string{
		"org.gnome.Calculator",
		"org.mozilla.firefox",
		"io.github.celluloid_player.Celluloid",
		"org.7zip.SevenZip",
	}
	for _, id := range good {
		if !ValidFlatpakID(id) {
			t.Fatalf("expected ValidFlatpakID(%q) = true", id)
		}
	}
	bad := []string{
		"",
		"-rf",
		"--system",
		"org.gnome",
		"org/gnome/Calculator",
		"org..gnome.Calc",
		"123.bad.App",
		"org.gnome.Calc;rm",
		"org.gnome.Calc\n",
	}
	for _, id := range bad {
		if ValidFlatpakID(id) {
			t.Fatalf("expected ValidFlatpakID(%q) = false", id)
		}
	}
}

func TestDeriveAppID(t *testing.T) {
	if got := DeriveAppID("org.gnome.Calculator"); got != "org.gnome.calculator" {
		t.Fatalf("DeriveAppID = %q", got)
	}
	longID := "org.example." + strings.Repeat("verylongsegment.", 6) + "App"
	derived := DeriveAppID(longID)
	if len(derived) != 64 || !validAppIDRe.MatchString(derived) {
		t.Fatalf("long DeriveAppID invalid: len=%d val=%q", len(derived), derived)
	}
}

func TestInstallEnforcesMandatoryOverridesAndUpdatesManifest(t *testing.T) {
	tmp := t.TempDir()
	manifestPath := filepath.Join(tmp, "manifest.json")
	existing := Manifest{
		Apps: map[string]ManifestApp{
			"firefox": {Executable: "/usr/bin/firefox-esr", Package: "firefox-esr"},
		},
	}
	if err := writeManifestAtomic(manifestPath, existing); err != nil {
		t.Fatal(err)
	}

	iconRoot := filepath.Join(tmp, "icons")
	iconDir := filepath.Join(iconRoot, "32x32", "apps")
	if err := os.MkdirAll(iconDir, 0o755); err != nil {
		t.Fatal(err)
	}
	iconBytes := []byte("\x89PNG\r\n\x1a\nfakeicon")
	if err := os.WriteFile(filepath.Join(iconDir, "org.gnome.Calculator.png"), iconBytes, 0o644); err != nil {
		t.Fatal(err)
	}

	runner := &fakeRunner{}
	daemon := NewPkgDaemon(Config{
		ManifestPath: manifestPath,
		IconRoots:    []string{iconRoot},
		Runner:       runner,
	})

	resp := daemon.Handle(context.Background(), Request{
		ID:        "req-1",
		Op:        "install",
		FlatpakID: "org.gnome.Calculator",
	})
	if !resp.OK {
		t.Fatalf("install failed: %s", resp.Error)
	}
	if resp.AppID != "org.gnome.calculator" {
		t.Fatalf("unexpected AppID %q", resp.AppID)
	}
	if resp.IconPNGBase64 != base64.StdEncoding.EncodeToString(iconBytes) {
		t.Fatalf("unexpected IconPNGBase64 %q", resp.IconPNGBase64)
	}

	if len(runner.calls) < 3 {
		t.Fatalf("expected >= 3 commands (install, override, fstrim), got %d", len(runner.calls))
	}
	wantOverride := append([]string{"override", "--system"}, MandatoryOverrideArgs...)
	wantOverride = append(wantOverride, "--", "org.gnome.Calculator")
	if !reflect.DeepEqual(runner.calls[1].args, wantOverride) {
		t.Fatalf("override args mismatch:\ngot:  %v\nwant: %v", runner.calls[1].args, wantOverride)
	}

	gotManifest, err := loadManifestOrEmpty(manifestPath)
	if err != nil {
		t.Fatal(err)
	}
	if gotManifest.Apps["firefox"].Executable != "/usr/bin/firefox-esr" {
		t.Fatalf("existing firefox entry clobbered: %+v", gotManifest.Apps)
	}
	if gotManifest.Apps["org.gnome.calculator"].FlatpakID != "org.gnome.Calculator" {
		t.Fatalf("new flatpak entry missing: %+v", gotManifest.Apps)
	}

	// Uninstall cleans up manifest while preserving native firefox entry.
	unResp := daemon.Handle(context.Background(), Request{
		ID:        "req-2",
		Op:        "uninstall",
		FlatpakID: "org.gnome.Calculator",
	})
	if !unResp.OK {
		t.Fatalf("uninstall failed: %s", unResp.Error)
	}
	afterManifest, err := loadManifestOrEmpty(manifestPath)
	if err != nil {
		t.Fatal(err)
	}
	if _, exists := afterManifest.Apps["org.gnome.calculator"]; exists {
		t.Fatalf("flatpak entry still present after uninstall")
	}
	if afterManifest.Apps["firefox"].Executable != "/usr/bin/firefox-esr" {
		t.Fatalf("firefox lost on uninstall")
	}
}

func TestInstallFailsClosedWhenOverrideFails(t *testing.T) {
	tmp := t.TempDir()
	manifestPath := filepath.Join(tmp, "manifest.json")
	runner := &fakeRunner{
		fn: func(name string, args []string) ([]byte, []byte, error) {
			if name == "flatpak" && len(args) > 0 && args[0] == "override" {
				return nil, []byte("override boom"), errors.New("exit 1")
			}
			return nil, nil, nil
		},
	}
	daemon := NewPkgDaemon(Config{
		ManifestPath: manifestPath,
		Runner:       runner,
	})

	resp := daemon.Handle(context.Background(), Request{
		ID:        "req-fail",
		Op:        "install",
		FlatpakID: "org.gnome.Calculator",
	})
	if resp.OK {
		t.Fatalf("expected fail-closed install error when override fails")
	}
	// Verify rollback uninstall ran and manifest was NOT written.
	foundRollback := false
	for _, c := range runner.calls {
		if c.name == "flatpak" && len(c.args) > 0 && c.args[0] == "uninstall" {
			foundRollback = true
		}
	}
	if !foundRollback {
		t.Fatalf("expected rollback flatpak uninstall call, got %+v", runner.calls)
	}
	if _, err := os.Stat(manifestPath); !errors.Is(err, os.ErrNotExist) {
		t.Fatalf("expected no manifest write on failed install, got err=%v", err)
	}
}

func TestServeStreamOverNetPipe(t *testing.T) {
	tmp := t.TempDir()
	osRel := filepath.Join(tmp, "os-release")
	_ = os.WriteFile(osRel, []byte("ID=debian\nVERSION_ID=\"13\"\n"), 0o644)
	swaps := filepath.Join(tmp, "swaps")
	_ = os.WriteFile(swaps, []byte("Filename\tType\n/dev/zram0\tpartition\n"), 0o644)
	audioDir, err := os.MkdirTemp("", "ucpkg")
	if err != nil {
		t.Fatal(err)
	}
	defer os.RemoveAll(audioDir)
	ln, err := net.Listen("unix", filepath.Join(audioDir, "pulse-native"))
	if err != nil {
		t.Fatal(err)
	}
	defer ln.Close()

	runner := &fakeRunner{
		fn: func(name string, args []string) ([]byte, []byte, error) {
			if name == "flatpak" && len(args) > 0 && args[0] == "remotes" {
				return []byte("flathub\n"), nil, nil
			}
			if name == "flatpak" && len(args) > 0 && args[0] == "list" {
				return []byte("org.gnome.Calculator\tCalculator\t48.1\tflathub\n"), nil, nil
			}
			return nil, nil, nil
		},
	}
	daemon := NewPkgDaemon(Config{
		ManifestPath: filepath.Join(tmp, "manifest.json"),
		AudioDir:     audioDir,
		OSRelease:    osRel,
		SwapsPath:    swaps,
		Runner:       runner,
	})

	server, client := net.Pipe()
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	done := make(chan error, 1)
	go func() {
		done <- daemon.ServeStream(ctx, server)
	}()

	reqBytes, _ := json.Marshal(Request{ID: "h1", Op: "hello"})
	if _, err := client.Write(append(reqBytes, '\n')); err != nil {
		t.Fatal(err)
	}
	line, err := bufio.NewReader(client).ReadBytes('\n')
	if err != nil {
		t.Fatal(err)
	}
	var resp Response
	if err := json.Unmarshal(line, &resp); err != nil {
		t.Fatal(err)
	}
	if !resp.OK || resp.Distro != "debian 13" || !resp.ZramActive || !resp.AudioReady || resp.InstalledCnt != 1 {
		t.Fatalf("unexpected hello response: %+v", resp)
	}

	_ = client.Close()
	<-done
}

func TestInstallFallsBackToScalableSVGIcon(t *testing.T) {
	tmp := t.TempDir()
	manifestPath := filepath.Join(tmp, "manifest.json")
	iconRoot := filepath.Join(tmp, "icons")
	svgDir := filepath.Join(iconRoot, "scalable", "apps")
	if err := os.MkdirAll(svgDir, 0o755); err != nil {
		t.Fatal(err)
	}
	svgBytes := []byte(`<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 128 128"/>`)
	if err := os.WriteFile(filepath.Join(svgDir, "org.gnome.Calculator.svg"), svgBytes, 0o644); err != nil {
		t.Fatal(err)
	}

	daemon := NewPkgDaemon(Config{
		ManifestPath: manifestPath,
		IconRoots:    []string{iconRoot},
		Runner:       &fakeRunner{},
	})
	resp := daemon.Handle(context.Background(), Request{
		ID:        "req-svg",
		Op:        "install",
		FlatpakID: "org.gnome.Calculator",
	})
	if !resp.OK {
		t.Fatalf("install failed: %s", resp.Error)
	}
	if resp.IconPNGBase64 != "" {
		t.Fatalf("expected empty PNG icon, got %q", resp.IconPNGBase64)
	}
	if resp.IconSVGBase64 != base64.StdEncoding.EncodeToString(svgBytes) {
		t.Fatalf("unexpected IconSVGBase64 %q", resp.IconSVGBase64)
	}
}

func TestHardenAllAppliesMandatoryInboxAndSandboxOverrides(t *testing.T) {
	if !slices.Contains(MandatoryOverrideArgs, "--nofilesystem=host") ||
		!slices.Contains(MandatoryOverrideArgs, "--nofilesystem=home") {
		t.Fatalf("MandatoryOverrideArgs missing host/home strip: %v", MandatoryOverrideArgs)
	}
	inboxArg := "--filesystem=xdg-data/unclassic-inbox:ro"
	if !slices.Contains(MandatoryOverrideArgs, inboxArg) {
		t.Fatalf("MandatoryOverrideArgs missing %s: %v", inboxArg, MandatoryOverrideArgs)
	}
	if slices.Index(MandatoryOverrideArgs, "--nofilesystem=home") > slices.Index(MandatoryOverrideArgs, inboxArg) {
		t.Fatalf("expected --nofilesystem=home before %s: %v", inboxArg, MandatoryOverrideArgs)
	}

	runner := &fakeRunner{
		fn: func(name string, args []string) ([]byte, []byte, error) {
			if name == "flatpak" && len(args) > 0 && args[0] == "list" {
				return []byte("org.gnome.Calculator\tCalculator\t48.1\tflathub\norg.gnome.TextEditor\tText Editor\t47.0\tflathub\n"), nil, nil
			}
			return nil, nil, nil
		},
	}
	daemon := NewPkgDaemon(Config{
		ManifestPath: filepath.Join(t.TempDir(), "manifest.json"),
		Runner:       runner,
	})
	hardened, err := daemon.HardenAll(context.Background())
	if err != nil {
		t.Fatalf("HardenAll failed: %v", err)
	}
	wantApps := []string{"org.gnome.Calculator", "org.gnome.TextEditor"}
	if !reflect.DeepEqual(hardened, wantApps) {
		t.Fatalf("hardened = %v, want %v", hardened, wantApps)
	}
	if len(runner.calls) != 3 {
		t.Fatalf("expected 1 list + 2 override calls, got %d: %+v", len(runner.calls), runner.calls)
	}
	for i, appID := range wantApps {
		wantOverride := append([]string{"override", "--system"}, MandatoryOverrideArgs...)
		wantOverride = append(wantOverride, "--", appID)
		if !reflect.DeepEqual(runner.calls[i+1].args, wantOverride) {
			t.Fatalf("override call %d mismatch:\ngot:  %v\nwant: %v", i, runner.calls[i+1].args, wantOverride)
		}
	}
}
