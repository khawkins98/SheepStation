// Unclassic runs as rdinit in a disposable, offline ARM64 Linux VM.
package main

import (
	"os"
	"syscall"
	"unsafe"
)

func configureConsole() bool {
	// The kernel opens /dev/console for init. Cooked mode echoes requests,
	// transforms line endings, and interprets control characters as signals.
	// This VM has one console owner for its entire lifetime.
	var tty syscall.Termios
	fd := os.Stdin.Fd()
	if _, _, err := syscall.Syscall(syscall.SYS_IOCTL, fd, syscall.TCGETS, uintptr(unsafe.Pointer(&tty))); err != 0 {
		return false
	}
	tty.Iflag, tty.Oflag, tty.Lflag = 0, 0, 0
	tty.Cc[syscall.VMIN], tty.Cc[syscall.VTIME] = 1, 0
	if _, _, err := syscall.Syscall(syscall.SYS_IOCTL, fd, syscall.TCSETS, uintptr(unsafe.Pointer(&tty))); err != 0 {
		return false
	}
	return true
}

func main() {
	if configureConsole() {
		serve(os.Stdin, os.Stdout)
	}
	// Exiting PID 1 panics Linux. A closed console ends this session.
	for {
		syscall.Pause()
	}
}
