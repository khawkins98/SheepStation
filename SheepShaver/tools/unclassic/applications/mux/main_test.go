package main

import (
	"bytes"
	"context"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"net"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"testing"
	"time"
)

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

type fakeSession struct {
	mu          sync.Mutex
	received    [][]byte
	closed      bool
	doneCh      chan error
	emitRFB     func([]byte) error
	onClose     func()
	closeErr    error
	sendErr     error
	blockSendCh chan struct{}
}

func newFakeSession(emit func([]byte) error) *fakeSession {
	return &fakeSession{
		doneCh:  make(chan error, 1),
		emitRFB: emit,
	}
}

func (f *fakeSession) SendRFB(data []byte) error {
	f.mu.Lock()
	block := f.blockSendCh
	sendErr := f.sendErr
	closed := f.closed
	f.mu.Unlock()
	if block != nil {
		<-block
	}
	f.mu.Lock()
	defer f.mu.Unlock()
	if f.closed || closed {
		return io.ErrClosedPipe
	}
	if sendErr != nil {
		return sendErr
	}
	cp := make([]byte, len(data))
	copy(cp, data)
	f.received = append(f.received, cp)
	return nil
}

func (f *fakeSession) Close() error {
	f.mu.Lock()
	already := f.closed
	f.closed = true
	cb := f.onClose
	cerr := f.closeErr
	block := f.blockSendCh
	f.blockSendCh = nil
	f.mu.Unlock()
	if !already {
		if block != nil {
			close(block)
		}
		if cb != nil {
			cb()
		}
		select {
		case f.doneCh <- cerr:
		default:
		}
	}
	return cerr
}

func (f *fakeSession) Done() <-chan error {
	return f.doneCh
}

type fakeStarter struct {
	mu       sync.Mutex
	nextPID  int
	sessions map[uint32]*fakeSession
	started  []string
}

func (s *fakeStarter) Start(
	ctx context.Context,
	ch uint16,
	epoch uint32,
	appID string,
	spec ManifestApp,
	w, h uint16,
	emitRFB func([]byte) error,
) (int, Session, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.nextPID++
	pid := 1000 + s.nextPID
	sess := newFakeSession(emitRFB)
	if s.sessions == nil {
		s.sessions = make(map[uint32]*fakeSession)
	}
	s.sessions[epoch] = sess
	s.started = append(s.started, appID)
	return pid, sess, nil
}

func TestOpenPayloadAndManifest(t *testing.T) {
	app, w, h, err := ParseOpenPayload([]byte("geany\x00800x600"))
	if err != nil || app != "geany" || w != 800 || h != 600 {
		t.Fatalf("unexpected parse: app=%q w=%d h=%d err=%v", app, w, h, err)
	}
	for _, bad := range [][]byte{
		[]byte("geany"),
		[]byte("\x00800x600"),
		[]byte("../evil\x00800x600"),
		[]byte("geany\x0032x600"),
		[]byte("geany\x005000x600"),
		[]byte("geany\x00800x"),
	} {
		if _, _, _, err := ParseOpenPayload(bad); err == nil {
			t.Fatalf("expected error for %q", bad)
		}
	}

	m, err := ParseManifest([]byte(`{"apps":{"firefox":{"executable":"/usr/lib/firefox/firefox"},"geany":{"executable":"/usr/bin/geany","args":["--new-instance"]}}}`))
	if err != nil || len(m.Apps) != 2 {
		t.Fatalf("manifest parse failed: %v", err)
	}
	if _, err := ParseManifest([]byte(`{"apps":{"bad":{"executable":"/tmp/evil"}}}`)); err == nil {
		t.Fatal("expected rejection of /tmp executable")
	}

	cfg := RenderSwayConfig(1024, 768)
	for _, want := range []string{"xwayland disable", "output HEADLESS-1 mode 1024x768", "default_border none"} {
		if !bytes.Contains([]byte(cfg), []byte(want)) {
			t.Fatalf("missing %q in sway config: %s", want, cfg)
		}
	}
}

func TestMuxFrameRejectsOversize(t *testing.T) {
	var buf bytes.Buffer
	err := WriteMuxFrame(&buf, MuxFrame{
		ChannelID: 1,
		Epoch:     1,
		Flags:     FlagData,
		Payload:   make([]byte, MuxMaxPayload+1),
	})
	if err == nil {
		t.Fatal("expected oversize error")
	}
}

func TestSupervisorLifecycleAndEpochIsolation(t *testing.T) {
	hostConn, linuxConn := net.Pipe()
	defer hostConn.Close()
	defer linuxConn.Close()

	manifest, err := ParseManifest([]byte(`{
		"apps": {
			"firefox": {"executable": "/usr/lib/firefox/firefox"},
			"geany": {"executable": "/usr/bin/geany", "args": ["--new-instance"]}
		}
	}`))
	if err != nil {
		t.Fatal(err)
	}

	starter := &fakeStarter{}
	sup := NewSupervisor(linuxConn, manifest, starter)
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()

	done := make(chan error, 1)
	go func() {
		if err := sup.SendHello(0, 42, "11111111-2222-3333-4444-555555555555"); err != nil {
			done <- err
			return
		}
		done <- sup.Run(ctx)
	}()

	_ = hostConn.SetReadDeadline(time.Now().Add(3 * time.Second))
	hello, err := ReadMuxFrame(hostConn)
	if err != nil {
		t.Fatal(err)
	}
	if hello.ChannelID != 0 || hello.Flags != FlagHello || string(hello.Payload) != "0 42 11111111-2222-3333-4444-555555555555" {
		t.Fatalf("unexpected hello: %+v (%q)", hello, hello.Payload)
	}

	// Unknown manifest app must return FlagError without launching.
	if err := WriteMuxFrame(hostConn, MuxFrame{
		ChannelID: 1, Epoch: 1, Flags: FlagOpen, Payload: []byte("xterm\x00512x384"),
	}); err != nil {
		t.Fatal(err)
	}
	errFrame, err := ReadMuxFrame(hostConn)
	if err != nil {
		t.Fatal(err)
	}
	if errFrame.ChannelID != 1 || errFrame.Epoch != 1 || errFrame.Flags != FlagError {
		t.Fatalf("expected error frame, got %+v", errFrame)
	}
	ackErrFrame, err := ReadMuxFrame(hostConn)
	if err != nil || ackErrFrame.ChannelID != 1 || ackErrFrame.Epoch != 1 || ackErrFrame.Flags != FlagResetAck {
		t.Fatalf("expected FlagResetAck after error frame, got %+v err=%v", ackErrFrame, err)
	}

	// Open firefox (ch=1, epoch=2) and geany (ch=2, epoch=3) concurrently.
	if err := WriteMuxFrame(hostConn, MuxFrame{
		ChannelID: 1, Epoch: 2, Flags: FlagOpen, Payload: []byte("firefox\x00800x600"),
	}); err != nil {
		t.Fatal(err)
	}
	r1, err := ReadMuxFrame(hostConn)
	if err != nil || r1.ChannelID != 1 || r1.Epoch != 2 || r1.Flags != FlagReady {
		t.Fatalf("expected ch1 READY, got %+v err=%v", r1, err)
	}

	if err := WriteMuxFrame(hostConn, MuxFrame{
		ChannelID: 2, Epoch: 3, Flags: FlagOpen, Payload: []byte("geany\x00640x480"),
	}); err != nil {
		t.Fatal(err)
	}
	r2, err := ReadMuxFrame(hostConn)
	if err != nil || r2.ChannelID != 2 || r2.Epoch != 3 || r2.Flags != FlagReady {
		t.Fatalf("expected ch2 READY, got %+v err=%v", r2, err)
	}

	// Stale epoch on channel 1 must be ignored; current epoch delivered.
	if err := WriteMuxFrame(hostConn, MuxFrame{
		ChannelID: 1, Epoch: 1, Flags: FlagData, Payload: []byte("stale"),
	}); err != nil {
		t.Fatal(err)
	}
	if err := WriteMuxFrame(hostConn, MuxFrame{
		ChannelID: 1, Epoch: 2, Flags: FlagData, Payload: []byte("RFB 003.008\n"),
	}); err != nil {
		t.Fatal(err)
	}

	// Simulate RFB bytes from ch1, then crash ch1 mid-stream.
	starter.mu.Lock()
	s1 := starter.sessions[2]
	starter.mu.Unlock()
	emitErr := make(chan error, 1)
	go func() {
		emitErr <- s1.emitRFB([]byte("chunk1"))
	}()
	d1, err := ReadMuxFrame(hostConn)
	if err != nil || d1.ChannelID != 1 || d1.Epoch != 2 || d1.Flags != FlagData || string(d1.Payload) != "chunk1" {
		t.Fatalf("unexpected data frame: %+v err=%v", d1, err)
	}
	if err := <-emitErr; err != nil {
		t.Fatal(err)
	}

	// Crash ch1: must emit FlagClose then FlagResetAck, and drop late emitRFB.
	s1.doneCh <- errors.New("wayvnc crashed")
	c1, err := ReadMuxFrame(hostConn)
	if err != nil || c1.ChannelID != 1 || c1.Epoch != 2 || c1.Flags != FlagClose ||
		len(c1.Payload) != 4 || binary.BigEndian.Uint32(c1.Payload) != 2 {
		t.Fatalf("expected CLOSE(reason=2) on crash, got %+v err=%v", c1, err)
	}
	ack1, err := ReadMuxFrame(hostConn)
	if err != nil || ack1.ChannelID != 1 || ack1.Epoch != 2 || ack1.Flags != FlagResetAck {
		t.Fatalf("expected RESET_ACK on crash, got %+v err=%v", ack1, err)
	}
	if err := s1.emitRFB([]byte("bleed")); err == nil {
		t.Fatal("expected late emitRFB after retirement to fail")
	}

	// Reuse ch1 with epoch=4 while ch2 remains intact.
	if err := WriteMuxFrame(hostConn, MuxFrame{
		ChannelID: 1, Epoch: 4, Flags: FlagOpen, Payload: []byte("firefox\x00800x600"),
	}); err != nil {
		t.Fatal(err)
	}
	r1b, err := ReadMuxFrame(hostConn)
	if err != nil || r1b.ChannelID != 1 || r1b.Epoch != 4 || r1b.Flags != FlagReady {
		t.Fatalf("expected ch1 epoch 4 READY, got %+v err=%v", r1b, err)
	}

	// Host-initiated CLOSE on ch2 must emit RESET_ACK.
	if err := WriteMuxFrame(hostConn, MuxFrame{
		ChannelID: 2, Epoch: 3, Flags: FlagClose,
	}); err != nil {
		t.Fatal(err)
	}
	ack2, err := ReadMuxFrame(hostConn)
	if err != nil || ack2.ChannelID != 2 || ack2.Epoch != 3 || ack2.Flags != FlagResetAck {
		t.Fatalf("expected RESET_ACK on host close, got %+v err=%v", ack2, err)
	}

	// Verify s1 only saw current-epoch data, never "stale".
	s1.mu.Lock()
	if len(s1.received) != 1 || string(s1.received[0]) != "RFB 003.008\n" {
		t.Fatalf("unexpected s1 received data: %v", s1.received)
	}
	s1.mu.Unlock()

	cancel()
	hostConn.Close()
	if err := <-done; err != nil && !errors.Is(err, context.Canceled) {
		t.Fatalf("supervisor exited with error: %v", err)
	}
}

