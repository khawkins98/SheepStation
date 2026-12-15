package main

import (
	"bufio"
	"bytes"
	"context"
	"crypto/sha256"
	"encoding/base64"
	"encoding/hex"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"io"
	"log"
	"net"
	"os"
	"os/exec"
	"os/signal"
	"path/filepath"
	"regexp"
	"sort"
	"strings"
	"sync"
	"syscall"
	"time"
)

const (
	defaultManifestPath = "/etc/unclassic/manifest.json"
	defaultAudioDir     = "/run/unclassic-audio"
	defaultListenPath   = "/dev/virtio-ports/uc.pkg"
	defaultRemote       = "flathub"
	maxIconBytes        = 512 * 1024
	maxRequestBytes     = 64 * 1024
	maxSearchResults    = 50
)

// MandatoryOverrideArgs enforces the RFC §3.4 system Flatpak sandbox strip
// list plus the Wayland, PulseAudio, FreeType, and GTK read-only theme access
// required for Unclassic sessions.
var MandatoryOverrideArgs = []string{
	"--nofilesystem=host",
	"--nofilesystem=home",
	"--nofilesystem=host-os",
	"--nofilesystem=host-etc",
	"--nodevice=all",
	"--disallow=devel",
	"--nosocket=session-bus",
	"--nosocket=system-bus",
	"--nosocket=x11",
	"--nosocket=fallback-x11",
	"--no-talk-name=org.freedesktop.Flatpak",
	"--socket=wayland",
	"--socket=pulseaudio",
	"--env=FREETYPE_PROPERTIES=truetype:interpreter-version=35",
	"--filesystem=xdg-config/gtk-3.0:ro",
	"--filesystem=xdg-config/gtk-4.0:ro",
}

var (
	validFlatpakIDRe = regexp.MustCompile(`^[A-Za-z_][A-Za-z0-9_-]*(\.[A-Za-z0-9_][A-Za-z0-9_-]*){2,}$`)
	validAppIDRe     = regexp.MustCompile(`^[a-z0-9][a-z0-9._-]{0,63}$`)
	validRemoteRe    = regexp.MustCompile(`^[A-Za-z0-9][A-Za-z0-9._-]{0,63}$`)
	validSearchRe    = regexp.MustCompile(`^[A-Za-z0-9][A-Za-z0-9 ._+:-]{0,127}$`)
)

// ValidFlatpakID validates reverse-DNS Flatpak application IDs and rejects
// flags, path separators, and control characters.
func ValidFlatpakID(id string) bool {
	if len(id) == 0 || len(id) > 255 {
		return false
	}
	if strings.Contains(id, "..") {
		return false
	}
	return validFlatpakIDRe.MatchString(id)
}

// SanitizeSearchQuery validates user-supplied search strings before passing
// them to `flatpak search`.
func SanitizeSearchQuery(q string) (string, error) {
	trimmed := strings.TrimSpace(q)
	if trimmed == "" {
		return "", errors.New("search query must not be empty")
	}
	if len(trimmed) > 128 {
		return "", errors.New("search query too long")
	}
	if strings.HasPrefix(trimmed, "-") {
		return "", errors.New("search query must not begin with '-'")
	}
	if !validSearchRe.MatchString(trimmed) {
		return "", errors.New("search query contains unsupported characters")
	}
	return trimmed, nil
}

// DeriveAppID converts a Flatpak ID to a valid uc-mux manifest key matching
// ^[a-z0-9][a-z0-9._-]{0,63}$.
func DeriveAppID(flatpakID string) string {
	lower := strings.ToLower(flatpakID)
	var b strings.Builder
	for _, r := range lower {
		if (r >= 'a' && r <= 'z') || (r >= '0' && r <= '9') || r == '.' || r == '_' || r == '-' {
			b.WriteRune(r)
		} else {
			b.WriteByte('-')
		}
	}
	s := strings.TrimLeft(b.String(), "._-")
	if s == "" {
		s = "app"
	}
	if len(s) <= 64 {
		return s
	}
	sum := sha256.Sum256([]byte(flatpakID))
	suffix := "-" + hex.EncodeToString(sum[:4])
	return s[:64-len(suffix)] + suffix
}

