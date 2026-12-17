package main

import (
	"context"
	"encoding/binary"
	"errors"
	"flag"
	"fmt"
	"io"
	"os"
	"os/signal"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
	"syscall"
	"time"
)

const (
	channelSendQueueLen     = 256
	defaultSendGraceTimeout = 2 * time.Second
)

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
	port             io.ReadWriteCloser
	manifest         Manifest
	manifestPath     string
	starter          SessionStarter
	sendGraceTimeout time.Duration
	sendQueueLen     int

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
		port:             port,
		manifest:         manifest,
		starter:          starter,
		sendGraceTimeout: defaultSendGraceTimeout,
		sendQueueLen:     channelSendQueueLen,
		channels:         make(map[uint16]*channelState),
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
				grace := s.sendGraceTimeout
				if grace <= 0 {
					grace = defaultSendGraceTimeout
				}
				timer := time.NewTimer(grace)
				select {
				case <-ctx.Done():
					timer.Stop()
				case <-sendStop:
					timer.Stop()
				case sendCh <- cp:
					timer.Stop()
				case <-timer.C:
					go s.handleClose(f.ChannelID, f.Epoch)
				}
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
	qlen := s.sendQueueLen
	if qlen <= 0 {
		qlen = channelSendQueueLen
	}
	st.activeEpoch = epoch
	st.starting = true
	st.closing = false
	st.cancel = cancel
	st.sendCh = make(chan []byte, qlen)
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
