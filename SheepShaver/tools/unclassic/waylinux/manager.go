package main

import (
	"bufio"
	"errors"
	"fmt"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"syscall"
	"time"
)

// Each unprivileged manager owns exactly one duplex port. The helper
// inherits only pipes. A stopped child cannot write into its successor.
func manager(slot string) error {
	if (slot != "W" && slot != "C" && libraryApp(slot) == "") || os.Geteuid() == 0 {
		return errors.New("bad manager")
	}
	port, e := os.OpenFile("/run/uc-"+slot, os.O_RDWR, 0)
	if e != nil {
		return e
	}
	defer port.Close()
	boot, e := os.ReadFile("/proc/sys/kernel/random/boot_id")
	if e != nil {
		return e
	}
	if _, e = fmt.Fprintf(port, "HELLO %s %d %d %s\n", slot, os.Geteuid(), os.Getpid(), strings.TrimSpace(string(boot))); e != nil {
		return e
	}
	input := make(chan string, 8)
	go func() {
		defer close(input)
		scan := bufio.NewScanner(port)
		scan.Buffer(make([]byte, 64), 64)
		for scan.Scan() {
			input <- scan.Text()
		}
	}()
	for n := 1; n <= 12; n++ {
		start := fmt.Sprintf("GO %d", n)
		if <-input != start {
			return errors.New("unexpected launch generation")
		}
		if e := session(slot, n, input, port); e != nil {
			return e
		}
		if _, e := fmt.Fprintf(port, "\nEND %d\n", n); e != nil {
			return e
		}
	}
	return nil
}

// One statically assigned identity per Linux user. No field in a GO
// record may select an application, a command line or a profile directory.
func libraryApp(slot string) string {
	switch slot {
	case "M":
		return "mousepad"
	case "A":
		return "abiword"
	case "G":
		return "gnumeric"
	case "R":
		return "ristretto"
	}
	return ""
}

func libraryProfile(home string, css []byte, workspace bool) error {
	gtk := filepath.Join(home, ".config/gtk-3.0")
	if err := os.MkdirAll(gtk, 0700); err != nil {
		return err
	}
	if err := os.WriteFile(filepath.Join(gtk, "gtk.css"), css, 0600); err != nil {
		return err
	}
	if workspace {
		// The bookmark advertises the mount point. Only the independent
		// volume service can make a user-selected volume accessible.
		return os.WriteFile(filepath.Join(gtk, "bookmarks"), []byte("file:///mac Mac OS 9\n"), 0600)
	}
	return nil
}

func profile(slot, home string) error {
	if libraryApp(slot) != "" {
		css, err := os.ReadFile("/tmp/platinum.css")
		if err != nil {
			return err
		}
		_, err = os.Stat("/run/uc-D")
		if err != nil && !os.IsNotExist(err) {
			return err
		}
		return libraryProfile(home, css, err == nil)
	}
	if slot == "W" {
		js, e := os.ReadFile("/tmp/user.js")
		if e != nil {
			return e
		}
		if e = os.Mkdir(filepath.Join(home, "profile"), 0700); e != nil {
			return e
		}
		return os.WriteFile(filepath.Join(home, "profile/user.js"), js, 0600)
	}
	css, e := os.ReadFile("/tmp/gtk.css")
	if e != nil {
		return e
	}
	for _, d := range []string{"gtk-3.0", "galculator"} {
		if e = os.MkdirAll(filepath.Join(home, ".config", d), 0700); e != nil {
			return e
		}
	}
	if e = os.WriteFile(filepath.Join(home, ".config/gtk-3.0/gtk.css"), css, 0600); e != nil {
		return e
	}
	return os.WriteFile(filepath.Join(home, ".config/galculator/galculator.conf"), []byte("[general]\nshow_menu_bar=FALSE\n"), 0600)
}

// start.sh creates a private parent for each fixed document user. Never
// derive a launch root from the selected volume or a file chooser path.
func launchParent(slot string) string {
	if libraryApp(slot) != "" {
		return "/home/editor" + slot
	}
	return os.Getenv("HOME")
}

func launchHome(slot, dir string) string {
	if libraryApp(slot) != "" {
		return filepath.Join(dir, "Home")
	}
	return dir
}