// ManifestApp mirrors uc-mux's manifest entry schema.
type ManifestApp struct {
	Executable string   `json:"executable,omitempty"`
	Args       []string `json:"args,omitempty"`
	Package    string   `json:"package,omitempty"`
	FlatpakID  string   `json:"flatpak_id,omitempty"`
}

// Manifest mirrors /etc/unclassic/manifest.json.
type Manifest struct {
	Apps map[string]ManifestApp `json:"apps"`
}

// Runner abstracts external command execution for testing.
type Runner interface {
	Run(ctx context.Context, name string, args ...string) (stdout []byte, stderr []byte, err error)
}

type execRunner struct{}

func (execRunner) Run(ctx context.Context, name string, args ...string) ([]byte, []byte, error) {
	cmd := exec.CommandContext(ctx, name, args...)
	var outBuf, errBuf bytes.Buffer
	cmd.Stdout = &outBuf
	cmd.Stderr = &errBuf
	err := cmd.Run()
	return outBuf.Bytes(), errBuf.Bytes(), err
}

// InstalledApp describes an installed system Flatpak application.
type InstalledApp struct {
	FlatpakID     string `json:"flatpak_id"`
	Name          string `json:"name"`
	Version       string `json:"version,omitempty"`
	Origin        string `json:"origin,omitempty"`
	AppID         string `json:"app_id,omitempty"`
	InManifest    bool   `json:"in_manifest"`
	IconPNGBase64 string `json:"icon_png_base64,omitempty"`
	IconSVGBase64 string `json:"icon_svg_base64,omitempty"`
}

// SearchResult describes one match from `flatpak search`.
type SearchResult struct {
	FlatpakID   string `json:"flatpak_id"`
	Name        string `json:"name"`
	Description string `json:"description,omitempty"`
	Version     string `json:"version,omitempty"`
	Remotes     string `json:"remotes,omitempty"`
}

// Request is one newline-delimited JSON RPC command from the host.
type Request struct {
	ID        string `json:"id,omitempty"`
	Op        string `json:"op"`
	FlatpakID string `json:"flatpak_id,omitempty"`
	AppID     string `json:"app_id,omitempty"`
	Query     string `json:"query,omitempty"`
	Remote    string `json:"remote,omitempty"`
}

// Response is one newline-delimited JSON RPC reply to the host.
type Response struct {
	ID            string         `json:"id,omitempty"`
	Op            string         `json:"op"`
	OK            bool           `json:"ok"`
	Error         string         `json:"error,omitempty"`
	Version       int            `json:"version,omitempty"`
	Distro        string         `json:"distro,omitempty"`
	ZramActive    bool           `json:"zram_active,omitempty"`
	AudioReady    bool           `json:"audio_ready,omitempty"`
	Remotes       []string       `json:"flatpak_remotes,omitempty"`
	InstalledCnt  int            `json:"installed_count,omitempty"`
	Apps          []InstalledApp `json:"apps,omitempty"`
	Results       []SearchResult `json:"results,omitempty"`
	FlatpakID     string         `json:"flatpak_id,omitempty"`
	AppID         string         `json:"app_id,omitempty"`
	IconPNGBase64 string         `json:"icon_png_base64,omitempty"`
	IconSVGBase64 string         `json:"icon_svg_base64,omitempty"`
	Hardened      []string       `json:"hardened,omitempty"`
	Output        string         `json:"output,omitempty"`
}

// Config configures a PkgDaemon instance.
type Config struct {
	ManifestPath string
	AudioDir     string
	IconRoots    []string
	TrimPaths    []string
	OSRelease    string
	SwapsPath    string
	Runner       Runner
}

// PkgDaemon executes Flatpak lifecycle and hardening operations serially.
type PkgDaemon struct {
	cfg Config
	mu  sync.Mutex
}

func NewPkgDaemon(cfg Config) *PkgDaemon {
	if cfg.ManifestPath == "" {
		cfg.ManifestPath = defaultManifestPath
	}
	if cfg.AudioDir == "" {
		cfg.AudioDir = defaultAudioDir
	}
	if len(cfg.IconRoots) == 0 {
		cfg.IconRoots = []string{
			"/var/lib/flatpak/exports/share/icons/hicolor",
		}
	}
	if len(cfg.TrimPaths) == 0 {
		cfg.TrimPaths = []string{"/"}
	}
	if cfg.OSRelease == "" {
		cfg.OSRelease = "/etc/os-release"
	}
	if cfg.SwapsPath == "" {
		cfg.SwapsPath = "/proc/swaps"
	}
	if cfg.Runner == nil {
		cfg.Runner = execRunner{}
	}
	return &PkgDaemon{cfg: cfg}
}

