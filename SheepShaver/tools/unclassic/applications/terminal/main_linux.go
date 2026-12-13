// Single-use, non-root PTY in the disposable offline ARM64 companion.
// Only terminal input crosses the relay. The supervisor fixes the shell,
// working directory and environment independently of that input.
package main

import (
	"bytes"
	"fmt"
	"io"
	"os"
	"os/exec"
	"runtime"
	"strconv"
	"strings"
	"syscall"
	"time"
	"unsafe"
)

const portName = "/run/uc-T"
const banner = "Unclassic Terminal  /  Linux ARM64  /  Offline\r\n" +
	"Temporary session. Do not enter secrets. Quit ends this terminal.\r\n\r\n"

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
// matched PID before this pass completes. This is best effort in a
// disposable guest. Same-UID code can still signal its own supervisor.
func reapJobs() {
	for end := time.Now().Add(time.Second); time.Now().Before(end); {
		pid, err := syscall.Wait4(-1, nil, syscall.WNOHANG, nil)
		if err == syscall.ECHILD {
			return
		}
		if pid > 0 || err == syscall.EINTR {
			continue
		}
		entries, err := os.ReadDir("/proc")
		if err != nil {
			return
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
}

func run(port *os.File) {
	master, slave, err := openPTY()
	if err != nil {
		output(port, strings.NewReader("Cannot open PTY.\r\n"))
		return
	}
	defer master.Close()
	cmd := exec.Command("/bin/ash", "-i")
	greeting := banner
	if _, err := os.Stat("/shell/inputrc"); err == nil {
		cmd = exec.Command("/bin/bash", "--noprofile", "--norc", "-i")
		greeting += "Bash   Tab complete   Up match prefix   Ctrl-R search   Ctrl-L clear\r\n\r\n"
	}
	cmd.Dir = "/home/termapp"
	cmd.Env = []string{"HOME=" + cmd.Dir, "USER=termapp", "LOGNAME=termapp",
		"SHELL=" + cmd.Path, "PATH=/usr/bin:/bin:/usr/sbin:/sbin", "TERM=vt100"}
	if cmd.Path == "/bin/bash" {
		// Keep history in guest memory only. Mark colour escapes as
		// zero-width so Readline can place the cursor after a completion.
		cmd.Env = append(cmd.Env, "INPUTRC=/shell/inputrc", "HISTFILE=/dev/null",
			"HISTCONTROL=ignoreboth", "LC_ALL=C", "PS1=\\[\\e[34m\\]linux \\w\\[\\e[0m\\] $ ")
	} else {
		cmd.Env = append(cmd.Env, "PS1=linux $ ")
	}
	cmd.SysProcAttr = &syscall.SysProcAttr{Setsid: true, Setctty: true, Ctty: 0, Pdeathsig: syscall.SIGKILL}
	cmd.Stdin, cmd.Stdout, cmd.Stderr = slave, slave, slave
	err = cmd.Start()
	slave.Close()
	if err != nil {
		output(port, strings.NewReader("Cannot start shell.\r\n"))
		return
	}
	keys := make(chan []byte, 64)
	hangup, drained, exited := make(chan struct{}), make(chan struct{}), make(chan struct{})
	go func() {
		defer close(hangup)
		inputs(port, keys)
	}()
	go func() {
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
		output(port, io.MultiReader(strings.NewReader(greeting), master))
	}()
	go func() {
		_ = cmd.Wait()
		close(exited)
	}()
	select {
	case <-exited:
	case <-hangup:
		_ = cmd.Process.Kill()
		<-exited
	case <-drained:
		_ = cmd.Process.Kill()
		<-exited
	}
	reapJobs()
	// Allow pending PTY output and EOF to drain, but never let a stalled
	// Mac prevent the supervisor itself from exiting.
	select {
	case <-drained:
	case <-time.After(time.Second):
	}
}

func main() {
	runtime.LockOSThread()
	if os.Geteuid() == 0 || os.Getuid() != os.Geteuid() || restrict() != nil {
		os.Exit(1)
	}
	port, err := os.OpenFile(portName, os.O_RDWR, 0)
	if err != nil {
		os.Exit(1)
	}
	defer port.Close()
	boot, err := os.ReadFile("/proc/sys/kernel/random/boot_id")
	if err != nil {
		os.Exit(1)
	}
	if _, err := fmt.Fprintf(port, "HELLO T %d %d %s\n", os.Geteuid(), os.Getpid(), strings.TrimSpace(string(boot))); err != nil || !startRequested(port) {
		return
	}
	run(port)
}
