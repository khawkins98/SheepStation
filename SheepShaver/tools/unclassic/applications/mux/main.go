package main

import (
	"context"
	"crypto/sha256"
	"encoding/binary"
	"encoding/hex"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"io"
	"net"
	"os"
	"os/exec"
	"os/signal"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
	"syscall"
	"time"
)

// Session represents one active per-channel isolated graphical session.
type Session interface {
	SendRFB(data []byte) error
	Close() error
	Done() <-chan error
}

// ActionSession optionally receives host-authenticated control actions (`UC3_MUX_ACTION`)
// scoped strictly to the session's active channel and epoch.
type ActionSession interface {
	HandleAction(payload []byte) error
}

// SessionStarter launches a manifest-approved graphical session and wires
// its RFB stream into emitRFB.
type SessionStarter interface {
	Start(
		ctx context.Context,
		channelID uint16,
		epoch uint32,
		appID string,
		spec ManifestApp,
		width, height uint16,
		emitRFB func([]byte) error,
	) (pid int, sess Session, err error)
}

type preframedSessionStarter interface {
	StartPreframed(
		ctx context.Context,
		channelID uint16,
		epoch uint32,
		appID string,
		spec ManifestApp,
		width, height uint16,
		emitRFBPreframed func([]byte) error,
	) (pid int, sess Session, err error)
}

type channelState struct {
	activeEpoch  uint32
	retiredEpoch uint32
	session      Session
	cancel       context.CancelFunc
	starting     bool
	closing      bool
	quarantined  bool
	sendCh       chan []byte
	sendStop     chan struct{}
	stopSendOnce *sync.Once
}

type Supervisor struct {
	port         io.ReadWriteCloser
	manifest     Manifest
	manifestPath string
	starter      SessionStarter

	writeMu     sync.Mutex
	writeBuf    []byte
	portBroken  atomic.Bool
	writeFailed atomic.Bool

	mu        sync.Mutex
	cancelRun context.CancelFunc
	channels  map[uint16]*channelState
	wg        sync.WaitGroup
}

func NewSupervisor(port io.ReadWriteCloser, manifest Manifest, starter SessionStarter) *Supervisor {
	return &Supervisor{
		port:     port,
		manifest: manifest,
		starter:  starter,
		channels: make(map[uint16]*channelState),
	}
}

func (s *Supervisor) SetManifestPath(path string) {
	s.mu.Lock()
	s.manifestPath = path
	s.mu.Unlock()
}

var ErrChannelQuarantined = errors.New("channel cleanup failed; quarantined")
var ErrAppExitOK = errors.New("app exited cleanly")

func (s *Supervisor) writeAllLocked(pkt []byte) error {
	if s.portBroken.Load() {
		return io.ErrClosedPipe
	}
	var err error
	for len(pkt) > 0 {
		var n int
		n, err = s.port.Write(pkt)
		if err != nil {
			break
		}
		if n <= 0 {
			err = io.ErrShortWrite
			break
		}
		pkt = pkt[n:]
	}
	if err != nil {
		s.writeFailed.Store(true)
		s.portBroken.Store(true)
	}
	return err
}

func (s *Supervisor) finalizeWriteErr(err error) {
	if err == nil || errors.Is(err, io.ErrClosedPipe) {
		return
	}
	_ = s.port.Close()
	s.mu.Lock()
	cancel := s.cancelRun
	s.mu.Unlock()
	if cancel != nil {
		cancel()
	}
}

func packMuxHeader(hdr []byte, channelID uint16, epoch uint32, flags uint16, payloadLen int) {
	binary.BigEndian.PutUint16(hdr[0:2], channelID)
	binary.BigEndian.PutUint32(hdr[2:6], epoch)
	binary.BigEndian.PutUint16(hdr[6:8], flags)
	binary.BigEndian.PutUint32(hdr[8:12], uint32(payloadLen))
}

func (s *Supervisor) sendFrame(f MuxFrame) error {
	if len(f.Payload) > MuxMaxPayload {
		return fmt.Errorf("mux payload too large: %d", len(f.Payload))
	}
	need := MuxHeaderLen + len(f.Payload)
	s.writeMu.Lock()
	if s.portBroken.Load() {
		s.writeMu.Unlock()
		return io.ErrClosedPipe
	}
	if cap(s.writeBuf) < need {
		s.writeBuf = make([]byte, need)
	}
	pkt := s.writeBuf[:need]
	packMuxHeader(pkt[0:MuxHeaderLen], f.ChannelID, f.Epoch, f.Flags, len(f.Payload))
	copy(pkt[MuxHeaderLen:], f.Payload)
	err := s.writeAllLocked(pkt)
	s.writeMu.Unlock()
	s.finalizeWriteErr(err)
	return err
}

func (s *Supervisor) sendPreframed(channelID uint16, epoch uint32, flags uint16, pkt []byte) error {
	if len(pkt) < MuxHeaderLen || len(pkt)-MuxHeaderLen > MuxMaxPayload {
		return fmt.Errorf("mux packet payload invalid size: %d", len(pkt)-MuxHeaderLen)
	}
	packMuxHeader(pkt[0:MuxHeaderLen], channelID, epoch, flags, len(pkt)-MuxHeaderLen)
	s.writeMu.Lock()
	err := s.writeAllLocked(pkt)
	s.writeMu.Unlock()
	s.finalizeWriteErr(err)
	return err
}

func (s *Supervisor) SendHello(euid, pid int, bootID string) error {
	payload := fmt.Sprintf("%d %d %s", euid, pid, strings.TrimSpace(bootID))
	return s.sendFrame(MuxFrame{
		ChannelID: 0,
		Epoch:     0,
		Flags:     FlagHello,
		Payload:   []byte(payload),
	})
}

func (s *Supervisor) Run(ctx context.Context) error {
	runCtx, cancelRun := context.WithCancel(ctx)
	s.mu.Lock()
	s.cancelRun = cancelRun
	s.mu.Unlock()
	defer func() {
		cancelRun()
		s.mu.Lock()
		s.cancelRun = nil
		s.mu.Unlock()
	}()

	for {
		if runCtx.Err() != nil {
			s.shutdownAll()
			return runCtx.Err()
		}
		frame, err := ReadMuxFrame(s.port)
		if err != nil {
			s.shutdownAll()
			if ctx.Err() != nil {
				return ctx.Err()
			}
			if s.writeFailed.Load() {
				return errors.New("uc-mux port write failed")
			}
			if errors.Is(err, io.EOF) {
				return nil
			}
			return err
		}
		if err := s.handleFrame(runCtx, frame); err != nil {
			s.shutdownAll()
			return err
		}
	}
}