// ServeStream processes newline-delimited JSON RPC requests on rw until EOF or error.
func (d *PkgDaemon) ServeStream(ctx context.Context, rw io.ReadWriter) error {
	scanner := bufio.NewScanner(rw)
	scanner.Buffer(make([]byte, 4096), maxRequestBytes)
	enc := json.NewEncoder(rw)
	enc.SetEscapeHTML(false)

	for scanner.Scan() {
		if ctx.Err() != nil {
			return ctx.Err()
		}
		line := bytes.TrimSpace(scanner.Bytes())
		if len(line) == 0 {
			continue
		}
		var req Request
		if err := json.Unmarshal(line, &req); err != nil {
			_ = enc.Encode(Response{
				Op:    "error",
				OK:    false,
				Error: fmt.Sprintf("invalid json: %v", err),
			})
			continue
		}
		resp := d.Handle(ctx, req)
		if err := enc.Encode(resp); err != nil {
			return err
		}
	}
	return scanner.Err()
}

// Handle executes one RPC request under the daemon lock.
func (d *PkgDaemon) Handle(ctx context.Context, req Request) Response {
	d.mu.Lock()
	defer d.mu.Unlock()

	switch req.Op {
	case "hello":
		return d.opHello(ctx, req)
	case "list-installed":
		return d.opListInstalled(ctx, req)
	case "search":
		return d.opSearch(ctx, req)
	case "install":
		return d.opInstall(ctx, req)
	case "uninstall":
		return d.opUninstall(ctx, req)
	case "harden-all":
		return d.opHardenAll(ctx, req)
	case "fstrim":
		return d.opFstrim(ctx, req)
	default:
		return Response{
			ID:    req.ID,
			Op:    req.Op,
			OK:    false,
			Error: fmt.Sprintf("unknown op %q", req.Op),
		}
	}
}

func (d *PkgDaemon) opHello(ctx context.Context, req Request) Response {
	distro := readDistro(d.cfg.OSRelease)
	zram := hasZramSwap(d.cfg.SwapsPath)
	audio := hasAudioSocket(d.cfg.AudioDir)
	remotes := d.listRemotes(ctx)
	apps, _ := d.listInstalledFlatpaks(ctx)
	return Response{
		ID:           req.ID,
		Op:           req.Op,
		OK:           true,
		Version:      1,
		Distro:       distro,
		ZramActive:   zram,
		AudioReady:   audio,
		Remotes:      remotes,
		InstalledCnt: len(apps),
	}
}

func (d *PkgDaemon) opListInstalled(ctx context.Context, req Request) Response {
	apps, err := d.listInstalledFlatpaks(ctx)
	if err != nil {
		return failResp(req, err)
	}
	manifest, _ := loadManifestOrEmpty(d.cfg.ManifestPath)
	byFlatpak := make(map[string]string, len(manifest.Apps))
	for appID, entry := range manifest.Apps {
		if entry.FlatpakID != "" {
			byFlatpak[entry.FlatpakID] = appID
		}
	}
	for i := range apps {
		if appID, ok := byFlatpak[apps[i].FlatpakID]; ok {
			apps[i].AppID = appID
			apps[i].InManifest = true
		}
		pngB64, svgB64 := findExportedIcon(d.cfg.IconRoots, apps[i].FlatpakID)
		apps[i].IconPNGBase64 = pngB64
		apps[i].IconSVGBase64 = svgB64
	}
	return Response{
		ID:   req.ID,
		Op:   req.Op,
		OK:   true,
		Apps: apps,
	}
}

