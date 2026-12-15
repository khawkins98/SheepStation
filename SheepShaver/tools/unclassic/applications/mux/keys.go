package main

import (
	"encoding/binary"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"regexp"
	"strconv"
	"strings"
)

// Wire constants matching SheepShaver/src/include/unclassic_abi_v3.h.
const (
	MaxSessions   = 32
	MinWidth      = 64
	MaxWidth      = 2048
	MinHeight     = 64
	MaxHeight     = 2048
	MaxAppIDLen   = 64
	MuxHeaderLen  = 12
	MuxMaxPayload = 1024 * 1024

	FlagData     uint16 = 0x0001
	FlagOpen     uint16 = 0x0002
	FlagReady    uint16 = 0x0004
	FlagClose    uint16 = 0x0008
	FlagError    uint16 = 0x0010
	FlagResetAck    uint16 = 0x0020
	FlagHello       uint16 = 0x0040
	FlagQuarantined uint16 = 0x0080
)

type MuxFrame struct {
	ChannelID uint16
	Epoch     uint32
	Flags     uint16
	Payload   []byte
}

func ReadMuxFrame(r io.Reader) (MuxFrame, error) {
	var hdr [MuxHeaderLen]byte
	if _, err := io.ReadFull(r, hdr[:]); err != nil {
		return MuxFrame{}, err
	}
	ch := binary.BigEndian.Uint16(hdr[0:2])
	epoch := binary.BigEndian.Uint32(hdr[2:6])
	flags := binary.BigEndian.Uint16(hdr[6:8])
	length := binary.BigEndian.Uint32(hdr[8:12])
	if length > MuxMaxPayload {
		return MuxFrame{}, fmt.Errorf("mux payload too large: %d", length)
	}
	var payload []byte
	if length > 0 {
		payload = make([]byte, length)
		if _, err := io.ReadFull(r, payload); err != nil {
			return MuxFrame{}, err
		}
	}
	return MuxFrame{
		ChannelID: ch,
		Epoch:     epoch,
		Flags:     flags,
		Payload:   payload,
	}, nil
}

func WriteMuxFrame(w io.Writer, f MuxFrame) error {
	if len(f.Payload) > MuxMaxPayload {
		return fmt.Errorf("mux payload too large: %d", len(f.Payload))
	}
	pkt := make([]byte, MuxHeaderLen+len(f.Payload))
	binary.BigEndian.PutUint16(pkt[0:2], f.ChannelID)
	binary.BigEndian.PutUint32(pkt[2:6], f.Epoch)
	binary.BigEndian.PutUint16(pkt[6:8], f.Flags)
	binary.BigEndian.PutUint32(pkt[8:12], uint32(len(f.Payload)))
	copy(pkt[MuxHeaderLen:], f.Payload)
	for len(pkt) > 0 {
		n, err := w.Write(pkt)
		if err != nil {
			return err
		}
		if n <= 0 {
			return io.ErrShortWrite
		}
		pkt = pkt[n:]
	}
	return nil
}

type ManifestApp struct {
	Executable string   `json:"executable,omitempty"`
	Args       []string `json:"args,omitempty"`
	Package    string   `json:"package,omitempty"`
	FlatpakID  string   `json:"flatpak_id,omitempty"`
}

type Manifest struct {
	Apps map[string]ManifestApp `json:"apps"`
}

var (
	validAppIDRe     = regexp.MustCompile(`^[a-z0-9][a-z0-9._-]{0,63}$`)
	validExecRe      = regexp.MustCompile(`^/usr/(?:bin|lib/[A-Za-z0-9._-]+(?:/program)?)/[A-Za-z0-9._-]+$`)
	validFlatpakIDRe = regexp.MustCompile(`^[A-Za-z_][A-Za-z0-9_-]*(\.[A-Za-z0-9_][A-Za-z0-9_-]*){2,}$`)
)

func ValidFlatpakID(id string) bool {
	if len(id) == 0 || len(id) > 255 || strings.Contains(id, "..") {
		return false
	}
	return validFlatpakIDRe.MatchString(id)
}

func LoadManifest(path string) (Manifest, error) {
	data, err := os.ReadFile(path)
	if err != nil {
		return Manifest{}, err
	}
	return ParseManifest(data)
}

func ParseManifest(data []byte) (Manifest, error) {
	var m Manifest
	if err := json.Unmarshal(data, &m); err != nil {
		return Manifest{}, err
	}
	if len(m.Apps) == 0 {
		return Manifest{}, errors.New("empty manifest")
	}
	for id, app := range m.Apps {
		if !validAppIDRe.MatchString(id) {
			return Manifest{}, fmt.Errorf("invalid manifest app_id %q", id)
		}
		hasExec := app.Executable != ""
		hasFlatpak := app.FlatpakID != ""
		if hasExec == hasFlatpak {
			return Manifest{}, fmt.Errorf("manifest app %q must set exactly one of executable or flatpak_id", id)
		}
		if hasExec && !validExecRe.MatchString(app.Executable) {
			return Manifest{}, fmt.Errorf("invalid manifest executable %q", app.Executable)
		}
		if hasFlatpak {
			if !ValidFlatpakID(app.FlatpakID) {
				return Manifest{}, fmt.Errorf("invalid manifest flatpak_id %q", app.FlatpakID)
			}
			if len(app.Args) > 0 {
				return Manifest{}, fmt.Errorf("manifest flatpak app %q must not override args", id)
			}
		}
	}
	return m, nil
}

