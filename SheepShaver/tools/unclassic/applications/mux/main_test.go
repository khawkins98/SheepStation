package main

import (
	"bytes"
	"context"
	"errors"
	"io"
	"net"
	"os"
	"path/filepath"
	"sync"
	"testing"
	"time"
)

type fakeSession struct {
	mu       sync.Mutex
	received [][]byte
	closed   bool
	doneCh   chan error
	emitRFB  func([]byte) error
	onClose  func()
}

func newFakeSession(emit func([]byte) error) *fakeSession {
	return &fakeSession{
		doneCh:  make(chan error, 1),
		emitRFB: emit,
	}
}

func (f *fakeSession) SendRFB(data []byte) error {
	f.mu.Lock()
	defer f.mu.Unlock()
	if f.closed {
		return io.ErrClosedPipe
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
	f.mu.Unlock()
	if !already {
		if cb != nil {
			cb()
		}
		select {
		case f.doneCh <- nil:
		default:
		}
	}
	return nil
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
	if err != nil || c1.ChannelID != 1 || c1.Epoch != 2 || c1.Flags != FlagClose {
		t.Fatalf("expected CLOSE on crash, got %+v err=%v", c1, err)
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