func (d *PkgDaemon) opSearch(ctx context.Context, req Request) Response {
	q, err := SanitizeSearchQuery(req.Query)
	if err != nil {
		return failResp(req, err)
	}
	out, stderr, err := d.cfg.Runner.Run(
		ctx,
		"flatpak",
		"search",
		"--columns=application,name,description,version,remotes",
		"--",
		q,
	)
	if err != nil {
		return failResp(req, fmt.Errorf("flatpak search failed: %v: %s", err, strings.TrimSpace(string(stderr))))
	}
	var results []SearchResult
	for _, line := range strings.Split(strings.TrimSpace(string(out)), "\n") {
		if line == "" {
			continue
		}
		fields := strings.Split(line, "\t")
		if len(fields) < 2 {
			continue
		}
		id := strings.TrimSpace(fields[0])
		if !ValidFlatpakID(id) {
			continue
		}
		res := SearchResult{
			FlatpakID: id,
			Name:      strings.TrimSpace(fields[1]),
		}
		if len(fields) > 2 {
			res.Description = strings.TrimSpace(fields[2])
		}
		if len(fields) > 3 {
			res.Version = strings.TrimSpace(fields[3])
		}
		if len(fields) > 4 {
			res.Remotes = strings.TrimSpace(fields[4])
		}
		results = append(results, res)
		if len(results) >= maxSearchResults {
			break
		}
	}
	return Response{
		ID:      req.ID,
		Op:      req.Op,
		OK:      true,
		Results: results,
	}
}

func (d *PkgDaemon) opInstall(ctx context.Context, req Request) Response {
	if !ValidFlatpakID(req.FlatpakID) {
		return failResp(req, fmt.Errorf("invalid flatpak_id %q", req.FlatpakID))
	}
	remote := req.Remote
	if remote == "" {
		remote = defaultRemote
	}
	if !validRemoteRe.MatchString(remote) {
		return failResp(req, fmt.Errorf("invalid remote %q", remote))
	}
	appID := req.AppID
	if appID == "" {
		appID = DeriveAppID(req.FlatpakID)
	}
	if !validAppIDRe.MatchString(appID) {
		return failResp(req, fmt.Errorf("invalid app_id %q", appID))
	}

	// Refuse overwriting a non-Flatpak entry or a different Flatpak under the same key.
	manifest, err := loadManifestOrEmpty(d.cfg.ManifestPath)
	if err != nil {
		return failResp(req, err)
	}
	if existing, exists := manifest.Apps[appID]; exists && existing.FlatpakID != req.FlatpakID {
		return failResp(req, fmt.Errorf("app_id %q already bound to %+v", appID, existing))
	}

	_, stderr, err := d.cfg.Runner.Run(
		ctx,
		"flatpak",
		"install",
		"--system",
		"-y",
		"--noninteractive",
		remote,
		"--",
		req.FlatpakID,
	)
	if err != nil {
		return failResp(req, fmt.Errorf("flatpak install failed: %v: %s", err, strings.TrimSpace(string(stderr))))
	}

	if err := d.applyOverrides(ctx, req.FlatpakID); err != nil {
		// Fail-closed: never leave an unhardened Flatpak installed on disk.
		_, _, _ = d.cfg.Runner.Run(
			ctx,
			"flatpak",
			"uninstall",
			"--system",
			"-y",
			"--noninteractive",
			"--",
			req.FlatpakID,
		)
		return failResp(req, fmt.Errorf("sandbox hardening failed (rolled back install): %w", err))
	}

	manifest.Apps[appID] = ManifestApp{FlatpakID: req.FlatpakID}
	if err := writeManifestAtomic(d.cfg.ManifestPath, manifest); err != nil {
		return failResp(req, fmt.Errorf("update manifest: %w", err))
	}

	_, _, _ = d.runFstrim(ctx)
	iconPNG, iconSVG := findExportedIcon(d.cfg.IconRoots, req.FlatpakID)

	return Response{
		ID:            req.ID,
		Op:            req.Op,
		OK:            true,
		FlatpakID:     req.FlatpakID,
		AppID:         appID,
		IconPNGBase64: iconPNG,
		IconSVGBase64: iconSVG,
	}
}