func worker(slot, dir string) (*exec.Cmd, error) {
	var cmd *exec.Cmd
	home, runtime := launchHome(slot, dir), dir
	env := os.Environ()
	switch slot {
	case "W":
		cmd = exec.Command("/tmp/helper", "--rgb", "--browser")
	case "C":
		cmd = exec.Command("/tmp/helper", "--rgb")
	default:
		name := libraryApp(slot)
		if name == "" {
			return nil, errors.New("unknown worker")
		}
		// Keep compositor sockets and scratch files out of the Home
		// folder shown by GTK, but inside the same disposable launch.
		runtime = filepath.Join(dir, "run")
		tmp := filepath.Join(dir, "tmp")
		for _, path := range []string{home, runtime, tmp} {
			if err := os.Mkdir(path, 0700); err != nil {
				return nil, err
			}
		}
		// A bus shared across launches can redirect a single-instance app
		// into a stale compositor and leave thumbnail services behind.
		cmd = exec.Command("/usr/bin/dbus-run-session", "--", "/tmp/library-helper", "--managed", name)
		cmd.Dir = home
		// Inherited XDG overrides must not redirect private app state
		// outside this launch, especially onto a shared Mac volume.
		env = append(env, "PWD="+home, "TMPDIR="+tmp,
			"XDG_CONFIG_HOME="+filepath.Join(home, ".config"),
			"XDG_DATA_HOME="+filepath.Join(home, ".local/share"),
			"XDG_CACHE_HOME="+filepath.Join(home, ".cache"),
			"XDG_STATE_HOME="+filepath.Join(home, ".local/state"),
			"GSETTINGS_BACKEND=memory", "XDG_CURRENT_DESKTOP=XFCE")
	}
	cmd.SysProcAttr = &syscall.SysProcAttr{Setpgid: true}
	cmd.Env = append(env, "HOME="+home, "XDG_RUNTIME_DIR="+runtime)
	cmd.Stderr = os.Stderr
	return cmd, nil
}

func session(slot string, n int, input <-chan string, port io.Writer) error {
	dir, e := os.MkdirTemp(launchParent(slot), "launch-")
	if e != nil {
		return e
	}
	defer os.RemoveAll(dir) // best effort on error, verified on successful close
	cmd, e := worker(slot, dir)
	if e != nil {
		return e
	}
	if e = profile(slot, launchHome(slot, dir)); e != nil {
		return e
	}
	stdin, e := cmd.StdinPipe()
	if e != nil {
		return e
	}
	defer stdin.Close()
	r, w, e := os.Pipe()
	if e != nil {
		return e
	}
	defer r.Close()
	defer w.Close()
	cmd.Stdout = w
	if e = cmd.Start(); e != nil {
		return e
	}
	w.Close()
	pid := cmd.Process.Pid
	// Keep the leader unreaped until signalling its group. Even if it
	// exited early its numeric PID cannot have been reassigned.
	drained := make(chan error, 1)
	stopped := false
	cleanup := func() error {
		if stopped {
			return nil
		}
		stopped = true
		if err := syscall.Kill(-pid, syscall.SIGKILL); err != nil && err != syscall.ESRCH {
			return err
		}
		finished := make(chan error, 1)
		go func() { finished <- cmd.Wait() }()
		select {
		case <-finished:
		case <-time.After(3 * time.Second):
			return errors.New("worker timeout")
		}
		return nil
	}
	defer cleanup()
	if _, e = fmt.Fprintf(port, "START %d %d\n", n, pid); e != nil {
		return e
	}
	go func() { _, err := io.Copy(port, r); drained <- err }()
	stop := fmt.Sprintf("STOP %d", n)
	// A capped queue allows teardown even when an app stops reading.
	requests := make(chan string, 32)
	defer close(requests)
	go func() {
		for msg := range requests {
			if _, err := io.WriteString(stdin, msg+"\n"); err != nil {
				return
			}
		}
	}()
	for {
		select {
		case msg, ok := <-input:
			if !ok {
				return io.EOF
			}
			if msg == stop {
				if err := cleanup(); err != nil {
					return err
				}
				if drained != nil {
					select {
					case err := <-drained:
						if err != nil {
							return err
						}
					case <-time.After(4 * time.Second):
						return errors.New("undrained")
					}
				}
				if err := quietUID(); err != nil {
					return err
				}
				return os.RemoveAll(dir)
			}
			if msg == "" {
				continue
			}
			if !strings.HasPrefix(msg, "UW ") {
				return errors.New("invalid request")
			}
			select {
			case requests <- msg:
			default:
				return errors.New("input overflow")
			}
		case err := <-drained:
			if err != nil {
				return err
			}
			drained = nil
			if err := cleanup(); err != nil {
				return err
			}
			if _, err := fmt.Fprintf(port, "\nFAILED %d\n", n); err != nil {
				return err
			}
		}
	}
}

// No other service runs as this dedicated UID. A process which left the
// worker group must also be gone before its successor can start.
func quietUID() error {
	for tries := 0; tries < 40; tries++ {
		entries, err := os.ReadDir("/proc")
		if err != nil {
			return err
		}
		active := false
		for _, entry := range entries {
			pid := entry.Name()
			if pid[0] < '0' || pid[0] > '9' || pid == fmt.Sprint(os.Getpid()) {
				continue
			}
			data, err := os.ReadFile("/proc/" + pid + "/status")
			if os.IsNotExist(err) {
				continue
			}
			if err != nil {
				return err
			}
			status := "\n" + string(data)
			if strings.Contains(status, fmt.Sprintf("\nUid:\t%d\t", os.Geteuid())) && !strings.Contains(status, "\nState:\tZ") {
				active = true
				break
			}
		}
		if !active {
			return nil
		}
		time.Sleep(50 * time.Millisecond)
	}
	return errors.New("lingering application processes")
}
