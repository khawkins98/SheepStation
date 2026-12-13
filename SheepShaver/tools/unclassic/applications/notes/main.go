// Notes owns only the N port. Never interpret control bytes as shell input.
package main

import (
	"fmt"
	"os"
	"strings"
)

func main() {
	if os.Geteuid() == 0 {
		os.Exit(1)
	}
	port, err := os.OpenFile("/run/uc-N", os.O_RDWR, 0)
	if err != nil {
		os.Exit(1)
	}
	defer port.Close()
	boot, err := os.ReadFile("/proc/sys/kernel/random/boot_id")
	if err != nil {
		return
	}
	if _, err = fmt.Fprintf(port, "HELLO N %d %d %s\n", os.Geteuid(), os.Getpid(), strings.TrimSpace(string(boot))); err != nil {
		return
	}
	serve(port, port)
}