func (d *PkgDaemon) opUninstall(ctx context.Context, req Request) Response {
	if !ValidFlatpakID(req.FlatpakID) {
		return failResp(req, fmt.Errorf("invalid flatpak_id %q", req.FlatpakID))
	}
	_, stderr, err := d.cfg.Runner.Run(
		ctx,
		"flatpak",
		"uninstall",
		"--system",
		"-y",
		"--noninteractive",
		"--",
		req.FlatpakID,
	)
	if err != nil {
		return failResp(req, fmt.Errorf("flatpak uninstall failed: %v: %s", err, strings.TrimSpace(string(stderr))))
	}
	_, _, _ = d.cfg.Runner.Run(ctx, "flatpak", "uninstall", "--system", "--unused", "-y", "--noninteractive")

	manifest, err := loadManifestOrEmpty(d.cfg.ManifestPath)
	if err != nil {
		return failResp(req, err)
	}
	for k, v := range manifest.Apps {
		if v.FlatpakID == req.FlatpakID {
			delete(manifest.Apps, k)
		}
	}
	if err := writeManifestAtomic(d.cfg.ManifestPath, manifest); err != nil {
		return failResp(req, fmt.Errorf("update manifest: %w", err))
	}

	_, _, _ = d.runFstrim(ctx)
	return Response{
		ID:        req.ID,
		Op:        req.Op,
		OK:        true,
		FlatpakID: req.FlatpakID,
	}
}

func (d *PkgDaemon) opHardenAll(ctx context.Context, req Request) Response {
	hardened, err := d.HardenAll(ctx)
	if err != nil {
		return failResp(req, err)
	}
	return Response{
		ID:       req.ID,
		Op:       req.Op,
		OK:       true,
		Hardened: hardened,
	}
}

// HardenAll applies MandatoryOverrideArgs to every installed system Flatpak.
func (d *PkgDaemon) HardenAll(ctx context.Context) ([]string, error) {
	apps, err := d.listInstalledFlatpaks(ctx)
	if err != nil {
		return nil, err
	}
	hardened := make([]string, 0, len(apps))
	for _, app := range apps {
		if err := d.applyOverrides(ctx, app.FlatpakID); err != nil {
			return nil, fmt.Errorf("harden %s: %w", app.FlatpakID, err)
		}
		hardened = append(hardened, app.FlatpakID)
	}
	return hardened, nil
}

func (d *PkgDaemon) opFstrim(ctx context.Context, req Request) Response {
	out, stderr, err := d.runFstrim(ctx)
	if err != nil {
		return failResp(req, fmt.Errorf("fstrim failed: %v: %s", err, strings.TrimSpace(string(stderr))))
	}
	return Response{
		ID:     req.ID,
		Op:     req.Op,
		OK:     true,
		Output: strings.TrimSpace(string(out)),
	}
}

func (d *PkgDaemon) applyOverrides(ctx context.Context, flatpakID string) error {
	args := make([]string, 0, 2+len(MandatoryOverrideArgs)+2)
	args = append(args, "override", "--system")
	args = append(args, MandatoryOverrideArgs...)
	args = append(args, "--", flatpakID)
	_, stderr, err := d.cfg.Runner.Run(ctx, "flatpak", args...)
	if err != nil {
		return fmt.Errorf("%v: %s", err, strings.TrimSpace(string(stderr)))
	}
	return nil
}

func (d *PkgDaemon) runFstrim(ctx context.Context) ([]byte, []byte, error) {
	args := append([]string{"-v"}, d.cfg.TrimPaths...)
	return d.cfg.Runner.Run(ctx, "fstrim", args...)
}

func (d *PkgDaemon) listRemotes(ctx context.Context) []string {
	out, _, err := d.cfg.Runner.Run(ctx, "flatpak", "remotes", "--system", "--columns=name")
	if err != nil {
		return nil
	}
	var remotes []string
	for _, line := range strings.Split(strings.TrimSpace(string(out)), "\n") {
		name := strings.TrimSpace(line)
		if name != "" {
			remotes = append(remotes, name)
		}
	}
	sort.Strings(remotes)
	return remotes
}

func (d *PkgDaemon) listInstalledFlatpaks(ctx context.Context) ([]InstalledApp, error) {
	out, stderr, err := d.cfg.Runner.Run(
		ctx,
		"flatpak",
		"list",
		"--system",
		"--app",
		"--columns=application,name,version,origin",
	)
	if err != nil {
		return nil, fmt.Errorf("flatpak list failed: %v: %s", err, strings.TrimSpace(string(stderr)))
	}
	var apps []InstalledApp
	for _, line := range strings.Split(strings.TrimSpace(string(out)), "\n") {
		if line == "" {
			continue
		}
		fields := strings.Split(line, "\t")
		id := strings.TrimSpace(fields[0])
		if !ValidFlatpakID(id) {
			continue
		}
		app := InstalledApp{FlatpakID: id}
		if len(fields) > 1 {
			app.Name = strings.TrimSpace(fields[1])
		}
		if len(fields) > 2 {
			app.Version = strings.TrimSpace(fields[2])
		}
		if len(fields) > 3 {
			app.Origin = strings.TrimSpace(fields[3])
		}
		apps = append(apps, app)
	}
	return apps, nil
}