func (s *Supervisor) shutdownAll() {
	s.portBroken.Store(true)
	_ = s.port.Close()
	s.mu.Lock()
	var toClose []Session
	for _, st := range s.channels {
		if st.cancel != nil {
			st.cancel()
		}
		if st.stopSendOnce != nil && st.sendStop != nil {
			st.stopSendOnce.Do(func() { close(st.sendStop) })
		}
		if st.session != nil && !st.closing {
			st.closing = true
			toClose = append(toClose, st.session)
		}
	}
	s.mu.Unlock()
	for _, sess := range toClose {
		_ = sess.Close()
	}
	s.wg.Wait()
}

func (s *Supervisor) handleFrame(ctx context.Context, f MuxFrame) error {
	if f.ChannelID == 0 || f.ChannelID > MaxSessions {
		return nil
	}
	switch {
	case f.Flags&FlagOpen != 0:
		s.handleOpen(ctx, f)
	case f.Flags&FlagClose != 0:
		s.handleClose(f.ChannelID, f.Epoch)
	case f.Flags&FlagData != 0:
		s.mu.Lock()
		st := s.channels[f.ChannelID]
		var sendCh chan []byte
		var sendStop chan struct{}
		valid := st != nil && !st.closing && !st.starting && st.session != nil && st.activeEpoch == f.Epoch
		if valid {
			sendCh = st.sendCh
			sendStop = st.sendStop
		}
		s.mu.Unlock()
		if valid && len(f.Payload) > 0 && sendCh != nil {
			cp := make([]byte, len(f.Payload))
			copy(cp, f.Payload)
			select {
			case <-sendStop:
			case sendCh <- cp:
			default:
				go s.handleClose(f.ChannelID, f.Epoch)
			}
		}
	case f.Flags&FlagAction != 0:
		s.mu.Lock()
		st := s.channels[f.ChannelID]
		var actSess ActionSession
		if st != nil && !st.closing && !st.starting && st.session != nil && st.activeEpoch == f.Epoch {
			if as, ok := st.session.(ActionSession); ok {
				actSess = as
			}
		}
		s.mu.Unlock()
		if actSess != nil && len(f.Payload) > 0 {
			cp := make([]byte, len(f.Payload))
			copy(cp, f.Payload)
			go func() {
				if err := actSess.HandleAction(cp); err != nil {
					fmt.Fprintf(os.Stderr, "uc-mux action error ch=%d: %v\n", f.ChannelID, err)
				}
			}()
		}
	}
	return nil
}

func (s *Supervisor) handleOpen(ctx context.Context, f MuxFrame) {
	ch, epoch := f.ChannelID, f.Epoch
	s.mu.Lock()
	st := s.channels[ch]
	if st == nil {
		st = &channelState{}
		s.channels[ch] = st
	}
	if epoch == 0 || epoch <= st.activeEpoch || epoch <= st.retiredEpoch ||
		st.starting || st.session != nil || st.closing || st.quarantined {
		reason := "invalid or busy channel epoch"
		flags := FlagError | FlagResetAck
		if st.quarantined {
			reason = "channel quarantined after failed process reap"
			flags |= FlagQuarantined
		}
		s.mu.Unlock()
		_ = s.sendFrame(MuxFrame{
			ChannelID: ch,
			Epoch:     epoch,
			Flags:     flags,
			Payload:   []byte(reason),
		})
		return
	}
	appID, w, h, err := ParseOpenPayload(f.Payload)
	if err != nil {
		st.retiredEpoch = epoch
		s.mu.Unlock()
		_ = s.sendFrame(MuxFrame{
			ChannelID: ch,
			Epoch:     epoch,
			Flags:     FlagError,
			Payload:   []byte(err.Error()),
		})
		_ = s.sendFrame(MuxFrame{
			ChannelID: ch,
			Epoch:     epoch,
			Flags:     FlagResetAck,
		})
		return
	}
	if s.manifestPath != "" {
		if reloaded, rerr := LoadManifest(s.manifestPath); rerr == nil {
			s.manifest = reloaded
		}
	}
	spec, ok := s.manifest.Apps[appID]
	if !ok {
		st.retiredEpoch = epoch
		s.mu.Unlock()
		_ = s.sendFrame(MuxFrame{
			ChannelID: ch,
			Epoch:     epoch,
			Flags:     FlagError,
			Payload:   []byte("unknown manifest application"),
		})
		_ = s.sendFrame(MuxFrame{
			ChannelID: ch,
			Epoch:     epoch,
			Flags:     FlagResetAck,
		})
		return
	}
	sessCtx, cancel := context.WithCancel(ctx)
	st.activeEpoch = epoch
	st.starting = true
	st.closing = false
	st.cancel = cancel
	st.sendCh = make(chan []byte, 64)
	st.sendStop = make(chan struct{})
	st.stopSendOnce = &sync.Once{}
	s.mu.Unlock()

	s.wg.Add(1)
	go s.runSession(sessCtx, ch, epoch, appID, spec, w, h)
}

