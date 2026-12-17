package main

import (
	"crypto/sha256"
	"encoding/binary"
	"encoding/hex"
	"errors"
	"io"
	"os"
	"path/filepath"
	"strings"
	"time"
)

const (
	inboxSubdir                 = "unclassic-inbox"
	inboxTempPrefix             = ".uc-part-"
	inboxTempSuffix             = ".tmp"
	maxConcurrentInboxTransfers = 8
	defaultInboxTransferTTL     = 2 * time.Minute
)

type inboxTransfer struct {
	offset    uint32
	total     uint32
	tmpName   string
	updatedAt time.Time
}

func inboxRelPath() string {
	return filepath.Join(".local", "share", inboxSubdir)
}

func inboxDirPath(homeDir string) string {
	return filepath.Join(homeDir, ".local", "share", inboxSubdir)
}

func openInboxRoot(homeDir string, uid, gid uint32, create bool) (*os.Root, func(), error) {
	if create {
		if err := os.MkdirAll(homeDir, 0700); err != nil {
			return nil, nil, err
		}
	}
	homeRoot, err := os.OpenRoot(homeDir)
	if err != nil {
		return nil, nil, err
	}
	if create {
		relDirs := []string{
			".local",
			filepath.Join(".local", "share"),
			inboxRelPath(),
		}
		for _, rel := range relDirs {
			if err := homeRoot.Mkdir(rel, 0700); err != nil && !errors.Is(err, os.ErrExist) {
				_ = homeRoot.Close()
				return nil, nil, err
			}
			d, err := homeRoot.Open(rel)
			if err != nil {
				_ = homeRoot.Close()
				return nil, nil, err
			}
			info, statErr := d.Stat()
			if statErr != nil || !info.IsDir() {
				_ = d.Close()
				_ = homeRoot.Close()
				if statErr != nil {
					return nil, nil, statErr
				}
				return nil, nil, errors.New("inbox parent is not a directory")
			}
			if uid > 0 {
				_ = d.Chown(int(uid), int(gid))
			}
			_ = d.Close()
		}
	}
	inboxRoot, err := homeRoot.OpenRoot(inboxRelPath())
	if err != nil {
		_ = homeRoot.Close()
		return nil, nil, err
	}
	cleanup := func() {
		_ = inboxRoot.Close()
		_ = homeRoot.Close()
	}
	return inboxRoot, cleanup, nil
}

func (ls *linuxSession) inboxNow() time.Time {
	if ls.nowFn != nil {
		return ls.nowFn()
	}
	return time.Now()
}

func (ls *linuxSession) inboxTTLDuration() time.Duration {
	if ls.inboxTTL > 0 {
		return ls.inboxTTL
	}
	return defaultInboxTransferTTL
}

func (ls *linuxSession) pruneExpiredInboxLocked(inboxRoot *os.Root, now time.Time) {
	ttl := ls.inboxTTLDuration()
	for name, tr := range ls.inboxActive {
		if now.Sub(tr.updatedAt) >= ttl {
			if inboxRoot != nil && tr.tmpName != "" {
				_ = inboxRoot.Remove(tr.tmpName)
			}
			delete(ls.inboxActive, name)
		}
	}
}

func (ls *linuxSession) cleanupInboxTemps() {
	ls.actionMu.Lock()
	defer ls.actionMu.Unlock()

	if ls.homeDir == "" {
		clear(ls.inboxActive)
		return
	}
	inboxRoot, closeRoot, err := openInboxRoot(ls.homeDir, ls.uid, ls.gid, false)
	if err != nil {
		clear(ls.inboxActive)
		return
	}
	defer closeRoot()

	for _, tr := range ls.inboxActive {
		if tr.tmpName != "" {
			_ = inboxRoot.Remove(tr.tmpName)
		}
	}
	clear(ls.inboxActive)

	// Sweep any orphaned partial temp files that survived an earlier error or crash.
	if dir, err := inboxRoot.Open("."); err == nil {
		if names, rerr := dir.Readdirnames(-1); rerr == nil {
			for _, name := range names {
				if strings.HasPrefix(name, inboxTempPrefix) && strings.HasSuffix(name, inboxTempSuffix) {
					_ = inboxRoot.Remove(name)
				}
			}
		}
		_ = dir.Close()
	}
}