func failResp(req Request, err error) Response {
	return Response{
		ID:    req.ID,
		Op:    req.Op,
		OK:    false,
		Error: err.Error(),
	}
}

func loadManifestOrEmpty(path string) (Manifest, error) {
	data, err := os.ReadFile(path)
	if err != nil {
		if errors.Is(err, os.ErrNotExist) {
			return Manifest{Apps: make(map[string]ManifestApp)}, nil
		}
		return Manifest{}, err
	}
	var m Manifest
	if err := json.Unmarshal(data, &m); err != nil {
		return Manifest{}, fmt.Errorf("parse %s: %w", path, err)
	}
	if m.Apps == nil {
		m.Apps = make(map[string]ManifestApp)
	}
	return m, nil
}

func writeManifestAtomic(path string, m Manifest) error {
	if err := os.MkdirAll(filepath.Dir(path), 0o755); err != nil {
		return err
	}
	if m.Apps == nil {
		m.Apps = make(map[string]ManifestApp)
	}
	data, err := json.MarshalIndent(m, "", "  ")
	if err != nil {
		return err
	}
	data = append(data, '\n')
	tmp, err := os.CreateTemp(filepath.Dir(path), ".manifest-*.json")
	if err != nil {
		return err
	}
	tmpName := tmp.Name()
	cleanup := true
	defer func() {
		if cleanup {
			_ = os.Remove(tmpName)
		}
	}()
	if _, err := tmp.Write(data); err != nil {
		_ = tmp.Close()
		return err
	}
	if err := tmp.Chmod(0o644); err != nil {
		_ = tmp.Close()
		return err
	}
	if err := tmp.Sync(); err != nil {
		_ = tmp.Close()
		return err
	}
	if err := tmp.Close(); err != nil {
		return err
	}
	if err := os.Rename(tmpName, path); err != nil {
		return err
	}
	cleanup = false
	return nil
}

func findExportedIcon(roots []string, flatpakID string) (string, string) {
	if !ValidFlatpakID(flatpakID) {
		return "", ""
	}
	sizes := []string{"32x32", "48x48", "64x64", "128x128", "256x256"}
	for _, root := range roots {
		for _, sz := range sizes {
			p := filepath.Join(root, sz, "apps", flatpakID+".png")
			if b64, ok := readIconIfSmall(p); ok {
				return b64, ""
			}
		}
		matches, _ := filepath.Glob(filepath.Join(root, "*", "apps", flatpakID+".png"))
		sort.Strings(matches)
		for _, p := range matches {
			if b64, ok := readIconIfSmall(p); ok {
				return b64, ""
			}
		}
	}
	for _, root := range roots {
		svgPath := filepath.Join(root, "scalable", "apps", flatpakID+".svg")
		if b64, ok := readIconIfSmall(svgPath); ok {
			return "", b64
		}
	}
	return "", ""
}

func readIconIfSmall(path string) (string, bool) {
	info, err := os.Lstat(path)
	if err != nil || info.Mode()&os.ModeSymlink != 0 || !info.Mode().IsRegular() || info.Size() <= 0 || info.Size() > maxIconBytes {
		return "", false
	}
	data, err := os.ReadFile(path)
	if err != nil || len(data) == 0 || len(data) > maxIconBytes {
		return "", false
	}
	return base64.StdEncoding.EncodeToString(data), true
}

func readDistro(path string) string {
	data, err := os.ReadFile(path)
	if err != nil {
		return ""
	}
	var id, ver string
	for _, line := range strings.Split(string(data), "\n") {
		line = strings.TrimSpace(line)
		if strings.HasPrefix(line, "ID=") {
			id = strings.Trim(strings.TrimPrefix(line, "ID="), `"'`)
		} else if strings.HasPrefix(line, "VERSION_ID=") {
			ver = strings.Trim(strings.TrimPrefix(line, "VERSION_ID="), `"'`)
		}
	}
	return strings.TrimSpace(id + " " + ver)
}