func TestVerifyProcExeAndQuietUID(t *testing.T) {
	tmp := t.TempDir()
	pidDir := filepath.Join(tmp, "123")
	if err := os.MkdirAll(pidDir, 0755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(pidDir, "status"), []byte("Name:\tgeany\nState:\tZ (zombie)\nUid:\t2001\t2001\t2001\t2001\n"), 0644); err != nil {
		t.Fatal(err)
	}
	if err := os.Symlink("/usr/bin/geany", filepath.Join(pidDir, "exe")); err != nil {
		t.Fatal(err)
	}
	if err := verifyProcExe(tmp, 123, "/usr/bin/geany", 2001); err != nil {
		t.Fatalf("expected exe check to pass: %v", err)
	}
	if err := verifyProcExe(tmp, 123, "/usr/bin/mousepad", 2001); err == nil {
		t.Fatal("expected exe mismatch error")
	}
	if err := verifyProcExe(tmp, 123, "/usr/bin/geany", 2002); err == nil {
		t.Fatal("expected uid mismatch error")
	}
	// Zombie processes do not block quietUID.
	if err := killAndQuietUID(2001, tmp); err != nil {
		t.Fatalf("expected quietUID to ignore zombie: %v", err)
	}
}

func TestLateCloseAfterCrashDoesNotBrickChannel(t *testing.T) {
	hostConn, muxConn := net.Pipe()
	defer hostConn.Close()
	defer muxConn.Close()

	starter := &fakeStarter{}
	manifest, err := ParseManifest([]byte(`{
		"apps": {
			"firefox": {"executable": "/usr/bin/firefox"}
		}
	}`))
	if err != nil {
		t.Fatal(err)
	}
	sup := NewSupervisor(muxConn, manifest, starter)
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()

	done := make(chan error, 1)
	go func() {
		if err := sup.SendHello(0, 7, "11111111-2222-3333-4444-555555555555"); err != nil {
			done <- err
			return
		}
		done <- sup.Run(ctx)
	}()

	hello, err := ReadMuxFrame(hostConn)
	if err != nil || hello.Flags != FlagHello {
		t.Fatalf("expected HELLO, got %+v err=%v", hello, err)
	}

	// 1. Unknown app rejection must emit FlagError + FlagResetAck and keep ch=1 openable.
	if err := WriteMuxFrame(hostConn, MuxFrame{
		ChannelID: 1, Epoch: 1, Flags: FlagOpen, Payload: []byte("missing\x0064x64"),
	}); err != nil {
		t.Fatal(err)
	}
	errF, err := ReadMuxFrame(hostConn)
	if err != nil || errF.ChannelID != 1 || errF.Epoch != 1 || errF.Flags != FlagError {
		t.Fatalf("expected FlagError on unknown app, got %+v err=%v", errF, err)
	}
	ackF, err := ReadMuxFrame(hostConn)
	if err != nil || ackF.ChannelID != 1 || ackF.Epoch != 1 || ackF.Flags != FlagResetAck {
		t.Fatalf("expected FlagResetAck after open error, got %+v err=%v", ackF, err)
	}

	// 2. Open ch=1 epoch=2, crash session, then deliver stale in-flight FlagClose for epoch=2.
	if err := WriteMuxFrame(hostConn, MuxFrame{
		ChannelID: 1, Epoch: 2, Flags: FlagOpen, Payload: []byte("firefox\x0064x64"),
	}); err != nil {
		t.Fatal(err)
	}
	r2, err := ReadMuxFrame(hostConn)
	if err != nil || r2.Flags != FlagReady {
		t.Fatalf("expected READY on epoch 2, got %+v err=%v", r2, err)
	}
	starter.mu.Lock()
	s2 := starter.sessions[2]
	starter.mu.Unlock()
	s2.doneCh <- errors.New("crash")
	c2, err := ReadMuxFrame(hostConn)
	if err != nil || c2.Flags != FlagClose || c2.Epoch != 2 {
		t.Fatalf("expected FlagClose on crash, got %+v err=%v", c2, err)
	}
	ack2, err := ReadMuxFrame(hostConn)
	if err != nil || ack2.Flags != FlagResetAck || ack2.Epoch != 2 {
		t.Fatalf("expected FlagResetAck on crash, got %+v err=%v", ack2, err)
	}

	// Late close for already-retired epoch=2 must be a no-op (not set st.closing).
	if err := WriteMuxFrame(hostConn, MuxFrame{
		ChannelID: 1, Epoch: 2, Flags: FlagClose,
	}); err != nil {
		t.Fatal(err)
	}
	if err := WriteMuxFrame(hostConn, MuxFrame{
		ChannelID: 1, Epoch: 3, Flags: FlagOpen, Payload: []byte("firefox\x0064x64"),
	}); err != nil {
		t.Fatal(err)
	}
	r3, err := ReadMuxFrame(hostConn)
	if err != nil || r3.ChannelID != 1 || r3.Epoch != 3 || r3.Flags != FlagReady {
		t.Fatalf("expected ch1 epoch 3 READY after late close, got %+v err=%v", r3, err)
	}

	cancel()
	hostConn.Close()
	if err := <-done; err != nil && !errors.Is(err, context.Canceled) {
		t.Fatalf("supervisor exited with error: %v", err)
	}
}

type hookStarter struct {
	mu       sync.Mutex
	onStart  func(ctx context.Context, ch uint16, epoch uint32, emit func([]byte) error) (int, Session, error)
	nextPID  int
	sessions map[uint32]*fakeSession
}