func (ls *linuxSession) HandleAction(payload []byte) error {
	if len(payload) < 2 {
		return errors.New("truncated action payload")
	}
	switch payload[0] {
	case ActionOpenURL:
		if ls.appID != "firefox" {
			return errors.New("URL handoff only permitted on browser sessions")
		}
		rawURL := string(payload[1:])
		if !ValidHTTPURL(rawURL) {
			return errors.New("invalid http/https URL")
		}
		exe := ls.spec.Executable
		if exe == "" {
			exe = "/usr/bin/firefox-esr"
		}
		return ls.runDetachedInSession(
			exe, "-profile", filepath.Join(ls.homeDir, "profile"), "-new-tab", "--", rawURL,
		)
	case ActionInboxPut:
		return ls.handleInboxPut(payload[1:])
	default:
		return errors.New("unknown action subtype")
	}
}

func (ls *linuxSession) handleInboxPut(p []byte) error {
	if len(p) < 11 {
		return errors.New("truncated inbox payload")
	}
	commit := p[0]
	offset := binary.BigEndian.Uint32(p[1:5])
	total := binary.BigEndian.Uint32(p[5:9])
	nlen := int(p[9])
	if len(p) < 10+nlen {
		return errors.New("truncated inbox name")
	}
	name := string(p[10 : 10+nlen])
	chunk := p[10+nlen:]
	if (commit != 0 && commit != 1) || !ValidInboxFilename(name) {
		return errors.New("invalid inbox metadata")
	}
	if total > MaxInboxFile || len(chunk) > MaxInboxChunk ||
		uint64(offset)+uint64(len(chunk)) > uint64(total) {
		return errors.New("inbox upload exceeds bounds")
	}

	ls.actionMu.Lock()
	defer ls.actionMu.Unlock()

	if ls.inboxActive == nil {
		ls.inboxActive = make(map[string]inboxTransfer)
	}
	inboxRoot, closeRoot, err := openInboxRoot(ls.homeDir, ls.uid, ls.gid, true)
	if err != nil {
		return err
	}
	defer closeRoot()

	now := ls.inboxNow()
	ls.pruneExpiredInboxLocked(inboxRoot, now)
	if _, exists := ls.inboxActive[name]; !exists && len(ls.inboxActive) >= maxConcurrentInboxTransfers {
		return errors.New("too many concurrent inbox transfers")
	}

	sum := sha256.Sum256([]byte(name))
	tmpName := inboxTempPrefix + hex.EncodeToString(sum[:8]) + inboxTempSuffix
	abortTransfer := func() {
		_ = inboxRoot.Remove(tmpName)
		delete(ls.inboxActive, name)
	}

	flags := os.O_CREATE | os.O_WRONLY
	if offset == 0 {
		flags |= os.O_TRUNC
	}
	f, err := inboxRoot.OpenFile(tmpName, flags, 0600)
	if err != nil {
		abortTransfer()
		return err
	}
	if offset > 0 {
		if _, err := f.Seek(int64(offset), io.SeekStart); err != nil {
			_ = f.Close()
			abortTransfer()
			return err
		}
	}
	if len(chunk) > 0 {
		if _, err := f.Write(chunk); err != nil {
			_ = f.Close()
			abortTransfer()
			return err
		}
	}
	if ls.uid > 0 {
		_ = f.Chown(int(ls.uid), int(ls.gid))
	}
	if err := f.Close(); err != nil {
		abortTransfer()
		return err
	}

	endOff := offset + uint32(len(chunk))
	ls.inboxActive[name] = inboxTransfer{
		offset:    endOff,
		total:     total,
		tmpName:   tmpName,
		updatedAt: now,
	}
	if commit == 1 {
		if endOff != total {
			abortTransfer()
			return errors.New("incomplete inbox commit")
		}
		if st, err := inboxRoot.Lstat(name); err == nil && st.Mode()&os.ModeSymlink != 0 {
			abortTransfer()
			return errors.New("refusing symlink inbox destination")
		}
		// Keep atomic temp creation and final rename strictly inside inboxRoot so
		// neither source nor destination can traverse symlinks outside the root.
		if err := inboxRoot.Rename(tmpName, name); err != nil {
			abortTransfer()
			return err
		}
		delete(ls.inboxActive, name)
		stagedPath := filepath.Join(inboxDirPath(ls.homeDir), name)
		if ls.spec.FlatpakID != "" {
			return ls.runDetachedInSession(
				"/usr/bin/flatpak", "run", "--branch=stable", "--", ls.spec.FlatpakID, stagedPath,
			)
		}
		if ls.appID == "firefox" {
			exe := ls.spec.Executable
			if exe == "" {
				exe = "/usr/bin/firefox-esr"
			}
			return ls.runDetachedInSession(
				exe, "-profile", filepath.Join(ls.homeDir, "profile"), "-new-tab", "--", stagedPath,
			)
		}
		if ls.spec.Executable != "" {
			args := append(ExpandAppArgs(ls.spec.Args, ls.homeDir), stagedPath)
			return ls.runDetachedInSession(ls.spec.Executable, args...)
		}
	}
	return nil
}
