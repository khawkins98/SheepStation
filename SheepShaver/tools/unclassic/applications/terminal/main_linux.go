// One non-root PTY per launch in the disposable offline ARM64 companion.
// Only terminal input crosses the relay. The supervisor fixes the shell,
// working directory and environment independently of that input.
package main

import (
	"bytes"
	"fmt"
	"io"
	"os"
	"runtime"
	"strconv"
	"strings"
	"syscall"
	"time"
	"unsafe"
)

const portName = "/run/uc-T"

func openPTY() (*os.File, *os.File, error) {
	master, err := os.OpenFile("/dev/ptmx", os.O_RDWR|syscall.O_NOCTTY, 0)
	if err != nil {
		return nil, nil, err
	}
	var unlock, number uint32
	size := [4]uint16{24, 80, 0, 0}
	// The numeric descriptor is used only during setup. The blocking
	// master has separate read and write goroutines once the shell starts.
	fd := master.Fd()
	for _, op := range []struct {
		request uintptr
		value   unsafe.Pointer
	}{
		{syscall.TIOCSPTLCK, unsafe.Pointer(&unlock)},
		{syscall.TIOCGPTN, unsafe.Pointer(&number)},
		{syscall.TIOCSWINSZ, unsafe.Pointer(&size)},
	} {
		if _, _, errno := syscall.Syscall(syscall.SYS_IOCTL, fd, op.request, uintptr(op.value)); errno != 0 {
			master.Close()
			return nil, nil, errno
		}
	}
	slave, err := os.OpenFile(fmt.Sprintf("/dev/pts/%d", number), os.O_RDWR|syscall.O_NOCTTY, 0)
	if err != nil {
		master.Close()
		return nil, nil, err
	}
	return master, slave, nil
}

func restrict() error {
	// Linux prctl.h. The Go syscall package lacks these names on some
	// architectures. No-new-privs is per thread, inherited through exec.
	// Prevent the interactive user from reopening the supervisor's
	// descriptors via /proc. This does not block same-UID signals.
	if _, _, err := syscall.Syscall6(syscall.SYS_PRCTL, syscall.PR_SET_DUMPABLE, 0, 0, 0, 0, 0); err != 0 {
		return err
	}
	const childSubreaper, noNewPrivs = 36, 38
	for _, op := range []uintptr{childSubreaper, noNewPrivs} {
		if _, _, err := syscall.Syscall6(syscall.SYS_PRCTL, op, 1, 0, 0, 0, 0); err != 0 {
			return err
		}
	}
	return nil
}

// Job control means that killing a single process group misses background
// jobs. When the shell exits, this subreaper adopts its orphaned descendants.
// Signal only our direct children. No concurrent waiter can recycle a
// matched PID before this pass completes. Only ECHILD permits another
// launch. Same-UID code can still signal its own supervisor.
func reapJobs() bool {
	for end := time.Now().Add(time.Second); time.Now().Before(end); {
		pid, err := syscall.Wait4(-1, nil, syscall.WNOHANG, nil)
		if err == syscall.ECHILD {
			return true
		}
		if pid > 0 || err == syscall.EINTR {
			continue
		}
		if err != nil {
			return false
		}
		entries, err := os.ReadDir("/proc")
		if err != nil {
			return false
		}
		parent := []byte(fmt.Sprintf("\nPPid:\t%d\n", os.Getpid()))
		for _, entry := range entries {
			pid, err := strconv.Atoi(entry.Name())
			if err != nil || pid <= 1 {
				continue
			}
			status, err := os.ReadFile("/proc/" + entry.Name() + "/status")
			if err == nil && bytes.Contains(status, parent) {
				_ = syscall.Kill(pid, syscall.SIGKILL)
			}
		}
		time.Sleep(20 * time.Millisecond)
	}
	return false
}