func (h *hookStarter) Start(
	ctx context.Context,
	ch uint16,
	epoch uint32,
	appID string,
	spec ManifestApp,
	w, hgt uint16,
	emitRFB func([]byte) error,
) (int, Session, error) {
	if h.onStart != nil {
		return h.onStart(ctx, ch, epoch, emitRFB)
	}
	h.mu.Lock()
	defer h.mu.Unlock()
	h.nextPID++
	sess := newFakeSession(emitRFB)
	if h.sessions == nil {
		h.sessions = make(map[uint32]*fakeSession)
	}
	h.sessions[epoch] = sess
	return 2000 + h.nextPID, sess, nil
}

func TestStartupOrderingQuarantineAndSlowSessionIsolation(t *testing.T) {
	hostConn, muxConn := net.Pipe()
	defer hostConn.Close()
	defer muxConn.Close()

	manifest, err := ParseManifest([]byte(`{
		"apps": {
			"firefox": {"executable": "/usr/bin/firefox"},
			"geany": {"executable": "/usr/bin/geany"}
		}
	}`))
	if err != nil {
		t.Fatal(err)
	}

	startGate := make(chan struct{})
	startedCh1 := make(chan struct{})
	starter := &hookStarter{sessions: make(map[uint32]*fakeSession)}
	starter.onStart = func(ctx context.Context, ch uint16, epoch uint32, emit func([]byte) error) (int, Session, error) {
		if epoch == 1 {
			_ = emit([]byte("RFB 003.008\n"))
			close(startedCh1)
			<-startGate
			if ctx.Err() != nil {
				return 0, nil, ctx.Err()
			}
		}
		sess := newFakeSession(emit)
		if epoch == 1 {
			sess.blockSendCh = make(chan struct{})
			sess.closeErr = errors.New("lingering processes for uid 2001")
		}
		starter.mu.Lock()
		starter.sessions[epoch] = sess
		starter.mu.Unlock()
		return int(3000 + epoch), sess, nil
	}

	sup := NewSupervisor(muxConn, manifest, starter)
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	done := make(chan error, 1)
	go func() {
		done <- sup.Run(ctx)
	}()

	_ = hostConn.SetReadDeadline(time.Now().Add(5 * time.Second))
	if err := WriteMuxFrame(hostConn, MuxFrame{
		ChannelID: 1, Epoch: 1, Flags: FlagOpen, Payload: []byte("firefox\x0064x64"),
	}); err != nil {
		t.Fatal(err)
	}
	<-startedCh1
	if err := WriteMuxFrame(hostConn, MuxFrame{
		ChannelID: 1, Epoch: 2, Flags: FlagOpen, Payload: []byte("firefox\x0064x64"),
	}); err != nil {
		t.Fatal(err)
	}
	busyFrame, err := ReadMuxFrame(hostConn)
	if err != nil || busyFrame.ChannelID != 1 || busyFrame.Epoch != 2 || busyFrame.Flags != (FlagError|FlagResetAck) {
		t.Fatalf("expected FlagError|FlagResetAck for busy epoch 2, got %+v err=%v", busyFrame, err)
	}

	close(startGate)
	r1, err := ReadMuxFrame(hostConn)
	if err != nil || r1.ChannelID != 1 || r1.Epoch != 1 || r1.Flags != FlagReady {
		t.Fatalf("expected READY first, got %+v err=%v", r1, err)
	}
	d1, err := ReadMuxFrame(hostConn)
	if err != nil || d1.ChannelID != 1 || d1.Epoch != 1 || d1.Flags != FlagData || string(d1.Payload) != "RFB 003.008\n" {
		t.Fatalf("expected buffered banner second, got %+v err=%v", d1, err)
	}

	if err := WriteMuxFrame(hostConn, MuxFrame{
		ChannelID: 1, Epoch: 1, Flags: FlagData, Payload: []byte("blocked"),
	}); err != nil {
		t.Fatal(err)
	}
	if err := WriteMuxFrame(hostConn, MuxFrame{
		ChannelID: 2, Epoch: 3, Flags: FlagOpen, Payload: []byte("geany\x0064x64"),
	}); err != nil {
		t.Fatal(err)
	}
	r2, err := ReadMuxFrame(hostConn)
	if err != nil || r2.ChannelID != 2 || r2.Epoch != 3 || r2.Flags != FlagReady {
		t.Fatalf("expected ch2 READY without stall, got %+v err=%v", r2, err)
	}

	if err := WriteMuxFrame(hostConn, MuxFrame{
		ChannelID: 1, Epoch: 1, Flags: FlagClose,
	}); err != nil {
		t.Fatal(err)
	}
	q1, err := ReadMuxFrame(hostConn)
	if err != nil || q1.ChannelID != 1 || q1.Epoch != 1 || q1.Flags != (FlagError|FlagResetAck|FlagQuarantined) {
		t.Fatalf("expected FlagError|FlagResetAck|FlagQuarantined on reap failure, got %+v err=%v", q1, err)
	}
	if err := WriteMuxFrame(hostConn, MuxFrame{
		ChannelID: 1, Epoch: 4, Flags: FlagOpen, Payload: []byte("firefox\x0064x64"),
	}); err != nil {
		t.Fatal(err)
	}
	q2, err := ReadMuxFrame(hostConn)
	if err != nil || q2.ChannelID != 1 || q2.Epoch != 4 || q2.Flags != (FlagError|FlagResetAck|FlagQuarantined) {
		t.Fatalf("expected quarantined ch1 rejection, got %+v err=%v", q2, err)
	}

	cancel()
	hostConn.Close()
	if err := <-done; err != nil && !errors.Is(err, context.Canceled) {
		t.Fatalf("supervisor exited with error: %v", err)
	}
}

type failingWriteConn struct {
	net.Conn
}

func (f failingWriteConn) Write(p []byte) (int, error) {
	return 0, errors.New("broken pipe")
}

func TestCloseDuringStartAndBrokenPortWrite(t *testing.T) {
	hostConn, muxConn := net.Pipe()
	defer hostConn.Close()
	defer muxConn.Close()

	manifest, err := ParseManifest([]byte(`{"apps":{"firefox":{"executable":"/usr/bin/firefox"}}}`))
	if err != nil {
		t.Fatal(err)
	}
	inStart := make(chan struct{})
	starter := &hookStarter{}
	starter.onStart = func(ctx context.Context, ch uint16, epoch uint32, emit func([]byte) error) (int, Session, error) {
		close(inStart)
		<-ctx.Done()
		return 0, nil, ctx.Err()
	}

	sup := NewSupervisor(muxConn, manifest, starter)
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	done := make(chan error, 1)
	go func() { done <- sup.Run(ctx) }()

	_ = hostConn.SetReadDeadline(time.Now().Add(3 * time.Second))
	if err := WriteMuxFrame(hostConn, MuxFrame{
		ChannelID: 1, Epoch: 1, Flags: FlagOpen, Payload: []byte("firefox\x0064x64"),
	}); err != nil {
		t.Fatal(err)
	}
	<-inStart
	if err := WriteMuxFrame(hostConn, MuxFrame{
		ChannelID: 1, Epoch: 1, Flags: FlagClose,
	}); err != nil {
		t.Fatal(err)
	}
	ack, err := ReadMuxFrame(hostConn)
	if err != nil || ack.ChannelID != 1 || ack.Epoch != 1 || ack.Flags != FlagResetAck {
		t.Fatalf("expected FlagResetAck after Close during Start, got %+v err=%v", ack, err)
	}
	cancel()
	hostConn.Close()
	_ = <-done

	hc2, mc2 := net.Pipe()
	defer hc2.Close()
	sup2 := NewSupervisor(failingWriteConn{mc2}, manifest, &fakeStarter{})
	done2 := make(chan error, 1)
	go func() { done2 <- sup2.Run(context.Background()) }()
	_ = WriteMuxFrame(hc2, MuxFrame{
		ChannelID: 1, Epoch: 1, Flags: FlagOpen, Payload: []byte("unknown\x0064x64"),
	})
	select {
	case err := <-done2:
		if err == nil {
			t.Fatal("expected supervisor error on broken port write")
		}
	case <-time.After(3 * time.Second):
		t.Fatal("supervisor hung after broken port write")
	}

	// Early start failure carrying ErrChannelQuarantined must quarantine channel cleanly.
	hc3, mc3 := net.Pipe()
	defer hc3.Close()
	defer mc3.Close()
	qStarter := &hookStarter{
		onStart: func(ctx context.Context, ch uint16, epoch uint32, emit func([]byte) error) (int, Session, error) {
			return 0, nil, errors.Join(ErrChannelQuarantined, errors.New("early reap failed"))
		},
	}
	sup3 := NewSupervisor(mc3, manifest, qStarter)
	ctx3, cancel3 := context.WithCancel(context.Background())
	defer cancel3()
	done3 := make(chan error, 1)
	go func() { done3 <- sup3.Run(ctx3) }()
	_ = hc3.SetReadDeadline(time.Now().Add(3 * time.Second))
	if err := WriteMuxFrame(hc3, MuxFrame{
		ChannelID: 1, Epoch: 1, Flags: FlagOpen, Payload: []byte("firefox\x0064x64"),
	}); err != nil {
		t.Fatal(err)
	}
	qf, err := ReadMuxFrame(hc3)
	if err != nil || qf.Flags != (FlagError|FlagResetAck|FlagQuarantined) {
		t.Fatalf("expected FlagQuarantined on early cleanup error, got %+v err=%v", qf, err)
	}
	cancel3()
	hc3.Close()
	_ = <-done3
}