func (s *Supervisor) runSession(
	ctx context.Context,
	ch uint16,
	epoch uint32,
	appID string,
	spec ManifestApp,
	w, h uint16,
) {
	defer s.wg.Done()

	var readyMu sync.Mutex
	ready := false
	var preReady [][]byte
	preReadyBytes := 0
	const maxPreReadyBytes = 256 * 1024

	forwardRFB := func(data []byte, preframed bool) error {
		payload := data
		if preframed {
			if len(data) < MuxHeaderLen {
				return errors.New("preframed mux packet shorter than header")
			}
			payload = data[MuxHeaderLen:]
		}
		s.mu.Lock()
		st := s.channels[ch]
		valid := st != nil && st.activeEpoch == epoch && st.retiredEpoch < epoch && !st.closing
		s.mu.Unlock()
		if !valid {
			return io.ErrClosedPipe
		}

		readyMu.Lock()
		defer readyMu.Unlock()
		if !ready {
			if preReadyBytes+len(payload) > maxPreReadyBytes {
				return errors.New("pre-ready RFB buffer overflow")
			}
			cp := make([]byte, len(payload))
			copy(cp, payload)
			preReady = append(preReady, cp)
			preReadyBytes += len(cp)
			return nil
		}
		if preframed {
			return s.sendPreframed(ch, epoch, FlagData, data)
		}
		return s.sendFrame(MuxFrame{
			ChannelID: ch,
			Epoch:     epoch,
			Flags:     FlagData,
			Payload:   payload,
		})
	}

	var (
		pid  int
		sess Session
		err  error
	)
	if pf, ok := s.starter.(preframedSessionStarter); ok {
		pid, sess, err = pf.StartPreframed(ctx, ch, epoch, appID, spec, w, h, func(pkt []byte) error {
			return forwardRFB(pkt, true)
		})
	} else {
		pid, sess, err = s.starter.Start(ctx, ch, epoch, appID, spec, w, h, func(chunk []byte) error {
			return forwardRFB(chunk, false)
		})
	}
	if err != nil {
		s.retireSession(ch, epoch, nil, nil, true, err.Error(), errors.Is(err, ErrChannelQuarantined), false)
		return
	}

	s.mu.Lock()
	st := s.channels[ch]
	alreadyClosing := st == nil || st.activeEpoch != epoch || st.closing
	var sendCh chan []byte
	var sendStop chan struct{}
	if !alreadyClosing {
		st.starting = false
		st.session = sess
		sendCh = st.sendCh
		sendStop = st.sendStop
	} else if st != nil && st.activeEpoch == epoch {
		st.starting = false
	}
	s.mu.Unlock()
	if alreadyClosing {
		s.retireSession(ch, epoch, sess, nil, false, "", false, false)
		return
	}

	var writerWG sync.WaitGroup
	writerWG.Add(1)
	go func() {
		defer writerWG.Done()
		for {
			select {
			case <-sendStop:
				return
			case payload := <-sendCh:
				if err := sess.SendRFB(payload); err != nil {
					go s.handleClose(ch, epoch)
					return
				}
			}
		}
	}()

	readyPayload := strconv.Itoa(pid)
	if ri, ok := sess.(ReadyInfoSession); ok && ri.WayvncPID() > 0 {
		readyPayload = fmt.Sprintf("%d wayvnc=%d", pid, ri.WayvncPID())
	}
	if err := s.sendFrame(MuxFrame{
		ChannelID: ch,
		Epoch:     epoch,
		Flags:     FlagReady,
		Payload:   []byte(readyPayload),
	}); err != nil {
		s.retireSession(ch, epoch, sess, &writerWG, false, "", false, false)
		return
	}

	readyMu.Lock()
	ready = true
	var flushErr error
	for _, chunk := range preReady {
		if err := s.sendFrame(MuxFrame{
			ChannelID: ch,
			Epoch:     epoch,
			Flags:     FlagData,
			Payload:   chunk,
		}); err != nil {
			flushErr = err
			break
		}
	}
	preReady = nil
	readyMu.Unlock()
	if flushErr != nil {
		s.retireSession(ch, epoch, sess, &writerWG, false, "", false, false)
		return
	}

	// Wait for either the session to exit/crash or host Close() via handleClose.
	sessErr := <-sess.Done()
	appCleanExit := sessErr == nil || errors.Is(sessErr, ErrAppExitOK)
	s.retireSession(ch, epoch, sess, &writerWG, false, "", false, appCleanExit)
}

func (s *Supervisor) handleClose(ch uint16, epoch uint32) {
	s.mu.Lock()
	st := s.channels[ch]
	if st == nil || st.activeEpoch != epoch || st.retiredEpoch >= epoch || st.closing {
		s.mu.Unlock()
		return
	}
	st.closing = true
	if st.cancel != nil {
		st.cancel()
	}
	if st.stopSendOnce != nil && st.sendStop != nil {
		st.stopSendOnce.Do(func() { close(st.sendStop) })
	}
	sess := st.session
	s.mu.Unlock()
	if sess != nil {
		go func() { _ = sess.Close() }()
	}
}

func (s *Supervisor) retireSession(ch uint16, epoch uint32, sess Session, writerWG *sync.WaitGroup, failedStart bool, errMsg string, forceQuarantine bool, appCleanExit bool) {
	s.mu.Lock()
	st := s.channels[ch]
	if st == nil || st.activeEpoch != epoch || st.retiredEpoch >= epoch {
		s.mu.Unlock()
		if writerWG != nil {
			writerWG.Wait()
		}
		return
	}
	hostClosed := st.closing
	st.closing = true
	st.starting = false
	if st.cancel != nil {
		st.cancel()
	}
	if st.stopSendOnce != nil && st.sendStop != nil {
		st.stopSendOnce.Do(func() { close(st.sendStop) })
	}
	s.mu.Unlock()

	var closeErr error
	if sess != nil {
		closeErr = sess.Close()
	}
	if writerWG != nil {
		writerWG.Wait()
	}

	quarantine := closeErr != nil || forceQuarantine
	s.mu.Lock()
	st = s.channels[ch]
	if st != nil && st.activeEpoch == epoch {
		if quarantine {
			st.quarantined = true
		}
		st.session = nil
		st.cancel = nil
		st.closing = false
		st.starting = false
		st.sendCh = nil
		st.sendStop = nil
		st.stopSendOnce = nil
		st.retiredEpoch = epoch
	}
	s.mu.Unlock()

	if quarantine {
		reason := errMsg
		if closeErr != nil {
			reason = closeErr.Error()
		}
		_ = s.sendFrame(MuxFrame{
			ChannelID: ch,
			Epoch:     epoch,
			Flags:     FlagError | FlagResetAck | FlagQuarantined,
			Payload:   []byte(reason),
		})
		return
	}
	if failedStart && !hostClosed {
		_ = s.sendFrame(MuxFrame{
			ChannelID: ch,
			Epoch:     epoch,
			Flags:     FlagError,
			Payload:   []byte(errMsg),
		})
	} else if !hostClosed {
		closeReason := make([]byte, 4)
		if !appCleanExit {
			binary.BigEndian.PutUint32(closeReason, 2)
		}
		_ = s.sendFrame(MuxFrame{
			ChannelID: ch,
			Epoch:     epoch,
			Flags:     FlagClose,
			Payload:   closeReason,
		})
	}
	_ = s.sendFrame(MuxFrame{
		ChannelID: ch,
		Epoch:     epoch,
		Flags:     FlagResetAck,
	})
}

