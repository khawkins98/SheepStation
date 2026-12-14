package main

import (
	"context"
	"encoding/binary"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"io"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
	"syscall"
	"time"
)

// Session represents one active per-channel isolated graphical session.
type Session interface {
	SendRFB(data []byte) error
	Close() error
	Done() <-chan error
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

type channelState struct {
	activeEpoch  uint32
	retiredEpoch uint32
	session      Session
	cancel       context.CancelFunc
	closing      bool
}

type Supervisor struct {
	port     io.ReadWriteCloser
	manifest Manifest
	starter  SessionStarter

	writeMu sync.Mutex

	mu       sync.Mutex
	channels map[uint16]*channelState
	wg       sync.WaitGroup
}

func NewSupervisor(port io.ReadWriteCloser, manifest Manifest, starter SessionStarter) *Supervisor {
	return &Supervisor{
		port:     port,
		manifest: manifest,
		starter:  starter,
		channels: make(map[uint16]*channelState),
	}
}

func (s *Supervisor) sendFrame(f MuxFrame) error {
	s.writeMu.Lock()
	defer s.writeMu.Unlock()
	return WriteMuxFrame(s.port, f)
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
	for {
		if ctx.Err() != nil {
			s.shutdownAll()
			return ctx.Err()
		}
		frame, err := ReadMuxFrame(s.port)
		if err != nil {
			s.shutdownAll()
			if errors.Is(err, io.EOF) {
				return nil
			}
			return err
		}
		if err := s.handleFrame(ctx, frame); err != nil {
			s.shutdownAll()
			return err
		}
	}
}

func (s *Supervisor) shutdownAll() {
	s.mu.Lock()
	var toClose []Session
	for _, st := range s.channels {
		if st.cancel != nil {
			st.cancel()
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
		var sess Session
		if st != nil && !st.closing && st.activeEpoch == f.Epoch {
			sess = st.session
		}
		s.mu.Unlock()
		if sess != nil && len(f.Payload) > 0 {
			_ = sess.SendRFB(f.Payload)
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
	if epoch == 0 || epoch <= st.activeEpoch || epoch <= st.retiredEpoch || st.session != nil || st.closing {
		s.mu.Unlock()
		_ = s.sendFrame(MuxFrame{
			ChannelID: ch,
			Epoch:     epoch,
			Flags:     FlagError,
			Payload:   []byte("invalid or busy channel epoch"),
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
	st.cancel = cancel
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
	emitRFB := func(chunk []byte) error {
		s.mu.Lock()
		st := s.channels[ch]
		valid := st != nil && st.activeEpoch == epoch && st.retiredEpoch < epoch && !st.closing
		s.mu.Unlock()
		if !valid {
			return io.ErrClosedPipe
		}
		cp := make([]byte, len(chunk))
		copy(cp, chunk)
		return s.sendFrame(MuxFrame{
			ChannelID: ch,
			Epoch:     epoch,
			Flags:     FlagData,
			Payload:   cp,
		})
	}

	pid, sess, err := s.starter.Start(ctx, ch, epoch, appID, spec, w, h, emitRFB)
	if err != nil {
		s.retireSession(ch, epoch, nil, true, err.Error())
		return
	}

	s.mu.Lock()
	st := s.channels[ch]
	alreadyClosing := st == nil || st.activeEpoch != epoch || st.closing
	if !alreadyClosing {
		st.session = sess
	}
	s.mu.Unlock()
	if alreadyClosing {
		_ = sess.Close()
		s.retireSession(ch, epoch, sess, false, "")
		return
	}

	if err := s.sendFrame(MuxFrame{
		ChannelID: ch,
		Epoch:     epoch,
		Flags:     FlagReady,
		Payload:   []byte(strconv.Itoa(pid)),
	}); err != nil {
		_ = sess.Close()
		s.retireSession(ch, epoch, sess, false, "")
		return
	}

	// Wait for either the session to exit/crash or host Close() via handleClose.
	<-sess.Done()
	s.retireSession(ch, epoch, sess, false, "")
}

func (s *Supervisor) handleClose(ch uint16, epoch uint32) {
	s.mu.Lock()
	st := s.channels[ch]
	if st == nil || st.activeEpoch != epoch || st.retiredEpoch >= epoch || st.closing {
		s.mu.Unlock()
		return
	}
	if st.cancel != nil {
		st.cancel()
	}
	sess := st.session
	if !st.closing {
		st.closing = true
	}
	s.mu.Unlock()
	if sess != nil {
		_ = sess.Close()
	}
}

func (s *Supervisor) retireSession(ch uint16, epoch uint32, sess Session, failedStart bool, errMsg string) {
	s.mu.Lock()
	st := s.channels[ch]
	if st == nil || st.activeEpoch != epoch || st.retiredEpoch >= epoch {
		s.mu.Unlock()
		return
	}
	hostClosed := st.closing
	st.closing = true
	if sess != nil {
		s.mu.Unlock()
		_ = sess.Close()
		s.mu.Lock()
	}
	if st.cancel != nil {
		st.cancel()
	}
	st.session = nil
	st.cancel = nil
	st.closing = false
	st.retiredEpoch = epoch
	s.mu.Unlock()

	if failedStart && !hostClosed {
		_ = s.sendFrame(MuxFrame{
			ChannelID: ch,
			Epoch:     epoch,
			Flags:     FlagError,
			Payload:   []byte(errMsg),
		})
	} else if !hostClosed {
		_ = s.sendFrame(MuxFrame{
			ChannelID: ch,
			Epoch:     epoch,
			Flags:     FlagClose,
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
	sessRoot string
	procRoot string
}

type linuxSession struct {
	pgid     int
	uid      uint32
	sessDir  string
	procRoot string
	rfbConn  net.Conn
	cmds     []*exec.Cmd
	cmdDone  []chan struct{}

	closeOnce sync.Once
	closeErr  error
	doneCh    chan error
	readerWG  sync.WaitGroup
}

func (ls *linuxSession) SendRFB(data []byte) error {
	_ = ls.rfbConn.SetWriteDeadline(time.Now().Add(5 * time.Second))
	_, err := ls.rfbConn.Write(data)
	return err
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
	if exe != wantExe {
		return fmt.Errorf("unexpected executable %q (want %q)", exe, wantExe)
	}
	return nil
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
	homeDir := filepath.Join(sessDir, "home")
	runDir := filepath.Join(sessDir, "run")
	tmpDir := filepath.Join(sessDir, "tmp")
	for _, d := range []string{sessDir, homeDir, runDir, tmpDir} {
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

	sess := &linuxSession{
		uid:      uid,
		sessDir:  sessDir,
		procRoot: ls.procRoot,
		doneCh:   make(chan error, 1),
	}
	cleanupEarly := func() {
		if sess.pgid > 0 {
			_ = syscall.Kill(-sess.pgid, syscall.SIGKILL)
		}
		for _, ch := range sess.cmdDone {
			select {
			case <-ch:
			case <-time.After(2 * time.Second):
			}
		}
		_ = killAndQuietUID(uid, ls.procRoot)
		_ = os.RemoveAll(sessDir)
	}

	startCmd := func(pgid int, bin string, args ...string) (*exec.Cmd, chan struct{}, error) {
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
			return nil, nil, err
		}
		done := make(chan struct{})
		go func() {
			_ = cmd.Wait()
			close(done)
		}()
		sess.cmds = append(sess.cmds, cmd)
		sess.cmdDone = append(sess.cmdDone, done)
		return cmd, done, nil
	}

	swayCmd, swayDone, err := startCmd(0, "sway", "-c", swayConf)
	if err != nil {
		cleanupEarly()
		return 0, nil, err
	}
	sess.pgid = swayCmd.Process.Pid

	var swaySock, waylandDisp string
	for i := 0; i < 100; i++ {
		if ctx.Err() != nil {
			cleanupEarly()
			return 0, nil, ctx.Err()
		}
		select {
		case <-swayDone:
			cleanupEarly()
			return 0, nil, errors.New("sway exited early")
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
		cleanupEarly()
		return 0, nil, errors.New("timed out waiting for sway sockets")
	}
	env = append(env, "SWAYSOCK="+swaySock, "WAYLAND_DISPLAY="+waylandDisp)

	wayvncSock := filepath.Join(runDir, "wayvnc.sock")
	wayvncCtl := filepath.Join(runDir, "wayvncctl")
	_, wayvncDone, err := startCmd(
		sess.pgid,
		"wayvnc",
		"--output=HEADLESS-1",
		"--render-cursor",
		"-S", wayvncCtl,
		"unix:"+wayvncSock,
	)
	if err != nil {
		cleanupEarly()
		return 0, nil, err
	}

	var rfbConn net.Conn
	for i := 0; i < 100; i++ {
		if ctx.Err() != nil {
			cleanupEarly()
			return 0, nil, ctx.Err()
		}
		select {
		case <-swayDone:
			cleanupEarly()
			return 0, nil, errors.New("sway exited during wayvnc startup")
		case <-wayvncDone:
			cleanupEarly()
			return 0, nil, errors.New("wayvnc exited early")
		default:
		}
		if _, err := os.Stat(wayvncSock); err == nil {
			_ = os.Chmod(wayvncSock, 0600)
			if conn, err := net.DialTimeout("unix", wayvncSock, time.Second); err == nil {
				rfbConn = conn
				break
			}
		}
		time.Sleep(50 * time.Millisecond)
	}
	if rfbConn == nil {
		cleanupEarly()
		return 0, nil, errors.New("timed out waiting for wayvnc socket")
	}
	sess.rfbConn = rfbConn

	appArgs := append([]string{"--", spec.Executable}, ExpandAppArgs(spec.Args, homeDir)...)
	_, appDone, err := startCmd(sess.pgid, "/usr/bin/dbus-run-session", appArgs...)
	if err != nil {
		_ = rfbConn.Close()
		cleanupEarly()
		return 0, nil, err
	}

	var mappedPID int
	for i := 0; i < 400; i++ {
		if ctx.Err() != nil {
			_ = rfbConn.Close()
			cleanupEarly()
			return 0, nil, ctx.Err()
		}
		select {
		case <-swayDone:
			_ = rfbConn.Close()
			cleanupEarly()
			return 0, nil, errors.New("sway exited before app mapped")
		case <-wayvncDone:
			_ = rfbConn.Close()
			cleanupEarly()
			return 0, nil, errors.New("wayvnc exited before app mapped")
		case <-appDone:
			_ = rfbConn.Close()
			cleanupEarly()
			return 0, nil, errors.New("app exited before mapping")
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
		cleanupEarly()
		return 0, nil, errors.New("timed out waiting for application window")
	}
	if err := verifyProcExe(ls.procRoot, mappedPID, spec.Executable, uid); err != nil {
		_ = rfbConn.Close()
		cleanupEarly()
		return 0, nil, err
	}

	sess.readerWG.Add(1)
	go func() {
		defer sess.readerWG.Done()
		buf := make([]byte, 64*1024)
		for {
			n, err := rfbConn.Read(buf)
			if n > 0 {
				if werr := emitRFB(buf[:n]); werr != nil {
					break
				}
			}
			if err != nil {
				break
			}
		}
		select {
		case sess.doneCh <- errors.New("rfb stream closed"):
		default:
		}
	}()

	go func() {
		select {
		case <-swayDone:
			select {
			case sess.doneCh <- errors.New("sway exited"):
			default:
			}
		case <-wayvncDone:
			select {
			case sess.doneCh <- errors.New("wayvnc exited"):
			default:
			}
		case <-appDone:
			select {
			case sess.doneCh <- errors.New("app exited"):
			default:
			}
		case <-ctx.Done():
			select {
			case sess.doneCh <- ctx.Err():
			default:
			}
		}
	}()

	return mappedPID, sess, nil
}

func main() {
	portPath := flag.String("port", "/run/uc-mux", "virtio-serial mux device path")
	manifestPath := flag.String("manifest", "/tmp/manifest", "host-approved JSON manifest path")
	sessRoot := flag.String("sess-root", "/run/uc-sess", "session runtime root directory")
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

	sup := NewSupervisor(port, manifest, &linuxStarter{
		sessRoot: *sessRoot,
		procRoot: "/proc",
	})
	if err := sup.SendHello(os.Geteuid(), os.Getpid(), string(bootID)); err != nil {
		fmt.Fprintf(os.Stderr, "uc-mux hello error: %v\n", err)
		os.Exit(1)
	}
	if err := sup.Run(context.Background()); err != nil {
		fmt.Fprintf(os.Stderr, "uc-mux exited: %v\n", err)
		os.Exit(1)
	}
}