func TestWaveECloseReasonRaceAndCleanEOF(t *testing.T) {
	manifest := Manifest{
		Apps: map[string]ManifestApp{
			"firefox": {Executable: "/usr/bin/firefox"},
		},
	}

	// 1) Clean app exit (ErrAppExitOK) emits FlagClose reason=0; clean port EOF returns nil.
	hc, mc := net.Pipe()
	defer hc.Close()
	defer mc.Close()
	starter := &fakeStarter{}
	sup := NewSupervisor(mc, manifest, starter)
	done := make(chan error, 1)
	go func() { done <- sup.Run(context.Background()) }()
	_ = hc.SetDeadline(time.Now().Add(3 * time.Second))

	if err := WriteMuxFrame(hc, MuxFrame{
		ChannelID: 1, Epoch: 1, Flags: FlagOpen, Payload: []byte("firefox\x0064x64"),
	}); err != nil {
		t.Fatal(err)
	}
	rf, err := ReadMuxFrame(hc)
	if err != nil || rf.Flags != FlagReady {
		t.Fatalf("expected READY, got %+v err=%v", rf, err)
	}
	starter.mu.Lock()
	s1 := starter.sessions[1]
	starter.mu.Unlock()
	s1.doneCh <- ErrAppExitOK

	cf, err := ReadMuxFrame(hc)
	if err != nil || cf.Flags != FlagClose || len(cf.Payload) != 4 ||
		binary.BigEndian.Uint32(cf.Payload) != 0 {
		t.Fatalf("expected CLOSE(reason=0) on ErrAppExitOK, got %+v err=%v", cf, err)
	}
	af, err := ReadMuxFrame(hc)
	if err != nil || af.Flags != FlagResetAck {
		t.Fatalf("expected RESET_ACK, got %+v err=%v", af, err)
	}

	// Close host port cleanly -> Run() must return nil (not "uc-mux port write failed").
	_ = hc.Close()
	select {
	case runErr := <-done:
		if runErr != nil {
			t.Fatalf("expected nil on clean port EOF, got %v", runErr)
		}
	case <-time.After(3 * time.Second):
		t.Fatal("supervisor hung on clean EOF")
	}

	// 2) Concurrent failed-reap quarantine vs busy handleOpen race (-race safe, consistent FlagQuarantined).
	hc2, mc2 := net.Pipe()
	defer hc2.Close()
	defer mc2.Close()
	qStarter := &hookStarter{
		onStart: func(ctx context.Context, ch uint16, epoch uint32, emit func([]byte) error) (int, Session, error) {
			fs := newFakeSession(emit)
			fs.closeErr = errors.New("reap failed")
			return 111, fs, nil
		},
	}
	sup2 := NewSupervisor(mc2, manifest, qStarter)
	ctx2, cancel2 := context.WithCancel(context.Background())
	defer cancel2()
	done2 := make(chan error, 1)
	go func() { done2 <- sup2.Run(ctx2) }()
	_ = hc2.SetDeadline(time.Now().Add(3 * time.Second))

	if err := WriteMuxFrame(hc2, MuxFrame{
		ChannelID: 1, Epoch: 1, Flags: FlagOpen, Payload: []byte("firefox\x0064x64"),
	}); err != nil {
		t.Fatal(err)
	}
	if _, err := ReadMuxFrame(hc2); err != nil {
		t.Fatal(err)
	}
	// Hammer busy/quarantined Open concurrently while failing session closes under -race,
	// reading replies concurrently so the unbuffered pipe never blocks writes.
	type epochReply struct {
		epoch uint32
		flags uint16
	}
	repliesCh := make(chan epochReply, 32)
	readDone := make(chan error, 1)
	go func() {
		for {
			_ = hc2.SetReadDeadline(time.Now().Add(3 * time.Second))
			f, rerr := ReadMuxFrame(hc2)
			if rerr != nil {
				readDone <- rerr
				return
			}
			repliesCh <- epochReply{epoch: f.Epoch, flags: f.Flags}
		}
	}()

	var sendWG sync.WaitGroup
	sendErrs := make(chan error, 10)
	sendWG.Add(1)
	go func() {
		defer sendWG.Done()
		for ep := uint32(2); ep <= 10; ep++ {
			if err := WriteMuxFrame(hc2, MuxFrame{
				ChannelID: 1, Epoch: ep, Flags: FlagOpen, Payload: []byte("firefox\x0064x64"),
			}); err != nil {
				sendErrs <- err
			}
		}
	}()
	if err := WriteMuxFrame(hc2, MuxFrame{ChannelID: 1, Epoch: 1, Flags: FlagClose}); err != nil {
		t.Fatalf("close write failed: %v", err)
	}
	sendWG.Wait()
	close(sendErrs)
	for serr := range sendErrs {
		t.Fatalf("concurrent open write failed: %v", serr)
	}

	gotEpochs := map[uint32]uint16{}
	deadline := time.After(3 * time.Second)
	for len(gotEpochs) < 10 {
		select {
		case rep := <-repliesCh:
			gotEpochs[rep.epoch] |= rep.flags
		case <-deadline:
			t.Fatalf("timed out waiting for correlated replies; got=%v", gotEpochs)
		}
	}
	if gotEpochs[1]&(FlagError|FlagResetAck|FlagQuarantined) != (FlagError | FlagResetAck | FlagQuarantined) {
		t.Fatalf("expected FlagQuarantined on epoch 1, got flags=%#x", gotEpochs[1])
	}
	for ep := uint32(2); ep <= 10; ep++ {
		if gotEpochs[ep]&FlagError == 0 {
			t.Fatalf("expected error reply for rejected epoch %d, got flags=%#x", ep, gotEpochs[ep])
		}
	}
	cancel2()
	_ = hc2.Close()
	<-readDone
	_ = <-done2
}

func TestParseManifestFlatpakAndXorValidation(t *testing.T) {
	good := []byte(`{
		"apps": {
			"firefox": {"executable": "/usr/bin/firefox-esr", "package": "firefox-esr"},
			"org.gnome.calculator": {"flatpak_id": "org.gnome.Calculator"}
		}
	}`)
	m, err := ParseManifest(good)
	if err != nil {
		t.Fatalf("ParseManifest good failed: %v", err)
	}
	if m.Apps["org.gnome.calculator"].FlatpakID != "org.gnome.Calculator" {
		t.Fatalf("unexpected FlatpakID: %+v", m.Apps["org.gnome.calculator"])
	}

	bads := []string{
		`{"apps":{"bad":{"executable":"/usr/bin/foo","flatpak_id":"org.gnome.Calculator"}}}`,
		`{"apps":{"bad":{"package":"only-pkg"}}}`,
		`{"apps":{"bad":{"flatpak_id":"--flag"}}}`,
		`{"apps":{"bad":{"flatpak_id":"org.gnome.Calculator","args":["--help"]}}}`,
	}
	for _, raw := range bads {
		if _, err := ParseManifest([]byte(raw)); err == nil {
			t.Fatalf("expected ParseManifest failure for %s", raw)
		}
	}
}