func ParseOpenPayload(payload []byte) (string, uint16, uint16, error) {
	nul := strings.IndexByte(string(payload), 0)
	if nul <= 0 || nul > MaxAppIDLen {
		return "", 0, 0, errors.New("invalid open payload app_id")
	}
	appID := string(payload[:nul])
	if !validAppIDRe.MatchString(appID) {
		return "", 0, 0, errors.New("invalid app_id characters")
	}
	geom := string(payload[nul+1:])
	x := strings.IndexByte(geom, 'x')
	if x <= 0 || x >= len(geom)-1 {
		return "", 0, 0, errors.New("invalid open geometry")
	}
	w, err := strconv.ParseUint(geom[:x], 10, 16)
	if err != nil || w < MinWidth || w > MaxWidth {
		return "", 0, 0, errors.New("invalid open width")
	}
	h, err := strconv.ParseUint(geom[x+1:], 10, 16)
	if err != nil || h < MinHeight || h > MaxHeight {
		return "", 0, 0, errors.New("invalid open height")
	}
	return appID, uint16(w), uint16(h), nil
}

func RenderSwayConfig(width, height uint16) string {
	return fmt.Sprintf(
		"# Private headless Sway session (no Xwayland, no host shortcuts).\n"+
			"xwayland disable\n"+
			"output HEADLESS-1 mode %dx%d\n"+
			"default_border none\n"+
			"seat seat0 fallback true\n"+
			"focus_follows_mouse no\n",
		width, height,
	)
}

func ExpandAppArgs(args []string, home string) []string {
	out := make([]string, len(args))
	for i, a := range args {
		out[i] = strings.ReplaceAll(a, "{HOME}", home)
	}
	return out
}

func readRootConfigFile(name string) ([]byte, error) {
	root, err := os.OpenRoot("/etc/unclassic")
	if err != nil {
		return nil, err
	}
	defer root.Close()
	f, err := root.Open(name)
	if err != nil {
		return nil, err
	}
	defer f.Close()
	info, err := f.Stat()
	if err != nil || !info.Mode().IsRegular() || info.Size() > 256*1024 {
		return nil, os.ErrNotExist
	}
	return io.ReadAll(io.LimitReader(f, 256*1024))
}

func PrepareSessionProfile(appID, home string, uid, gid int) error {
	if err := os.MkdirAll(home, 0700); err != nil {
		return err
	}
	if hinfo, err := os.Lstat(home); err != nil {
		return err
	} else if !hinfo.IsDir() || hinfo.Mode()&os.ModeSymlink != 0 {
		return errors.New("session home must be a real directory")
	}
	if uid >= 0 && gid >= 0 {
		if err := os.Lchown(home, uid, gid); err != nil {
			return err
		}
	}
	root, err := os.OpenRoot(home)
	if err != nil {
		return err
	}
	defer root.Close()

	ensureDir := func(rel string) error {
		if err := root.Mkdir(rel, 0700); err != nil && !errors.Is(err, os.ErrExist) {
			return err
		}
		d, err := root.Open(rel)
		if err != nil {
			return err
		}
		defer d.Close()
		info, err := d.Stat()
		if err != nil {
			return err
		}
		if !info.IsDir() {
			return fmt.Errorf("%s is not a directory", rel)
		}
		if uid >= 0 && gid >= 0 {
			return d.Chown(uid, gid)
		}
		return nil
	}
	writeOwned := func(rel string, data []byte, mode os.FileMode) error {
		f, err := root.OpenFile(rel, os.O_WRONLY|os.O_CREATE|os.O_TRUNC, mode)
		if err != nil {
			return err
		}
		defer f.Close()
		if uid >= 0 && gid >= 0 {
			if err := f.Chown(uid, gid); err != nil {
				return err
			}
		}
		_, err = f.Write(data)
		return err
	}

	if appID == "firefox" {
		if err := ensureDir("profile"); err != nil {
			return err
		}
		if js, err := readRootConfigFile("user.js"); err == nil {
			if err := writeOwned(filepath.Join("profile", "user.js"), js, 0600); err != nil {
				return err
			}
		} else if !os.IsNotExist(err) {
			return err
		}
		return nil
	}

	gtk3 := filepath.Join(".config", "gtk-3.0")
	gtk4 := filepath.Join(".config", "gtk-4.0")
	for _, d := range []string{".config", gtk3, gtk4} {
		if err := ensureDir(d); err != nil {
			return err
		}
	}
	var css []byte
	var cssErr error
	if css, cssErr = readRootConfigFile("platinum.css"); cssErr != nil && os.IsNotExist(cssErr) {
		css, cssErr = readRootConfigFile("gtk.css")
	}
	if cssErr == nil {
		if err := writeOwned(filepath.Join(gtk3, "gtk.css"), css, 0600); err != nil {
			return err
		}
		if err := writeOwned(filepath.Join(gtk4, "gtk.css"), css, 0600); err != nil {
			return err
		}
	} else if !os.IsNotExist(cssErr) {
		return cssErr
	}
	if _, err := os.Stat("/run/uc-D"); err == nil {
		if err := writeOwned(filepath.Join(gtk3, "bookmarks"), []byte("file:///mac Mac OS 9\n"), 0600); err != nil {
			return err
		}
	}
	if appID == "galculator" {
		gdir := filepath.Join(".config", "galculator")
		if err := ensureDir(gdir); err != nil {
			return err
		}
		conf := []byte("[general]\nshow_menu_bar=FALSE\n")
		if custom, err := readRootConfigFile("galculator.conf"); err == nil {
			conf = custom
		} else if !os.IsNotExist(err) {
			return err
		}
		if err := writeOwned(filepath.Join(gdir, "galculator.conf"), conf, 0600); err != nil {
			return err
		}
	}
	return nil
}