// --- Real Linux Sway + wayvnc + manifest executable session starter ---

type linuxStarter struct {
	sessRoot  string
	procRoot  string
	homesRoot string
	audioDir  string
}

type ReadyInfoSession interface {
	WayvncPID() int
}

type linuxSession struct {
	pgid      int
	uid       uint32
	gid       uint32
	wayvncPID int
	appID     string
	homeDir   string
	spec      ManifestApp
	env       []string
	sessDir   string
	procRoot  string
	rfbConn   net.Conn
	cmdDone   []chan struct{}

	actionMu    sync.Mutex
	inboxActive map[string]uint32
	actionHook  func(bin string, args ...string) error

	closeOnce sync.Once
	closeErr  error
	doneCh    chan error
	readerWG  sync.WaitGroup
}

func (ls *linuxSession) WayvncPID() int {
	return ls.wayvncPID
}

func (ls *linuxSession) runDetachedInSession(bin string, args ...string) error {
	if ls.actionHook != nil {
		return ls.actionHook(bin, args...)
	}
	cmd := exec.Command(bin, args...)
	cmd.Dir = ls.homeDir
	cmd.Env = ls.env
	cmd.SysProcAttr = &syscall.SysProcAttr{
		Setpgid:    true,
		Pgid:       ls.pgid,
		Credential: &syscall.Credential{Uid: ls.uid, Gid: ls.gid},
	}
	cmd.Stderr = os.Stderr
	if err := cmd.Start(); err != nil {
		return err
	}
	go func() { _ = cmd.Wait() }()
	return nil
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
		p := payload[1:]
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
			ls.inboxActive = make(map[string]uint32)
		}
		if _, exists := ls.inboxActive[name]; !exists && len(ls.inboxActive) >= 8 {
			return errors.New("too many concurrent inbox transfers")
		}
		if err := os.MkdirAll(ls.homeDir, 0700); err != nil {
			return err
		}
		homeRoot, err := os.OpenRoot(ls.homeDir)
		if err != nil {
			return err
		}
		defer homeRoot.Close()
		if err := homeRoot.Mkdir("Inbox", 0700); err != nil && !errors.Is(err, os.ErrExist) {
			return err
		}
		if ls.uid > 0 {
			if inboxDir, err := homeRoot.Open("Inbox"); err == nil {
				_ = inboxDir.Chown(int(ls.uid), int(ls.gid))
				_ = inboxDir.Close()
			}
		}
		inboxRoot, err := homeRoot.OpenRoot("Inbox")
		if err != nil {
			return err
		}
		defer inboxRoot.Close()
		sum := sha256.Sum256([]byte(name))
		tmpName := ".uc-part-" + hex.EncodeToString(sum[:8]) + ".tmp"
		flags := os.O_CREATE | os.O_WRONLY
		if offset == 0 {
			flags |= os.O_TRUNC
		}
		f, err := inboxRoot.OpenFile(tmpName, flags, 0600)
		if err != nil {
			return err
		}
		if offset > 0 {
			if _, err := f.Seek(int64(offset), io.SeekStart); err != nil {
				_ = f.Close()
				return err
			}
		}
		if len(chunk) > 0 {
			if _, err := f.Write(chunk); err != nil {
				_ = f.Close()
				return err
			}
		}
		if ls.uid > 0 {
			_ = f.Chown(int(ls.uid), int(ls.gid))
		}
		if err := f.Close(); err != nil {
			return err
		}
		endOff := offset + uint32(len(chunk))
		ls.inboxActive[name] = endOff
		if commit == 1 && endOff == total {
			if st, err := inboxRoot.Lstat(name); err == nil && st.Mode()&os.ModeSymlink != 0 {
				return errors.New("refusing symlink inbox destination")
			}
			stagedPath := filepath.Join(ls.homeDir, "Inbox", name)
			tmpPath := filepath.Join(ls.homeDir, "Inbox", tmpName)
			if err := os.Rename(tmpPath, stagedPath); err != nil {
				return err
			}
			delete(ls.inboxActive, name)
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
	default:
		return errors.New("unknown action subtype")
	}
}

func (ls *linuxSession) SendRFB(data []byte) error {
	_ = ls.rfbConn.SetWriteDeadline(time.Now().Add(2 * time.Second))
	for len(data) > 0 {
		n, err := ls.rfbConn.Write(data)
		if err != nil {
			return err
		}
		if n <= 0 {
			return io.ErrShortWrite
		}
		data = data[n:]
	}
	return nil
}

func (ls *linuxSession) Done() <-chan error {
	return ls.doneCh
}

func (ls *linuxSession) Close() error {
	ls.closeOnce.Do(func() {
		if ls.rfbConn != nil {
			_ = ls.rfbConn.Close()
		}
		ls.readerWG.Wait()
		if ls.pgid > 0 {
			_ = syscall.Kill(-ls.pgid, syscall.SIGKILL)
		}
		for _, ch := range ls.cmdDone {
			select {
			case <-ch:
			case <-time.After(3 * time.Second):
				if ls.closeErr == nil {
					ls.closeErr = errors.New("timed out waiting for session process exit")
				}
			}
		}
		if err := killAndQuietUID(ls.uid, ls.procRoot); err != nil {
			ls.closeErr = err
		}
		if ls.sessDir != "" {
			if err := os.RemoveAll(ls.sessDir); err != nil && ls.closeErr == nil {
				ls.closeErr = err
			}
		}
	})
	return ls.closeErr
}