func TestManifestReloadOnOpenAndFlatpakCmdVerification(t *testing.T) {
	tmp := t.TempDir()
	manifestPath := filepath.Join(tmp, "manifest.json")
	_ = os.WriteFile(manifestPath, []byte(`{"apps":{"firefox":{"executable":"/usr/bin/firefox-esr"}}}`), 0o644)
	initial, err := LoadManifest(manifestPath)
	if err != nil {
		t.Fatal(err)
	}

	mc, hc := net.Pipe()
	starter := &fakeStarter{sessions: map[uint32]*fakeSession{}}
	sup := NewSupervisor(mc, initial, starter)
	sup.SetManifestPath(manifestPath)

	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	done := make(chan error, 1)
	go func() { done <- sup.Run(ctx) }()
	_ = hc.SetDeadline(time.Now().Add(3 * time.Second))

	// Update manifest dynamically before sending FlagOpen for the Flatpak app.
	_ = os.WriteFile(manifestPath, []byte(`{
		"apps": {
			"firefox": {"executable": "/usr/bin/firefox-esr"},
			"org.gnome.calculator": {"flatpak_id": "org.gnome.Calculator"}
		}
	}`), 0o644)

	if err := WriteMuxFrame(hc, MuxFrame{
		ChannelID: 2,
		Epoch:     1,
		Flags:     FlagOpen,
		Payload:   []byte("org.gnome.calculator\x00640x480"),
	}); err != nil {
		t.Fatal(err)
	}
	rep, err := ReadMuxFrame(hc)
	if err != nil {
		t.Fatal(err)
	}
	if rep.Flags&FlagReady == 0 {
		t.Fatalf("expected FlagReady after manifest reload, got flags=%#x payload=%q", rep.Flags, rep.Payload)
	}

	args := buildSessionArgs(ManifestApp{FlatpakID: "org.gnome.Calculator"}, "/tmp/h")
	want := []string{"--", "/usr/bin/flatpak", "run", "--branch=stable", "--", "org.gnome.Calculator"}
	if len(args) != len(want) {
		t.Fatalf("unexpected args len: %v", args)
	}
	for i := range want {
		if args[i] != want[i] {
			t.Fatalf("arg[%d] = %q, want %q", i, args[i], want[i])
		}
	}

	audioDir, err := os.MkdirTemp("", "ucaud")
	if err != nil {
		t.Fatal(err)
	}
	defer os.RemoveAll(audioDir)
	ln1, err := net.Listen("unix", filepath.Join(audioDir, "pulse-native"))
	if err != nil {
		t.Fatal(err)
	}
	defer ln1.Close()
	ln2, err := net.Listen("unix", filepath.Join(audioDir, "pipewire-0"))
	if err != nil {
		t.Fatal(err)
	}
	defer ln2.Close()

	env := appendAudioEnv([]string{"HOME=/tmp/h"}, audioDir)
	var gotEnv string
	for _, e := range env {
		gotEnv += e + "\n"
	}
	if !bytes.Contains([]byte(gotEnv), []byte("PULSE_SERVER=unix:"+filepath.Join(audioDir, "pulse-native"))) ||
		!bytes.Contains([]byte(gotEnv), []byte("PIPEWIRE_RUNTIME_DIR="+audioDir)) {
		t.Fatalf("missing audio env vars in %q", gotEnv)
	}

	procRoot := filepath.Join(tmp, "proc")
	pidRoot := filepath.Join(procRoot, "4242")
	_ = os.MkdirAll(filepath.Join(pidRoot, "root"), 0o755)
	_ = os.WriteFile(filepath.Join(pidRoot, "status"), []byte("Name:\tgnome-calc\nUid:\t2002\t2002\t2002\t2002\n"), 0o644)
	_ = os.Symlink("/usr/bin/true", filepath.Join(pidRoot, "exe"))
	_ = os.WriteFile(filepath.Join(pidRoot, "root", ".flatpak-info"), []byte("[Application]\nname=org.gnome.Calculator\n"), 0o644)
	if err := verifySessionProc(procRoot, 4242, ManifestApp{FlatpakID: "org.gnome.Calculator"}, 2002); err != nil {
		t.Fatalf("verifySessionProc failed: %v", err)
	}
	if err := verifySessionProc(procRoot, 4242, ManifestApp{FlatpakID: "org.other.App"}, 2002); err == nil {
		t.Fatalf("expected verifySessionProc mismatch to fail")
	}

	binDir := filepath.Join(tmp, "usr")
	_ = os.MkdirAll(binDir, 0o755)
	realBin := filepath.Join(binDir, "firefox-esr-bin")
	_ = os.WriteFile(realBin, []byte("ELF"), 0o755)
	symBin := filepath.Join(binDir, "firefox-esr")
	_ = os.Symlink(realBin, symBin)
	resolvedReal, _ := filepath.EvalSymlinks(realBin)
	pidExe := filepath.Join(procRoot, "4343")
	_ = os.MkdirAll(pidExe, 0o755)
	_ = os.WriteFile(filepath.Join(pidExe, "status"), []byte("Name:\tfirefox-esr\nUid:\t2001\t2001\t2001\t2001\n"), 0o644)
	_ = os.Symlink(resolvedReal, filepath.Join(pidExe, "exe"))
	if err := verifySessionProc(procRoot, 4343, ManifestApp{Executable: symBin}, 2001); err != nil {
		t.Fatalf("verifyProcExe symlink match failed: %v", err)
	}
	if err := verifySessionProc(procRoot, 4343, ManifestApp{Executable: "/usr/bin/geany"}, 2001); err == nil {
		t.Fatalf("expected verifyProcExe wrong binary to fail")
	}

	cancel()
	_ = hc.Close()
	_ = <-done
}

func TestPrepareSessionProfileInjectsReadOnlyPlatinumAndGrayscaleSettings(t *testing.T) {
	tmp := t.TempDir()
	cfgDir := filepath.Join(tmp, "etc")
	if err := os.MkdirAll(cfgDir, 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(cfgDir, "platinum.css"), []byte("window { background: #ddd; }\n"), 0o644); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(cfgDir, "gtk-settings.ini"), []byte("[Settings]\ngtk-xft-rgba=none\n"), 0o644); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(cfgDir, "user.js"), []byte("user_pref(\"x\", 1);\n"), 0o644); err != nil {
		t.Fatal(err)
	}

	gtkHome := filepath.Join(tmp, "geany")
	// Call twice to prove idempotent overwrite of existing 0444 read-only files.
	for i := 0; i < 2; i++ {
		if err := prepareSessionProfileWithConfig("geany", gtkHome, cfgDir, -1, -1); err != nil {
			t.Fatalf("geany profile pass %d: %v", i, err)
		}
	}
	for _, rel := range []string{
		".config/gtk-3.0/gtk.css",
		".config/gtk-4.0/gtk.css",
		".config/gtk-3.0/settings.ini",
		".config/gtk-4.0/settings.ini",
	} {
		st, err := os.Stat(filepath.Join(gtkHome, rel))
		if err != nil {
			t.Fatalf("stat %s: %v", rel, err)
		}
		if st.Mode().Perm() != 0o444 {
			t.Fatalf("%s mode=%o want 0444", rel, st.Mode().Perm())
		}
	}

	ffHome := filepath.Join(tmp, "firefox")
	if err := prepareSessionProfileWithConfig("firefox", ffHome, cfgDir, -1, -1); err != nil {
		t.Fatalf("firefox profile: %v", err)
	}
	for _, rel := range []string{"profile/user.js", ".config/gtk-3.0/settings.ini"} {
		st, err := os.Stat(filepath.Join(ffHome, rel))
		if err != nil {
			t.Fatalf("firefox stat %s: %v", rel, err)
		}
		if st.Mode().Perm() != 0o444 {
			t.Fatalf("firefox %s mode=%o want 0444", rel, st.Mode().Perm())
		}
	}
}

