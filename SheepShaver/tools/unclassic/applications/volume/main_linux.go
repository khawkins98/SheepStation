// One disposable Linux boot. The launcher creates /mac mode 000 and
// passes the numeric UID and GID of the dedicated volumeapp user.
package main

import (
	"fmt"
	"io"
	"os"
	"strconv"
	"strings"
	"syscall"
)

func drop(uid, gid int) error {
	// All Go threads must lose privilege before the first FUSE request.
	// The static build uses the runtime's all-thread credential calls.
	const prSetNoNewPrivs = 38
	if _, _, e := syscall.AllThreadsSyscall6(syscall.SYS_PRCTL, prSetNoNewPrivs, 1, 0, 0, 0, 0); e != 0 {
		return e
	}
	if err := syscall.Setgroups([]int{}); err != nil {
		return err
	}
	if err := syscall.Setresgid(gid, gid, gid); err != nil {
		return err
	}
	if err := syscall.Setresuid(uid, uid, uid); err != nil {
		return err
	}
	if _, _, e := syscall.AllThreadsSyscall6(syscall.SYS_PRCTL, syscall.PR_SET_DUMPABLE, 0, 0, 0, 0, 0); e != 0 {
		return e
	}
	return nil
}

func serve(dev *os.File, s *server) error {
	buf := make([]byte, 128<<10)
	for {
		n, err := dev.Read(buf)
		if err != nil {
			return err
		}
		reply := s.dispatch(buf[:n])
		if reply == nil {
			continue
		}
		if _, err := dev.Write(reply); err != nil && !os.IsNotExist(err) {
			return err
		}
	}
}

func run() error {
	if len(os.Args) != 3 || os.Geteuid() != 0 {
		return syscall.EINVAL
	}
	uid, uerr := strconv.Atoi(os.Args[1])
	gid, gerr := strconv.Atoi(os.Args[2])
	if uerr != nil || gerr != nil || uid <= 0 || gid <= 0 || uid > 65535 || gid > 65535 {
		return syscall.EINVAL
	}
	boot, err := os.ReadFile("/proc/sys/kernel/random/boot_id")
	if err != nil {
		return err
	}
	port, err := os.OpenFile("/run/uc-D", os.O_RDWR, 0)
	if err != nil {
		return err
	}
	dev, err := os.OpenFile("/dev/fuse", os.O_RDWR, 0)
	if err != nil {
		return err
	}
	if _, err := fmt.Fprintf(port, "HELLO D %d %d %s\n", uid, os.Getpid(), strings.TrimSpace(string(boot))); err != nil {
		return err
	}

	// The mount is absent until the Classic user presses Share. No
	// names, options or paths are accepted during privileged setup.
	var start [1]byte
	if _, err := io.ReadFull(port, start[:]); err != nil || start[0] != '+' {
		return syscall.EACCES
	}
	options := fmt.Sprintf("fd=%d,rootmode=40777,user_id=%d,group_id=%d,allow_other,default_permissions,max_read=%d", dev.Fd(), uid, gid, maxIO)
	if err := syscall.Mount("Classic", "/mac", "fuse", syscall.MS_NOEXEC|syscall.MS_NODEV|syscall.MS_NOSUID, options); err != nil {
		return err
	}
	if err := drop(uid, gid); err != nil {
		return err
	}

	// Closing /dev/fuse by exiting breaks blocked callers even if a
	// serial write is hung. Never retry a mount during the same boot.
	done := make(chan error, 2)
	l := &link{port: port, replies: make(chan []byte), stop: func() { done <- nil }}
	go l.receive()
	go func() { done <- serve(dev, newServer(l.call)) }()
	return <-done
}

func main() {
	if err := run(); err != nil {
		fmt.Fprintln(os.Stderr, "Unclassic volume:", err)
		os.Exit(1)
	}
}
