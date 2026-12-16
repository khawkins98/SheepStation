package main

import (
	"context"
	"errors"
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

type ReadyInfoSession interface {
	WayvncPID() int
}

type primaryHomeClaim struct {
	channelID uint16
	epoch     uint32
}

type linuxStarter struct {
	sessRoot  string
	procRoot  string
	homesRoot string
	audioDir  string

	homeMu             sync.Mutex
	activePrimaryHomes map[string]primaryHomeClaim
	chownTreeFn        func(root string, uid, gid int) error
}

type linuxSession struct {
	pgid        int
	uid         uint32
	gid         uint32
	wayvncPID   int
	appID       string
	homeDir     string
	spec        ManifestApp
	env         []string
	sessDir     string
	procRoot    string
	rfbConn     net.Conn
	cmdDone     []chan struct{}
	releaseHome func()

	actionMu    sync.Mutex
	inboxActive map[string]inboxTransfer
	inboxTTL    time.Duration
	nowFn       func() time.Time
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
		if ls.uid > 0 && ls.procRoot != "" {
			if err := killAndQuietUID(ls.uid, ls.procRoot); err != nil {
				ls.closeErr = err
			}
		}
		ls.cleanupInboxTemps()
		if ls.sessDir != "" {
			if err := os.RemoveAll(ls.sessDir); err != nil && ls.closeErr == nil {
				ls.closeErr = err
			}
		}
		if ls.releaseHome != nil {
			ls.releaseHome()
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

// allocateSessionHome assigns the persistent per-app home directory to the first
// live instance of appID and isolates simultaneous secondary instances into their
// per-session directory so lchownTree never steals file/socket ownership from an
// already-running instance on a different channel UID.
func (ls *linuxStarter) allocateSessionHome(
	appID string,
	channelID uint16,
	epoch uint32,
	uid, gid uint32,
	sessDir string,
) (homeDir string, ephemeralHome bool, release func(), err error) {
	if ls.homesRoot == "" {
		return filepath.Join(sessDir, "home"), true, nil, nil
	}

	claim := primaryHomeClaim{channelID: channelID, epoch: epoch}
	ls.homeMu.Lock()
	if ls.activePrimaryHomes == nil {
		ls.activePrimaryHomes = make(map[string]primaryHomeClaim)
	}
	if _, alreadyActive := ls.activePrimaryHomes[appID]; alreadyActive {
		ls.homeMu.Unlock()
		return filepath.Join(sessDir, "home"), true, nil, nil
	}
	ls.activePrimaryHomes[appID] = claim
	ls.homeMu.Unlock()

	var releaseOnce sync.Once
	releaseFn := func() {
		releaseOnce.Do(func() {
			ls.homeMu.Lock()
			if cur, ok := ls.activePrimaryHomes[appID]; ok && cur == claim {
				delete(ls.activePrimaryHomes, appID)
			}
			ls.homeMu.Unlock()
		})
	}

	if err := os.MkdirAll(ls.homesRoot, 0755); err != nil {
		releaseFn()
		return "", false, nil, err
	}
	_ = os.Chmod(ls.homesRoot, 0755)
	homeDir = filepath.Join(ls.homesRoot, appID)
	if info, err := os.Lstat(homeDir); err == nil {
		if !info.IsDir() || info.Mode()&os.ModeSymlink != 0 {
			releaseFn()
			return "", false, nil, errors.New("home directory cannot be a symlink or non-directory")
		}
	} else if !os.IsNotExist(err) {
		releaseFn()
		return "", false, nil, err
	}
	if err := os.MkdirAll(homeDir, 0700); err != nil {
		releaseFn()
		return "", false, nil, err
	}
	chownFn := ls.chownTreeFn
	if chownFn == nil {
		chownFn = lchownTree
	}
	if err := chownFn(homeDir, int(uid), int(gid)); err != nil {
		releaseFn()
		return "", false, nil, err
	}
	return homeDir, false, releaseFn, nil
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

	homeDir, ephemeralHome, releaseHome, err := ls.allocateSessionHome(appID, channelID, epoch, uid, gid, sessDir)
	if err != nil {
		return 0, nil, err
	}
	if ephemeralHome {
		ephemeralDirs = append(ephemeralDirs, homeDir)
	}
	for _, d := range ephemeralDirs {
		if err := os.MkdirAll(d, 0700); err != nil {
			if releaseHome != nil {
				releaseHome()
			}
			_ = os.RemoveAll(sessDir)
			return 0, nil, err
		}
		if err := os.Chown(d, int(uid), int(gid)); err != nil {
			if releaseHome != nil {
				releaseHome()
			}
			_ = os.RemoveAll(sessDir)
			return 0, nil, err
		}
	}
	if err := PrepareSessionProfile(appID, homeDir, int(uid), int(gid)); err != nil {
		if releaseHome != nil {
			releaseHome()
		}
		_ = os.RemoveAll(sessDir)
		return 0, nil, err
	}
	swayConf := filepath.Join(runDir, "sway.conf")
	if err := os.WriteFile(swayConf, []byte(RenderSwayConfig(width, height)), 0600); err != nil {
		if releaseHome != nil {
			releaseHome()
		}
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
		uid:         uid,
		gid:         gid,
		appID:       appID,
		homeDir:     homeDir,
		spec:        spec,
		sessDir:     sessDir,
		procRoot:    ls.procRoot,
		releaseHome: releaseHome,
		doneCh:      make(chan error, 1),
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
		if releaseHome != nil {
			releaseHome()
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
	sess.env = BuildAppEnv(env, venusReady, enableZink, spec.FlatpakID != "", defaultVirtioICD)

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