func killAndQuietUID(uid uint32, procRoot string) error {
	if uid == 0 {
		return errors.New("refusing to reap uid 0")
	}
	uidTag := fmt.Sprintf("\nUid:\t%d\t", uid)
	for tries := 0; tries < 40; tries++ {
		entries, err := os.ReadDir(procRoot)
		if err != nil {
			return err
		}
		active := false
		for _, entry := range entries {
			name := entry.Name()
			if len(name) == 0 || name[0] < '0' || name[0] > '9' {
				continue
			}
			data, err := os.ReadFile(filepath.Join(procRoot, name, "status"))
			if os.IsNotExist(err) {
				continue
			}
			if err != nil {
				return err
			}
			status := "\n" + string(data)
			if strings.Contains(status, uidTag) && !strings.Contains(status, "\nState:\tZ") {
				active = true
				if pid, err := strconv.Atoi(name); err == nil && pid > 1 {
					_ = syscall.Kill(pid, syscall.SIGKILL)
				}
			}
		}
		if !active {
			return nil
		}
		time.Sleep(50 * time.Millisecond)
	}
	return fmt.Errorf("lingering processes for uid %d", uid)
}

type swayNode struct {
	PID      int        `json:"pid"`
	Shell    string     `json:"shell"`
	Nodes    []swayNode `json:"nodes"`
	Floating []swayNode `json:"floating_nodes"`
}

func (n swayNode) findMappedPID() int {
	if n.PID > 0 && n.Shell == "xdg_shell" {
		return n.PID
	}
	for _, child := range n.Nodes {
		if pid := child.findMappedPID(); pid > 0 {
			return pid
		}
	}
	for _, child := range n.Floating {
		if pid := child.findMappedPID(); pid > 0 {
			return pid
		}
	}
	return 0
}

func fetchSwayTree(sock string) (swayNode, error) {
	deadline := time.Now().Add(2 * time.Second)
	d := net.Dialer{Deadline: deadline}
	c, err := d.Dial("unix", sock)
	if err != nil {
		return swayNode{}, err
	}
	defer c.Close()
	_ = c.SetDeadline(deadline)
	var hdr [14]byte
	copy(hdr[:], "i3-ipc")
	binary.NativeEndian.PutUint32(hdr[10:], 4) // GET_TREE
	if _, err := c.Write(hdr[:]); err != nil {
		return swayNode{}, err
	}
	if _, err := io.ReadFull(c, hdr[:]); err != nil {
		return swayNode{}, err
	}
	n := binary.NativeEndian.Uint32(hdr[6:])
	if string(hdr[:6]) != "i3-ipc" || binary.NativeEndian.Uint32(hdr[10:]) != 4 || n == 0 || n > 1<<20 {
		return swayNode{}, errors.New("invalid sway GET_TREE reply")
	}
	buf := make([]byte, n)
	if _, err := io.ReadFull(c, buf); err != nil {
		return swayNode{}, err
	}
	var tree swayNode
	if err := json.Unmarshal(buf, &tree); err != nil {
		return swayNode{}, err
	}
	return tree, nil
}

func verifyProcExe(procRoot string, pid int, wantExe string, uid uint32) error {
	status, err := os.ReadFile(filepath.Join(procRoot, strconv.Itoa(pid), "status"))
	if err != nil {
		return err
	}
	if !strings.Contains("\n"+string(status), fmt.Sprintf("\nUid:\t%d\t", uid)) {
		return fmt.Errorf("pid %d does not belong to uid %d", pid, uid)
	}
	exe, err := os.Readlink(filepath.Join(procRoot, strconv.Itoa(pid), "exe"))
	if err != nil {
		return err
	}
	wantResolved, rerr := filepath.EvalSymlinks(wantExe)
	if exe != wantExe && (rerr != nil || exe != wantResolved) {
		return fmt.Errorf("unexpected executable %q (want %q)", exe, wantExe)
	}
	return nil
}

func verifyFlatpakProc(procRoot string, pid int, flatpakID string, uid uint32) error {
	status, err := os.ReadFile(filepath.Join(procRoot, strconv.Itoa(pid), "status"))
	if err != nil {
		return err
	}
	if !strings.Contains("\n"+string(status), fmt.Sprintf("\nUid:\t%d\t", uid)) {
		return fmt.Errorf("pid %d does not belong to uid %d", pid, uid)
	}
	exe, err := os.Readlink(filepath.Join(procRoot, strconv.Itoa(pid), "exe"))
	if err != nil {
		return err
	}
	if exe == "" {
		return fmt.Errorf("empty exe link for pid %d", pid)
	}
	infoBytes, err := os.ReadFile(filepath.Join(procRoot, strconv.Itoa(pid), "root", ".flatpak-info"))
	if err != nil {
		return fmt.Errorf("verify flatpak info: %w", err)
	}
	wantLine := "name=" + flatpakID
	for _, line := range strings.Split(string(infoBytes), "\n") {
		if strings.TrimSpace(line) == wantLine {
			return nil
		}
	}
	return fmt.Errorf("pid %d flatpak info does not match %q", pid, flatpakID)
}

func verifySessionProc(procRoot string, pid int, spec ManifestApp, uid uint32) error {
	if spec.FlatpakID != "" {
		return verifyFlatpakProc(procRoot, pid, spec.FlatpakID, uid)
	}
	return verifyProcExe(procRoot, pid, spec.Executable, uid)
}

func lchownTree(root string, uid, gid int) error {
	return filepath.Walk(root, func(p string, _ os.FileInfo, err error) error {
		if err != nil {
			return err
		}
		return os.Lchown(p, uid, gid)
	})
}

func appendAudioEnv(env []string, audioDir string) []string {
	if audioDir == "" {
		return env
	}
	if info, err := os.Stat(filepath.Join(audioDir, "pulse-native")); err == nil && (info.Mode()&os.ModeSocket != 0) {
		env = append(env, "PULSE_SERVER=unix:"+filepath.Join(audioDir, "pulse-native"))
	}
	if info, err := os.Stat(filepath.Join(audioDir, "pipewire-0")); err == nil && (info.Mode()&os.ModeSocket != 0) {
		env = append(env, "PIPEWIRE_RUNTIME_DIR="+audioDir, "PIPEWIRE_REMOTE=pipewire-0")
	}
	return env
}

func wayvncMaxFPS() int {
	raw := strings.TrimSpace(os.Getenv("UC_MAX_FPS"))
	if raw == "" {
		return 30
	}
	v, err := strconv.Atoi(raw)
	if err != nil {
		return 30
	}
	if v < 1 {
		return 1
	}
	if v > 60 {
		return 60
	}
	return v
}

