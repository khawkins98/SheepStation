package main

import (
	"encoding/binary"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"time"
)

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
	wantResolved, rerr := filepath.EvalSymlinks(wantExe)
	if exe != wantExe && (rerr != nil || exe != wantResolved) {
		return fmt.Errorf("unexpected executable %q (want %q)", exe, wantExe)
	}
	return nil
}

func verifyFlatpakProc(procRoot string, pid int, flatpakID string, uid uint32) error {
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
	if exe == "" {
		return fmt.Errorf("empty exe link for pid %d", pid)
	}
	infoBytes, err := os.ReadFile(filepath.Join(procRoot, strconv.Itoa(pid), "root", ".flatpak-info"))
	if err != nil {
		return fmt.Errorf("verify flatpak info: %w", err)
	}
	wantLine := "name=" + flatpakID
	for _, line := range strings.Split(string(infoBytes), "\n") {
		if strings.TrimSpace(line) == wantLine {
			return nil
		}
	}
	return fmt.Errorf("pid %d flatpak info does not match %q", pid, flatpakID)
}

func verifySessionProc(procRoot string, pid int, spec ManifestApp, uid uint32) error {
	if spec.FlatpakID != "" {
		return verifyFlatpakProc(procRoot, pid, spec.FlatpakID, uid)
	}
	return verifyProcExe(procRoot, pid, spec.Executable, uid)
}

func wayvncMaxFPS() int {
	raw := strings.TrimSpace(os.Getenv("UC_MAX_FPS"))
	if raw == "" {
		return 30
	}
	v, err := strconv.Atoi(raw)
	if err != nil {
		return 30
	}
	if v < 1 {
		return 1
	}
	if v > 60 {
		return 60
	}
	return v
}

// WayvncArgs builds the private wayvnc argv with explicit output and frame-rate cap.
func WayvncArgs(wayvncCtl, wayvncSock string, maxFPS int) []string {
	if maxFPS < 1 {
		maxFPS = 1
	} else if maxFPS > 60 {
		maxFPS = 60
	}
	return []string{
		"--output=HEADLESS-1",
		fmt.Sprintf("--max-fps=%d", maxFPS),
		"--render-cursor",
		"--unix-socket",
		"-S", wayvncCtl,
		wayvncSock,
	}
}