func TestHandleActionOpenURLAndInboxQuarantine(t *testing.T) {
	tmp := t.TempDir()
	var calls [][]string
	ff := &linuxSession{
		appID:   "firefox",
		homeDir: filepath.Join(tmp, "ff"),
		spec:    ManifestApp{Executable: "/usr/bin/firefox-esr"},
		actionHook: func(bin string, args ...string) error {
			calls = append(calls, append([]string{bin}, args...))
			return nil
		},
	}
	if err := ff.HandleAction(append([]byte{ActionOpenURL}, []byte("https://example.org/hello")...)); err != nil {
		t.Fatalf("valid GURL failed: %v", err)
	}
	if len(calls) != 1 || calls[0][0] != "/usr/bin/firefox-esr" || calls[0][len(calls[0])-1] != "https://example.org/hello" {
		t.Fatalf("unexpected firefox GURL argv: %#v", calls)
	}
	if err := ff.HandleAction(append([]byte{ActionOpenURL}, []byte("javascript:alert(1)")...)); err == nil {
		t.Fatalf("expected javascript: URL rejection")
	}

	// Inbox file handoff on running Firefox must omit -no-remote so a new tab opens cleanly.
	ffBin, ffCmdArgs := buildAppCommand(ManifestApp{
		Executable: "/usr/bin/firefox-esr",
		Args:       []string{"-no-remote", "-profile", "{HOME}/profile"},
	}, "/tmp/ff")
	if ffBin != "/usr/bin/firefox-esr" ||
		strings.Contains(strings.Join(ffCmdArgs, " "), "no-remote") ||
		strings.Join(ffCmdArgs, " ") != "-profile /tmp/ff/profile" {
		t.Fatalf("unexpected firefox buildAppCommand: %s %#v", ffBin, ffCmdArgs)
	}
	ffWrap := buildSessionArgs(ManifestApp{
		Executable: "/usr/bin/firefox-esr",
		Args:       []string{"--no-remote", "-profile", "{HOME}/profile"},
	}, "/tmp/ff")
	if strings.Join(ffWrap, " ") != "-- /usr/bin/firefox-esr -profile /tmp/ff/profile" {
		t.Fatalf("unexpected firefox buildSessionArgs: %#v", ffWrap)
	}

	calls = nil
	ffHome := filepath.Join(tmp, "ff")
	ffInboxPayload := func(name string, data []byte) []byte {
		p := make([]byte, 1+10+len(name)+len(data))
		p[0] = ActionInboxPut
		p[1] = 1
		binary.BigEndian.PutUint32(p[2:6], 0)
		binary.BigEndian.PutUint32(p[6:10], uint32(len(data)))
		p[10] = byte(len(name))
		copy(p[11:11+len(name)], name)
		copy(p[11+len(name):], data)
		return p
	}(
		"bench.html",
		[]byte("<h1>hi</h1>"),
	)
	ff.spec = ManifestApp{
		Executable: "/usr/bin/firefox-esr",
		Args:       []string{"-no-remote", "-profile", "{HOME}/profile"},
	}
	if err := ff.HandleAction(ffInboxPayload); err != nil {
		t.Fatalf("firefox inbox handoff failed: %v", err)
	}
	if len(calls) != 1 || calls[0][0] != "/usr/bin/firefox-esr" ||
		strings.Contains(strings.Join(calls[0], " "), "-no-remote") ||
		calls[0][len(calls[0])-2] != "--" ||
		calls[0][len(calls[0])-1] != filepath.Join(ffHome, ".local", "share", "unclassic-inbox", "bench.html") {
		t.Fatalf("unexpected firefox inbox argv: %#v", calls)
	}

	calls = nil
	docHome := filepath.Join(tmp, "geany")
	doc := &linuxSession{
		appID:   "geany",
		homeDir: docHome,
		spec:    ManifestApp{Executable: "/usr/bin/geany"},
		actionHook: func(bin string, args ...string) error {
			calls = append(calls, append([]string{bin}, args...))
			return nil
		},
	}
	// Browser-only OpenURL must be refused on non-browser session.
	if err := doc.HandleAction(append([]byte{ActionOpenURL}, []byte("https://example.org/")...)); err == nil {
		t.Fatalf("expected non-browser URL handoff refusal")
	}

	// Traversal filename must be refused.
	badInbox := make([]byte, 1+10+7+4)
	badInbox[0] = ActionInboxPut
	badInbox[1] = 1
	binary.BigEndian.PutUint32(badInbox[2:6], 0)
	binary.BigEndian.PutUint32(badInbox[6:10], 4)
	badInbox[10] = 7
	copy(badInbox[11:18], "../evil")
	copy(badInbox[18:], "ABCD")
	if err := doc.HandleAction(badInbox); err == nil {
		t.Fatalf("expected traversal filename refusal")
	}

	// Chunked upload staged under <home>/Inbox and committed cleanly.
	makeChunk := func(commit uint8, off, tot uint32, name string, data []byte) []byte {
		p := make([]byte, 1+10+len(name)+len(data))
		p[0] = ActionInboxPut
		p[1] = commit
		binary.BigEndian.PutUint32(p[2:6], off)
		binary.BigEndian.PutUint32(p[6:10], tot)
		p[10] = byte(len(name))
		copy(p[11:11+len(name)], name)
		copy(p[11+len(name):], data)
		return p
	}
	if err := doc.HandleAction(makeChunk(0, 0, 8, "note.txt", []byte("ABCD"))); err != nil {
		t.Fatalf("chunk 1 failed: %v", err)
	}
	if len(calls) != 0 {
		t.Fatalf("unexpected open before commit: %#v", calls)
	}
	if err := doc.HandleAction(makeChunk(1, 4, 8, "note.txt", []byte("EFGH"))); err != nil {
		t.Fatalf("chunk 2 commit failed: %v", err)
	}
	gotData, err := os.ReadFile(filepath.Join(docHome, ".local", "share", "unclassic-inbox", "note.txt"))
	if err != nil || string(gotData) != "ABCDEFGH" {
		t.Fatalf("staged inbox file mismatch: data=%q err=%v", gotData, err)
	}
	if len(calls) != 1 || calls[0][0] != "/usr/bin/geany" || calls[0][1] != filepath.Join(docHome, ".local", "share", "unclassic-inbox", "note.txt") {
		t.Fatalf("unexpected geany odoc launch argv: %#v", calls)
	}
}

func TestBuildAppEnvVenusDetectionAndFallback(t *testing.T) {
	td := t.TempDir()
	node := filepath.Join(td, "renderD128")
	icd := filepath.Join(td, "virtio_icd.json")
	if DetectVenusRenderNode(node, icd) {
		t.Fatalf("expected false when render node missing")
	}
	if err := os.WriteFile(node, []byte{}, 0600); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(icd, []byte("{}"), 0644); err != nil {
		t.Fatal(err)
	}
	if !DetectVenusRenderNode(node, icd) {
		t.Fatalf("expected true when render node and ICD exist")
	}
	base := []string{"WLR_RENDERER=pixman", "WAYLAND_DISPLAY=wayland-1"}
	gotOff := BuildAppEnv(base, false, false, false, icd)
	if len(gotOff) != len(base) {
		t.Fatalf("expected unchanged env without Venus, got %v", gotOff)
	}
	gotVkOnly := BuildAppEnv(base, true, false, false, icd)
	joinedVk := strings.Join(gotVkOnly, "\n")
	if !strings.Contains(joinedVk, "VK_ICD_FILENAMES="+icd) || strings.Contains(joinedVk, "GALLIUM_DRIVER=zink") {
		t.Fatalf("expected Vulkan ICD only without enableZink, got %v", gotVkOnly)
	}
	gotOn := BuildAppEnv(base, true, true, false, icd)
	joined := strings.Join(gotOn, "\n")
	if !strings.Contains(joined, "GALLIUM_DRIVER=zink") || !strings.Contains(joined, "VK_ICD_FILENAMES="+icd) {
		t.Fatalf("expected Zink+Venus env when enableZink=true, got %v", gotOn)
	}
	gotFlatpak := BuildAppEnv(base, true, true, true, icd)
	joinedFp := strings.Join(gotFlatpak, "\n")
	if strings.Contains(joinedFp, "VK_ICD_FILENAMES=") || strings.Contains(joinedFp, "GALLIUM_DRIVER=zink") {
		t.Fatalf("expected Flatpak sandbox not to inherit host ICD or Zink env, got %v", gotFlatpak)
	}
	t.Setenv("UC_GPU_ACCEL", "0")
	gotOptOut := BuildAppEnv(base, true, true, false, icd)
	if len(gotOptOut) != len(base) {
		t.Fatalf("expected UC_GPU_ACCEL=0 to suppress Venus env, got %v", gotOptOut)
	}
}

func TestWayvncArgsDefaultsAndClamps(t *testing.T) {
	def := WayvncArgs("/tmp/ctl", "/tmp/sock", wayvncMaxFPS())
	wantDef := []string{"--output=HEADLESS-1", "--max-fps=30", "--render-cursor", "--unix-socket", "-S", "/tmp/ctl", "/tmp/sock"}
	if strings.Join(def, " ") != strings.Join(wantDef, " ") {
		t.Fatalf("default WayvncArgs = %v, want %v", def, wantDef)
	}
	if low := WayvncArgs("/tmp/ctl", "/tmp/sock", 0); low[1] != "--max-fps=1" {
		t.Fatalf("expected clamp to 1 fps, got %v", low)
	}
	if high := WayvncArgs("/tmp/ctl", "/tmp/sock", 120); high[1] != "--max-fps=60" {
		t.Fatalf("expected clamp to 60 fps, got %v", high)
	}
	t.Setenv("UC_MAX_FPS", "45")
	if envFPS := WayvncArgs("/tmp/ctl", "/tmp/sock", wayvncMaxFPS()); envFPS[1] != "--max-fps=45" {
		t.Fatalf("expected UC_MAX_FPS=45, got %v", envFPS)
	}
}