// WayvncArgs builds the private wayvnc argv with explicit output and frame-rate cap.
func WayvncArgs(wayvncCtl, wayvncSock string, maxFPS int) []string {
	if maxFPS < 1 {
		maxFPS = 1
	} else if maxFPS > 60 {
		maxFPS = 60
	}
	return []string{
		"--output=HEADLESS-1",
		fmt.Sprintf("--max-fps=%d", maxFPS),
		"--render-cursor",
		"--unix-socket",
		"-S", wayvncCtl,
		wayvncSock,
	}
}

func buildAppCommand(spec ManifestApp, homeDir string) (string, []string) {
	if spec.FlatpakID != "" {
		return "/usr/bin/flatpak", []string{"run", "--branch=stable", "--", spec.FlatpakID}
	}
	args := ExpandAppArgs(spec.Args, homeDir)
	base := filepath.Base(spec.Executable)
	if base == "firefox-esr" || base == "firefox" {
		filtered := make([]string, 0, len(args))
		for _, a := range args {
			if a == "-no-remote" || a == "--no-remote" {
				continue
			}
			filtered = append(filtered, a)
		}
		args = filtered
	}
	return spec.Executable, args
}

func buildSessionArgs(spec ManifestApp, homeDir string) []string {
	bin, args := buildAppCommand(spec, homeDir)
	return append([]string{"--", bin}, args...)
}

func (ls *linuxStarter) Start(
	ctx context.Context,
	channelID uint16,
	epoch uint32,
	appID string,
	spec ManifestApp,
	width, height uint16,
	emitRFB func([]byte) error,
) (int, Session, error) {
	return ls.startSession(ctx, channelID, epoch, appID, spec, width, height, emitRFB, false)
}

func (ls *linuxStarter) StartPreframed(
	ctx context.Context,
	channelID uint16,
	epoch uint32,
	appID string,
	spec ManifestApp,
	width, height uint16,
	emitRFBPreframed func([]byte) error,
) (int, Session, error) {
	return ls.startSession(ctx, channelID, epoch, appID, spec, width, height, emitRFBPreframed, true)
}