func hasZramSwap(path string) bool {
	data, err := os.ReadFile(path)
	if err != nil {
		return false
	}
	return strings.Contains(string(data), "/dev/zram")
}

func hasAudioSocket(dir string) bool {
	if dir == "" {
		return false
	}
	for _, name := range []string{"pulse-native", "pipewire-0"} {
		info, err := os.Stat(filepath.Join(dir, name))
		if err == nil && (info.Mode()&os.ModeSocket != 0) {
			return true
		}
	}
	return false
}

func serveCharPort(ctx context.Context, d *PkgDaemon, devPath string) error {
	for {
		if ctx.Err() != nil {
			return ctx.Err()
		}
		f, err := os.OpenFile(devPath, os.O_RDWR, 0)
		if err != nil {
			if errors.Is(err, os.ErrNotExist) {
				select {
				case <-ctx.Done():
					return ctx.Err()
				case <-time.After(250 * time.Millisecond):
					continue
				}
			}
			return err
		}
		// Keep devPath open across host chardev disconnects so QEMU never sees
		// guest_connected drop to 0 and discard in-flight host requests.
		for {
			err = d.ServeStream(ctx, f)
			if ctx.Err() != nil {
				_ = f.Close()
				return ctx.Err()
			}
			if err != nil && !errors.Is(err, io.EOF) {
				log.Printf("uc-pkgd stream ended: %v", err)
				break
			}
			select {
			case <-ctx.Done():
				_ = f.Close()
				return ctx.Err()
			case <-time.After(5 * time.Millisecond):
			}
		}
		_ = f.Close()
		select {
		case <-ctx.Done():
			return ctx.Err()
		case <-time.After(50 * time.Millisecond):
		}
	}
}

func serveListener(ctx context.Context, d *PkgDaemon, network, addr string) error {
	if network == "unix" {
		_ = os.Remove(addr)
	}
	ln, err := net.Listen(network, addr)
	if err != nil {
		return err
	}
	defer ln.Close()
	go func() {
		<-ctx.Done()
		_ = ln.Close()
	}()
	for {
		conn, err := ln.Accept()
		if err != nil {
			if ctx.Err() != nil {
				return nil
			}
			return err
		}
		go func(c net.Conn) {
			defer c.Close()
			if err := d.ServeStream(ctx, c); err != nil && !errors.Is(err, io.EOF) {
				log.Printf("uc-pkgd client error: %v", err)
			}
		}(conn)
	}
}

func main() {
	var (
		listenSpec   = flag.String("listen", defaultListenPath, "chardev path, unix:/path, tcp:host:port, or - for stdio")
		manifestPath = flag.String("manifest", defaultManifestPath, "path to unclassic manifest.json")
		audioDir     = flag.String("audio-dir", defaultAudioDir, "shared PipeWire/PulseAudio socket directory")
	)
	flag.Parse()

	ctx, stop := signal.NotifyContext(context.Background(), syscall.SIGINT, syscall.SIGTERM)
	defer stop()

	d := NewPkgDaemon(Config{
		ManifestPath: *manifestPath,
		AudioDir:     *audioDir,
	})
	if hardened, err := d.HardenAll(ctx); err != nil {
		log.Printf("uc-pkgd startup harden-all warning: %v", err)
	} else if len(hardened) > 0 {
		log.Printf("uc-pkgd hardened %d installed flatpaks on startup", len(hardened))
	}

	var err error
	switch {
	case *listenSpec == "-":
		err = d.ServeStream(ctx, struct {
			io.Reader
			io.Writer
		}{os.Stdin, os.Stdout})
	case strings.HasPrefix(*listenSpec, "unix:"):
		err = serveListener(ctx, d, "unix", strings.TrimPrefix(*listenSpec, "unix:"))
	case strings.HasPrefix(*listenSpec, "tcp:"):
		err = serveListener(ctx, d, "tcp", strings.TrimPrefix(*listenSpec, "tcp:"))
	default:
		err = serveCharPort(ctx, d, *listenSpec)
	}
	if err != nil && !errors.Is(err, context.Canceled) {
		log.Fatalf("uc-pkgd exited: %v", err)
	}
}