type preframedHookStarter struct {
	hookStarter
	onStartPreframed func(ctx context.Context, ch uint16, epoch uint32, emit func([]byte) error) (int, Session, error)
}

func (p *preframedHookStarter) StartPreframed(
	ctx context.Context,
	ch uint16,
	epoch uint32,
	_ string,
	_ ManifestApp,
	_, _ uint16,
	emit func([]byte) error,
) (int, Session, error) {
	return p.onStartPreframed(ctx, ch, epoch, emit)
}

func TestSendPreframedAndSupervisorForwarding(t *testing.T) {
	hostConn, muxConn := net.Pipe()
	defer hostConn.Close()
	defer muxConn.Close()

	manifest, err := ParseManifest([]byte(`{
		"apps": {"firefox": {"executable": "/usr/bin/firefox"}}
	}`))
	if err != nil {
		t.Fatal(err)
	}

	preSent := make(chan struct{})
	sendLive := make(chan struct{})
	sentDone := make(chan error, 1)
	starter := &preframedHookStarter{
		onStartPreframed: func(ctx context.Context, ch uint16, epoch uint32, emit func([]byte) error) (int, Session, error) {
			sess := &fakeSession{doneCh: make(chan error, 1)}
			// 1. Pre-ready preframed chunk must buffer cleanly without writing header bytes to wire.
			pkt1 := make([]byte, MuxHeaderLen+5)
			copy(pkt1[MuxHeaderLen:], "early")
			if err := emit(pkt1); err != nil {
				return 0, nil, err
			}
			close(preSent)
			go func() {
				<-sendLive
				pkt2 := make([]byte, MuxHeaderLen+4)
				copy(pkt2[MuxHeaderLen:], "live")
				sentDone <- emit(pkt2)
			}()
			return 42, sess, nil
		},
	}

	sup := NewSupervisor(muxConn, manifest, starter)
	if err := sup.sendPreframed(1, 1, FlagData, make([]byte, MuxHeaderLen-1)); err == nil {
		t.Fatalf("expected error on packet shorter than header")
	}
	if err := sup.sendPreframed(1, 1, FlagData, make([]byte, MuxHeaderLen+MuxMaxPayload+1)); err == nil {
		t.Fatalf("expected error on oversized preframed packet")
	}

	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	done := make(chan error, 1)
	go func() {
		if err := sup.SendHello(0, 9, "22222222-3333-4444-5555-666666666666"); err != nil {
			done <- err
			return
		}
		done <- sup.Run(ctx)
	}()

	hello, err := ReadMuxFrame(hostConn)
	if err != nil || hello.Flags != FlagHello {
		t.Fatalf("expected HELLO, got %+v err=%v", hello, err)
	}
	if err := WriteMuxFrame(hostConn, MuxFrame{
		ChannelID: 1, Epoch: 1, Flags: FlagOpen, Payload: []byte("firefox\x0064x64"),
	}); err != nil {
		t.Fatal(err)
	}
	<-preSent
	readyF, err := ReadMuxFrame(hostConn)
	if err != nil || readyF.Flags != FlagReady {
		t.Fatalf("expected READY, got %+v err=%v", readyF, err)
	}
	earlyF, err := ReadMuxFrame(hostConn)
	if err != nil || earlyF.Flags != FlagData || string(earlyF.Payload) != "early" {
		t.Fatalf("expected pre-ready data 'early', got %+v err=%v", earlyF, err)
	}
	close(sendLive)
	liveF, err := ReadMuxFrame(hostConn)
	if err != nil || liveF.Flags != FlagData || string(liveF.Payload) != "live" || liveF.Epoch != 1 {
		t.Fatalf("expected live data 'live', got %+v err=%v", liveF, err)
	}
	if err := <-sentDone; err != nil {
		t.Fatalf("emit live preframed failed: %v", err)
	}

	cancel()
	hostConn.Close()
	if err := <-done; err != nil && !errors.Is(err, context.Canceled) {
		t.Fatalf("supervisor exited with error: %v", err)
	}
}

func TestMultiInstanceHomeDirIsolationDoesNotStealOwnership(t *testing.T) {
	tmp := t.TempDir()
	homesRoot := filepath.Join(tmp, "homes")
	sess1 := filepath.Join(tmp, "sess-1-1")
	sess2 := filepath.Join(tmp, "sess-2-1")
	sess3 := filepath.Join(tmp, "sess-3-1")

	type chownCall struct {
		root string
		uid  int
		gid  int
	}
	var chowns []chownCall
	starter := &linuxStarter{
		homesRoot: homesRoot,
		chownTreeFn: func(root string, uid, gid int) error {
			chowns = append(chowns, chownCall{root: root, uid: uid, gid: gid})
			return nil
		},
	}

	// Instance 1 claims persistent homesRoot/geany under UID 2001.
	h1, eph1, rel1, err := starter.allocateSessionHome("geany", 1, 1, 2001, 2001, sess1)
	if err != nil {
		t.Fatalf("instance 1 allocateSessionHome: %v", err)
	}
	wantPrimary := filepath.Join(homesRoot, "geany")
	if h1 != wantPrimary || eph1 || rel1 == nil {
		t.Fatalf("instance 1 got (%q, eph=%v, rel=%v), want primary %q", h1, eph1, rel1 != nil, wantPrimary)
	}
	if len(chowns) != 1 || chowns[0] != (chownCall{root: wantPrimary, uid: 2001, gid: 2001}) {
		t.Fatalf("unexpected chowns after instance 1: %+v", chowns)
	}

	// Simultaneous instance 2 of same appID gets isolated per-instance home and NEVER re-chowns homesRoot/geany.
	h2, eph2, rel2, err := starter.allocateSessionHome("geany", 2, 1, 2002, 2002, sess2)
	if err != nil {
		t.Fatalf("instance 2 allocateSessionHome: %v", err)
	}
	wantSecondary := filepath.Join(sess2, "home")
	if h2 != wantSecondary || !eph2 || rel2 != nil {
		t.Fatalf("instance 2 got (%q, eph=%v, rel=%v), want isolated %q", h2, eph2, rel2 != nil, wantSecondary)
	}
	if len(chowns) != 1 {
		t.Fatalf("secondary instance must not call lchownTree on primary home: %+v", chowns)
	}

	// Releasing instance 1 allows a subsequent launch (instance 3) to claim homesRoot/geany again.
	rel1()
	h3, eph3, rel3, err := starter.allocateSessionHome("geany", 3, 1, 2003, 2003, sess3)
	if err != nil {
		t.Fatalf("instance 3 allocateSessionHome: %v", err)
	}
	defer rel3()
	if h3 != wantPrimary || eph3 {
		t.Fatalf("instance 3 got (%q, eph=%v), want reclaimed primary %q", h3, eph3, wantPrimary)
	}
	if len(chowns) != 2 || chowns[1] != (chownCall{root: wantPrimary, uid: 2003, gid: 2003}) {
		t.Fatalf("unexpected chowns after instance 3: %+v", chowns)
	}
}