func (ls *linuxStarter) startSession(
	ctx context.Context,
	channelID uint16,
	epoch uint32,
	appID string,
	spec ManifestApp,
	width, height uint16,
	emitRFB func([]byte) error,
	preframed bool,
) (int, Session, error) {
	if os.Geteuid() != 0 {
		return 0, nil, errors.New("uc-mux must run as root to isolate per-session UIDs")
	}
	uid := uint32(2000 + channelID)
	gid := uid
	if err := killAndQuietUID(uid, ls.procRoot); err != nil {
		return 0, nil, err
	}
	if err := os.MkdirAll(ls.sessRoot, 0755); err != nil {
		return 0, nil, err
	}
	_ = os.Chmod(ls.sessRoot, 0755)
	sessDir := filepath.Join(ls.sessRoot, fmt.Sprintf("%d-%d", channelID, epoch))
	_ = os.RemoveAll(sessDir)
	runDir := filepath.Join(sessDir, "run")
	tmpDir := filepath.Join(sessDir, "tmp")
	ephemeralDirs := []string{sessDir, runDir, tmpDir}
	var homeDir string
	if ls.homesRoot != "" {
		if err := os.MkdirAll(ls.homesRoot, 0755); err != nil {
			return 0, nil, err
		}
		_ = os.Chmod(ls.homesRoot, 0755)
		homeDir = filepath.Join(ls.homesRoot, appID)
		if info, err := os.Lstat(homeDir); err == nil {
			if !info.IsDir() || info.Mode()&os.ModeSymlink != 0 {
				return 0, nil, errors.New("home directory cannot be a symlink or non-directory")
			}
		} else if !os.IsNotExist(err) {
			return 0, nil, err
		}
		if err := os.MkdirAll(homeDir, 0700); err != nil {
			return 0, nil, err
		}
		if err := lchownTree(homeDir, int(uid), int(gid)); err != nil {
			return 0, nil, err
		}
	} else {
		homeDir = filepath.Join(sessDir, "home")
		ephemeralDirs = append(ephemeralDirs, homeDir)
	}
	for _, d := range ephemeralDirs {
		if err := os.MkdirAll(d, 0700); err != nil {
			_ = os.RemoveAll(sessDir)
			return 0, nil, err
		}
		if err := os.Chown(d, int(uid), int(gid)); err != nil {
			_ = os.RemoveAll(sessDir)
			return 0, nil, err
		}
	}
	if err := PrepareSessionProfile(appID, homeDir, int(uid), int(gid)); err != nil {
		_ = os.RemoveAll(sessDir)
		return 0, nil, err
	}
	swayConf := filepath.Join(runDir, "sway.conf")
	if err := os.WriteFile(swayConf, []byte(RenderSwayConfig(width, height)), 0600); err != nil {
		_ = os.RemoveAll(sessDir)
		return 0, nil, err
	}
	_ = os.Chown(swayConf, int(uid), int(gid))

	env := []string{
		"PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin",
		fmt.Sprintf("USER=ucsess%d", channelID),
		"HOME=" + homeDir,
		"PWD=" + homeDir,
		"XDG_RUNTIME_DIR=" + runDir,
		"TMPDIR=" + tmpDir,
		"XDG_CONFIG_HOME=" + filepath.Join(homeDir, ".config"),
		"XDG_DATA_HOME=" + filepath.Join(homeDir, ".local/share"),
		"XDG_CACHE_HOME=" + filepath.Join(homeDir, ".cache"),
		"XDG_STATE_HOME=" + filepath.Join(homeDir, ".local/state"),
		"GSETTINGS_BACKEND=memory",
		"GDK_BACKEND=wayland",
		"NO_AT_BRIDGE=1",
		"GTK_THEME=Adwaita",
		"MOZ_ENABLE_WAYLAND=1",
		"WLR_BACKENDS=headless",
		"WLR_RENDERER=pixman",
		"WLR_LIBINPUT_NO_DEVICES=1",
		"FREETYPE_PROPERTIES=truetype:interpreter-version=35",
	}
	env = appendAudioEnv(env, ls.audioDir)

	sess := &linuxSession{
		uid:      uid,
		gid:      gid,
		appID:    appID,
		homeDir:  homeDir,
		spec:     spec,
		sessDir:  sessDir,
		procRoot: ls.procRoot,
		doneCh:   make(chan error, 1),
	}
	cleanupEarly := func() error {
		if sess.pgid > 0 {
			_ = syscall.Kill(-sess.pgid, syscall.SIGKILL)
		}
		var cleanErr error
		for _, ch := range sess.cmdDone {
			select {
			case <-ch:
			case <-time.After(2 * time.Second):
				if cleanErr == nil {
					cleanErr = errors.New("timed out waiting for early session process exit")
				}
			}
		}
		if qerr := killAndQuietUID(uid, ls.procRoot); qerr != nil {
			cleanErr = qerr
		}
		if rerr := os.RemoveAll(sessDir); rerr != nil && cleanErr == nil {
			cleanErr = rerr
		}
		return cleanErr
	}
	failStart := func(err error) error {
		if cerr := cleanupEarly(); cerr != nil {
			return fmt.Errorf("%w: %v (%v)", ErrChannelQuarantined, err, cerr)
		}
		return err
	}

	startCmd := func(pgid int, bin string, args ...string) (*exec.Cmd, chan struct{}, *error, error) {
		cmd := exec.Command(bin, args...)
		cmd.Dir = homeDir
		cmd.Env = env
		cmd.SysProcAttr = &syscall.SysProcAttr{
			Setpgid:    true,
			Pgid:       pgid,
			Credential: &syscall.Credential{Uid: uid, Gid: gid},
		}
		cmd.Stderr = os.Stderr
		if err := cmd.Start(); err != nil {
			return nil, nil, nil, err
		}
		done := make(chan struct{})
		var waitErr error
		go func() {
			waitErr = cmd.Wait()
			close(done)
		}()
		sess.cmdDone = append(sess.cmdDone, done)
		return cmd, done, &waitErr, nil
	}

	swayCmd, swayDone, swayErr, err := startCmd(0, "sway", "-c", swayConf)
	if err != nil {
		return 0, nil, failStart(err)
	}
	sess.pgid = swayCmd.Process.Pid

	var swaySock, waylandDisp string
	for i := 0; i < 100; i++ {
		if ctx.Err() != nil {
			return 0, nil, failStart(ctx.Err())
		}
		select {
		case <-swayDone:
			return 0, nil, failStart(errors.New("sway exited early"))
		default:
		}
		ipc, _ := filepath.Glob(filepath.Join(runDir, "sway-ipc.*.sock"))
		disp, _ := filepath.Glob(filepath.Join(runDir, "wayland-?"))
		if len(ipc) == 1 && len(disp) == 1 {
			swaySock = ipc[0]
			waylandDisp = filepath.Base(disp[0])
			break
		}
		time.Sleep(50 * time.Millisecond)
	}
	if swaySock == "" {
		return 0, nil, failStart(errors.New("timed out waiting for sway sockets"))
	}
	const defaultVirtioICD = "/usr/share/vulkan/icd.d/virtio_icd.json"
	venusReady := DetectVenusRenderNode("/dev/dri/renderD128", defaultVirtioICD)
	enableZink := os.Getenv("UC_ENABLE_ZINK") == "1"
	env = append(env, "SWAYSOCK="+swaySock, "WAYLAND_DISPLAY="+waylandDisp)
	sess.env = BuildAppEnv(env, venusReady, enableZink, defaultVirtioICD)

	wayvncSock := filepath.Join(runDir, "wayvnc.sock")
	wayvncCtl := filepath.Join(runDir, "wayvncctl")
	wayvncCmd, wayvncDone, wayvncErr, err := startCmd(
		sess.pgid,
		"wayvnc",
		WayvncArgs(wayvncCtl, wayvncSock, wayvncMaxFPS())...,
	)
	if err != nil {
		return 0, nil, failStart(err)
	}
	sess.wayvncPID = wayvncCmd.Process.Pid

	var rfbConn net.Conn
	for i := 0; i < 100; i++ {
		if ctx.Err() != nil {
			return 0, nil, failStart(ctx.Err())
		}
		select {
		case <-swayDone:
			return 0, nil, failStart(errors.New("sway exited during wayvnc startup"))
		case <-wayvncDone:
			return 0, nil, failStart(errors.New("wayvnc exited early"))
		default:
		}
		if info, err := os.Lstat(wayvncSock); err == nil && (info.Mode()&os.ModeSymlink == 0) && (info.Mode()&os.ModeSocket != 0) {
			if conn, err := net.DialTimeout("unix", wayvncSock, time.Second); err == nil {
				rfbConn = conn
				break
			}
		}
		time.Sleep(50 * time.Millisecond)
	}
	if rfbConn == nil {
		return 0, nil, failStart(errors.New("timed out waiting for wayvnc socket"))
	}
	sess.rfbConn = rfbConn

	const dbusDaemonBin = "/usr/bin/dbus-daemon"
	var appCmd *exec.Cmd
	if st, serr := os.Stat(dbusDaemonBin); serr == nil && !st.IsDir() && st.Mode()&0o111 != 0 {
		busPath := filepath.Join(runDir, "bus")
		_, busDone, _, berr := startCmd(
			sess.pgid,
			dbusDaemonBin,
			"--session",
			"--nopidfile",
			"--nosyslog",
			"--address=unix:path="+busPath,
		)
		if berr != nil {
			_ = rfbConn.Close()
			return 0, nil, failStart(berr)
		}
		busReady := false
		for i := 0; i < 80; i++ {
			if ctx.Err() != nil {
				_ = rfbConn.Close()
				return 0, nil, failStart(ctx.Err())
			}
			select {
			case <-busDone:
				_ = rfbConn.Close()
				return 0, nil, failStart(errors.New("dbus-daemon exited early"))
			default:
			}
			if info, berr := os.Lstat(busPath); berr == nil && (info.Mode()&os.ModeSymlink == 0) && (info.Mode()&os.ModeSocket != 0) {
				busReady = true
				break
			}
			time.Sleep(25 * time.Millisecond)
		}
		if !busReady {
			_ = rfbConn.Close()
			return 0, nil, failStart(errors.New("timed out waiting for session dbus socket"))
		}
		// Keep both the main app and detached HandleAction launches on this session bus.
		sess.env = append(sess.env, "DBUS_SESSION_BUS_ADDRESS=unix:path="+busPath)
		appBin, appExecArgs := buildAppCommand(spec, homeDir)
		appCmd = exec.Command(appBin, appExecArgs...)
	} else {
		appArgs := buildSessionArgs(spec, homeDir)
		appCmd = exec.Command("/usr/bin/dbus-run-session", appArgs...)
	}
	appCmd.Dir = homeDir
	appCmd.Env = sess.env
	appCmd.SysProcAttr = &syscall.SysProcAttr{
		Setpgid:    true,
		Pgid:       sess.pgid,
		Credential: &syscall.Credential{Uid: uid, Gid: gid},
	}
	appCmd.Stderr = os.Stderr
	if err := appCmd.Start(); err != nil {
		_ = rfbConn.Close()
		return 0, nil, failStart(err)
	}
	appDone := make(chan struct{})
	var appWaitErr error
	appErr := &appWaitErr
	go func() {
		appWaitErr = appCmd.Wait()
		close(appDone)
	}()
	sess.cmdDone = append(sess.cmdDone, appDone)

	var mappedPID int
	for i := 0; i < 400; i++ {
		if ctx.Err() != nil {
			_ = rfbConn.Close()
			return 0, nil, failStart(ctx.Err())
		}
		select {
		case <-swayDone:
			_ = rfbConn.Close()
			return 0, nil, failStart(errors.New("sway exited before app mapped"))
		case <-wayvncDone:
			_ = rfbConn.Close()
			return 0, nil, failStart(errors.New("wayvnc exited before app mapped"))
		case <-appDone:
			_ = rfbConn.Close()
			return 0, nil, failStart(errors.New("app exited before mapping"))
		default:
		}
		if tree, err := fetchSwayTree(swaySock); err == nil {
			if pid := tree.findMappedPID(); pid > 0 {
				mappedPID = pid
				break
			}
		}
		time.Sleep(50 * time.Millisecond)
	}
	if mappedPID <= 0 {
		_ = rfbConn.Close()
		return 0, nil, failStart(errors.New("timed out waiting for application window"))
	}
	if err := verifySessionProc(ls.procRoot, mappedPID, spec, uid); err != nil {
		_ = rfbConn.Close()
		return 0, nil, failStart(err)
	}

	rfbClosed := make(chan struct{})
	sess.readerWG.Add(1)
	go func() {
		defer sess.readerWG.Done()
		buf := make([]byte, MuxHeaderLen+256*1024)
		for {
			n, err := rfbConn.Read(buf[MuxHeaderLen:])
			if n > 0 {
				chunk := buf[MuxHeaderLen : MuxHeaderLen+n]
				if preframed {
					chunk = buf[:MuxHeaderLen+n]
				}
				if werr := emitRFB(chunk); werr != nil {
					break
				}
			}
			if err != nil {
				break
			}
		}
		close(rfbClosed)
	}()

	go func() {
		var outcome error
		select {
		case <-appDone:
			if *appErr == nil {
				outcome = ErrAppExitOK
			} else {
				outcome = fmt.Errorf("app exited: %w", *appErr)
			}
		case <-swayDone:
			outcome = fmt.Errorf("sway exited: %v", *swayErr)
		case <-wayvncDone:
			outcome = fmt.Errorf("wayvnc exited: %v", *wayvncErr)
		case <-rfbClosed:
			select {
			case <-appDone:
				if *appErr == nil {
					outcome = ErrAppExitOK
				} else {
					outcome = fmt.Errorf("app exited: %w", *appErr)
				}
			case <-time.After(150 * time.Millisecond):
				outcome = errors.New("rfb stream closed")
			}
		case <-ctx.Done():
			outcome = ctx.Err()
		}
		select {
		case sess.doneCh <- outcome:
		default:
		}
	}()

	return mappedPID, sess, nil
}