func run(port *os.File, home string) bool {
	master, slave, err := openPTY()
	if err != nil {
		output(port, strings.NewReader("Cannot open PTY.\r\n"))
		return false
	}
	defer master.Close()
	// The D port indicates that sharing can be requested. Never open it,
	// probe /mac, or imply that a volume has already been granted.
	_, shareErr := os.Stat("/run/uc-D")
	_, inputErr := os.Stat("/shell/inputrc")
	cmd, greeting := homeSession(inputErr == nil, shareErr == nil, home)
	cmd.SysProcAttr = &syscall.SysProcAttr{Setsid: true, Setctty: true, Ctty: 0, Pdeathsig: syscall.SIGKILL}
	cmd.Stdin, cmd.Stdout, cmd.Stderr = slave, slave, slave
	err = cmd.Start()
	slave.Close()
	if err != nil {
		output(port, strings.NewReader("Cannot start shell.\r\n"))
		return false
	}
	keys := make(chan []byte, 64)
	hangup, drained, exited := make(chan struct{}), make(chan struct{}), make(chan struct{})
	var inputOK, outputOK bool
	written := make(chan struct{})
	go func() {
		defer close(hangup)
		inputOK = inputs(port, keys)
	}()
	go func() {
		defer close(written)
		for payload := range keys {
			select {
			case <-hangup:
				return
			default:
			}
			if _, err := master.Write(payload); err != nil {
				_ = cmd.Process.Kill()
				return
			}
		}
	}()
	go func() {
		defer close(drained)
		outputOK = output(port, io.MultiReader(strings.NewReader(greeting), master))
	}()
	go func() {
		_ = cmd.Wait()
		close(exited)
	}()
	detached := false
	select {
	case <-exited:
	case <-hangup:
		detached = true
		_ = cmd.Process.Kill()
		<-exited
	case <-drained:
		// The last slave may close just before a normal shell exit.
		select {
		case <-exited:
		case <-hangup:
			detached = true
			_ = cmd.Process.Kill()
			<-exited
		case <-time.After(time.Second):
			_ = cmd.Process.Kill()
			<-exited
		}
	}
	reaped := reapJobs()
	// A second generation must never share a reader, writer or child
	// with this one. Missing EOF, partial sends and lingering jobs all
	// retire the supervisor without an END marker.
	timeout := time.After(5 * time.Second)
	select {
	case <-drained:
	case <-timeout:
		return false
	}
	if home == "" {
		return false
	} // legacy one-shot session
	for _, done := range []chan struct{}{hangup, written} {
		select {
		case <-done:
		case <-timeout:
			return false
		}
	}
	return reaped && inputOK && outputOK && cmd.ProcessState != nil && (detached || cmd.ProcessState.Exited())
}

// The port is root-only and is never inherited by the PTY child. Drop
// privileges on every Go thread before reading a single command or key.
func openManaged(user, group string) (*os.File, error) {
	uid, e1 := strconv.Atoi(user)
	gid, e2 := strconv.Atoi(group)
	if os.Geteuid() != 0 || e1 != nil || e2 != nil || uid <= 0 || uid > 65534 || gid <= 0 || gid > 65534 {
		return nil, syscall.EPERM
	}
	port, err := os.OpenFile(portName, os.O_RDWR|syscall.O_CLOEXEC, 0)
	if err != nil {
		return nil, err
	}
	var stat syscall.Stat_t
	if syscall.Fstat(int(port.Fd()), &stat) != nil || stat.Uid != 0 ||
		stat.Mode&syscall.S_IFMT != syscall.S_IFCHR || stat.Mode&0777 != 0600 {
		port.Close()
		return nil, syscall.EPERM
	}
	if syscall.Setgroups(nil) != nil || syscall.Setresgid(gid, gid, gid) != nil ||
		syscall.Setresuid(uid, uid, uid) != nil || os.Getuid() != uid ||
		os.Geteuid() != uid || os.Getgid() != gid || os.Getegid() != gid {
		port.Close()
		return nil, syscall.EPERM
	}
	return port, nil
}

func main() {
	runtime.LockOSThread()
	reopen := len(os.Args) == 4 && os.Args[1] == "--managed"
	var port *os.File
	var err error
	if reopen {
		port, err = openManaged(os.Args[2], os.Args[3])
	} else if len(os.Args) == 1 && os.Geteuid() != 0 {
		port, err = os.OpenFile(portName, os.O_RDWR, 0)
	}
	if err != nil || port == nil || os.Geteuid() == 0 || os.Getuid() != os.Geteuid() || restrict() != nil {
		os.Exit(1)
	}
	defer port.Close()
	boot, err := os.ReadFile("/proc/sys/kernel/random/boot_id")
	if err != nil {
		return
	}
	if _, err := fmt.Fprintf(port, "HELLO T %d %d %s\n", os.Geteuid(), os.Getpid(), strings.TrimSpace(string(boot))); err != nil {
		return
	}
	if reopen {
		managed(port, func() bool {
			home, err := os.MkdirTemp("/tmp", "terminal-")
			if err != nil {
				return false
			}
			ok := run(port, home)
			return os.RemoveAll(home) == nil && ok
		})
	} else if startRequested(port) {
		run(port, "")
	}
}