func TestInboxPutFlatpakStagingAndTempHygiene(t *testing.T) {
	tmp := t.TempDir()
	now := time.Date(2026, 5, 1, 12, 0, 0, 0, time.UTC)
	var calls [][]string
	fpHome := filepath.Join(tmp, "fp")
	sess := &linuxSession{
		appID:    "org.gnome.texteditor",
		homeDir:  fpHome,
		spec:     ManifestApp{FlatpakID: "org.gnome.TextEditor"},
		inboxTTL: 30 * time.Second,
		nowFn:    func() time.Time { return now },
		actionHook: func(bin string, args ...string) error {
			calls = append(calls, append([]string{bin}, args...))
			return nil
		},
	}

	makeChunk := func(commit uint8, off, tot uint32, name string, data []byte) []byte {
		p := make([]byte, 1+10+len(name)+len(data))
		p[0] = ActionInboxPut
		p[1] = commit
		binary.BigEndian.PutUint32(p[2:6], off)
		binary.BigEndian.PutUint32(p[6:10], tot)
		p[10] = byte(len(name))
		copy(p[11:11+len(name)], name)
		copy(p[11+len(name):], data)
		return p
	}
	listTemps := func() []string {
		entries, err := os.ReadDir(inboxDirPath(fpHome))
		if err != nil {
			return nil
		}
		var out []string
		for _, e := range entries {
			if strings.HasPrefix(e.Name(), inboxTempPrefix) && strings.HasSuffix(e.Name(), inboxTempSuffix) {
				out = append(out, e.Name())
			}
		}
		return out
	}

	// 1. Flatpak InboxPut stages under <home>/.local/share/unclassic-inbox and runs flatpak with stagedPath.
	if err := sess.HandleAction(makeChunk(1, 0, 5, "doc.txt", []byte("hello"))); err != nil {
		t.Fatalf("flatpak inbox put failed: %v", err)
	}
	wantPath := filepath.Join(fpHome, ".local", "share", "unclassic-inbox", "doc.txt")
	got, err := os.ReadFile(wantPath)
	if err != nil || string(got) != "hello" {
		t.Fatalf("flatpak staged file = %q err=%v", got, err)
	}
	if len(calls) != 1 || calls[0][0] != "/usr/bin/flatpak" || calls[0][len(calls[0])-1] != wantPath {
		t.Fatalf("unexpected flatpak inbox argv: %#v", calls)
	}
	if temps := listTemps(); len(temps) != 0 {
		t.Fatalf("expected 0 leftover temp files after commit, got %v", temps)
	}

	// 2. Symlink destination inside inbox is refused and cleans up its .uc-part-*.tmp file.
	if err := os.Symlink("/etc/passwd", filepath.Join(inboxDirPath(fpHome), "sym.txt")); err != nil {
		t.Fatal(err)
	}
	if err := sess.HandleAction(makeChunk(1, 0, 3, "sym.txt", []byte("abc"))); err == nil {
		t.Fatal("expected symlink inbox destination refusal")
	}
	if temps := listTemps(); len(temps) != 0 {
		t.Fatalf("expected temp cleanup on symlink refusal, got %v", temps)
	}
	if len(sess.inboxActive) != 0 {
		t.Fatalf("expected inboxActive cleared on symlink refusal, got %v", sess.inboxActive)
	}

	// 3. Incomplete commit cleans up temp and tracking entry.
	if err := sess.HandleAction(makeChunk(1, 0, 10, "short.txt", []byte("abc"))); err == nil {
		t.Fatal("expected incomplete commit rejection")
	}
	if temps := listTemps(); len(temps) != 0 || len(sess.inboxActive) != 0 {
		t.Fatalf("expected cleanup on incomplete commit: temps=%v active=%v", temps, sess.inboxActive)
	}

	// 4. Fill all 8 concurrent inbox slots with abandoned partials, verify 9th is rejected,
	// then advance clock past TTL so abandoned .uc-part-*.tmp files are evicted and 9th succeeds.
	for i := 0; i < maxConcurrentInboxTransfers; i++ {
		name := fmt.Sprintf("part-%d.bin", i)
		if err := sess.HandleAction(makeChunk(0, 0, 100, name, []byte("xx"))); err != nil {
			t.Fatalf("partial %d failed: %v", i, err)
		}
	}
	if temps := listTemps(); len(temps) != maxConcurrentInboxTransfers {
		t.Fatalf("expected %d partial temps, got %v", maxConcurrentInboxTransfers, temps)
	}
	if err := sess.HandleAction(makeChunk(0, 0, 100, "overflow.bin", []byte("xx"))); err == nil {
		t.Fatal("expected concurrency cap error before TTL expiry")
	}

	now = now.Add(31 * time.Second)
	if err := sess.HandleAction(makeChunk(0, 0, 100, "fresh.bin", []byte("yy"))); err != nil {
		t.Fatalf("expected TTL eviction to free slots, got %v", err)
	}
	if temps := listTemps(); len(temps) != 1 || len(sess.inboxActive) != 1 {
		t.Fatalf("expected only 1 active temp after TTL eviction, temps=%v active=%v", temps, sess.inboxActive)
	}

	// 5. Session Close() removes remaining abandoned .uc-part-*.tmp files and clears inboxActive.
	if err := sess.Close(); err != nil {
		t.Fatalf("session Close: %v", err)
	}
	if temps := listTemps(); len(temps) != 0 || len(sess.inboxActive) != 0 {
		t.Fatalf("expected Close() to clean abandoned temps, temps=%v active=%v", temps, sess.inboxActive)
	}
}

func TestSendBackpressureGraceAndTimeout(t *testing.T) {
	manifest := Manifest{
		Apps: map[string]ManifestApp{
			"firefox": {Executable: "/usr/bin/firefox"},
		},
	}

	// 1. Transient backpressure recovers within grace window without tearing down the channel.
	hc, mc := net.Pipe()
	defer hc.Close()
	defer mc.Close()
	starter := &fakeStarter{}
	sup := NewSupervisor(mc, manifest, starter)
	sup.sendQueueLen = 1
	sup.sendGraceTimeout = 300 * time.Millisecond
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	done := make(chan error, 1)
	go func() { done <- sup.Run(ctx) }()
	_ = hc.SetDeadline(time.Now().Add(3 * time.Second))

	if err := WriteMuxFrame(hc, MuxFrame{ChannelID: 1, Epoch: 1, Flags: FlagOpen, Payload: []byte("firefox\x0064x64")}); err != nil {
		t.Fatal(err)
	}
	if rf, err := ReadMuxFrame(hc); err != nil || rf.Flags != FlagReady {
		t.Fatalf("expected READY, got %+v err=%v", rf, err)
	}
	starter.mu.Lock()
	s1 := starter.sessions[1]
	block1 := make(chan struct{})
	s1.mu.Lock()
	s1.blockSendCh = block1
	s1.mu.Unlock()
	starter.mu.Unlock()

	// Unblock after 40ms so the overflowed 3rd frame succeeds inside the 300ms grace period.
	go func() {
		time.Sleep(40 * time.Millisecond)
		s1.mu.Lock()
		b := s1.blockSendCh
		s1.blockSendCh = nil
		s1.mu.Unlock()
		if b != nil {
			close(b)
		}
	}()
	for i := 0; i < 3; i++ {
		if err := WriteMuxFrame(hc, MuxFrame{ChannelID: 1, Epoch: 1, Flags: FlagData, Payload: []byte(fmt.Sprintf("msg-%d", i))}); err != nil {
			t.Fatal(err)
		}
	}
	// Verify all 3 frames arrived and channel stayed open.
	deadline := time.Now().Add(2 * time.Second)
	for {
		s1.mu.Lock()
		n := len(s1.received)
		closed := s1.closed
		s1.mu.Unlock()
		if closed {
			t.Fatal("channel closed unexpectedly during transient backpressure")
		}
		if n == 3 {
			break
		}
		if time.Now().After(deadline) {
			t.Fatalf("timed out waiting for 3 frames, got %d", n)
		}
		time.Sleep(10 * time.Millisecond)
	}
	cancel()
	_ = hc.Close()
	_ = <-done

	// 2. Sustained backpressure past grace timeout tears down the wedged channel cleanly.
	hc2, mc2 := net.Pipe()
	defer hc2.Close()
	defer mc2.Close()
	starter2 := &fakeStarter{}
	sup2 := NewSupervisor(mc2, manifest, starter2)
	sup2.sendQueueLen = 1
	sup2.sendGraceTimeout = 50 * time.Millisecond
	ctx2, cancel2 := context.WithCancel(context.Background())
	defer cancel2()
	done2 := make(chan error, 1)
	go func() { done2 <- sup2.Run(ctx2) }()
	_ = hc2.SetDeadline(time.Now().Add(3 * time.Second))

	if err := WriteMuxFrame(hc2, MuxFrame{ChannelID: 1, Epoch: 1, Flags: FlagOpen, Payload: []byte("firefox\x0064x64")}); err != nil {
		t.Fatal(err)
	}
	if rf, err := ReadMuxFrame(hc2); err != nil || rf.Flags != FlagReady {
		t.Fatalf("expected READY, got %+v err=%v", rf, err)
	}
	starter2.mu.Lock()
	s2 := starter2.sessions[1]
	s2.mu.Lock()
	s2.blockSendCh = make(chan struct{})
	s2.mu.Unlock()
	starter2.mu.Unlock()

	for i := 0; i < 3; i++ {
		if err := WriteMuxFrame(hc2, MuxFrame{ChannelID: 1, Epoch: 1, Flags: FlagData, Payload: []byte(fmt.Sprintf("stall-%d", i))}); err != nil {
			t.Fatal(err)
		}
	}
	ack, err := ReadMuxFrame(hc2)
	if err != nil || ack.ChannelID != 1 || ack.Epoch != 1 || ack.Flags != FlagResetAck {
		t.Fatalf("expected FlagResetAck after sustained backpressure timeout, got %+v err=%v", ack, err)
	}
	cancel2()
	_ = hc2.Close()
	_ = <-done2
}