func main() {
	portPath := flag.String("port", "/run/uc-mux", "virtio-serial mux device path")
	manifestPath := flag.String("manifest", "/tmp/manifest", "host-approved JSON manifest path")
	sessRoot := flag.String("sess-root", "/run/uc-sess", "session runtime root directory")
	homesRoot := flag.String("homes-root", "", "optional persistent per-app home directory root")
	audioDir := flag.String("audio-dir", "/run/unclassic-audio", "shared PipeWire/PulseAudio socket directory")
	flag.Parse()

	manifest, err := LoadManifest(*manifestPath)
	if err != nil {
		fmt.Fprintf(os.Stderr, "uc-mux manifest error: %v\n", err)
		os.Exit(1)
	}
	bootID, err := os.ReadFile("/proc/sys/kernel/random/boot_id")
	if err != nil {
		fmt.Fprintf(os.Stderr, "uc-mux boot_id error: %v\n", err)
		os.Exit(1)
	}
	port, err := os.OpenFile(*portPath, os.O_RDWR, 0)
	if err != nil {
		fmt.Fprintf(os.Stderr, "uc-mux open port error: %v\n", err)
		os.Exit(1)
	}
	defer port.Close()

	ctx, stop := signal.NotifyContext(context.Background(), syscall.SIGTERM, syscall.SIGINT, syscall.SIGHUP)
	defer stop()
	go func() {
		<-ctx.Done()
		_ = port.Close()
	}()

	sup := NewSupervisor(port, manifest, &linuxStarter{
		sessRoot:  *sessRoot,
		procRoot:  "/proc",
		homesRoot: *homesRoot,
		audioDir:  *audioDir,
	})
	sup.SetManifestPath(*manifestPath)
	if err := sup.SendHello(os.Geteuid(), os.Getpid(), string(bootID)); err != nil {
		fmt.Fprintf(os.Stderr, "uc-mux hello error: %v\n", err)
		os.Exit(1)
	}
	if err := sup.Run(ctx); err != nil && !errors.Is(err, context.Canceled) {
		fmt.Fprintf(os.Stderr, "uc-mux exited: %v\n", err)
		os.Exit(1)
	}
}
