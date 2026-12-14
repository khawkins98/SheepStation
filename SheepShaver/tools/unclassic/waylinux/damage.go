package main

import (
	"bufio"
	"bytes"
	"compress/zlib"
	"encoding/base64"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"net"
	"os"
	"path/filepath"
	"syscall"
	"time"
)

// Disposable, trusted single-output Sway. Use v2 copy_with_damage and one
// fixed-size XRGB/ARGB8888 shm buffer. Nothing maps outside this Linux VM.
const bytesPerFrame = width * height * 4

func createBuffer(c *net.UnixConn, format uint32) (*os.File, error) {
	f, err := os.CreateTemp(os.Getenv("XDG_RUNTIME_DIR"), "pixels-*")
	if err != nil {
		return nil, err
	}
	if err = os.Remove(f.Name()); err != nil {
		f.Close()
		return nil, err
	}
	if err = f.Truncate(bytesPerFrame); err != nil {
		f.Close()
		return nil, err
	}
	var packet bytes.Buffer
	request(&packet, 5, 0, 7, bytesPerFrame)
	rights := syscall.UnixRights(int(f.Fd()))
	n, o, err := c.WriteMsgUnix(packet.Bytes(), rights, nil)
	if err != nil || n != packet.Len() || o != len(rights) {
		f.Close()
		return nil, fmt.Errorf("pool creation %v", err)
	}
	err = request(c, 7, 0, 8, 0, width, height, width*4, format)
	if err != nil {
		f.Close()
		return nil, err
	}
	return f, nil
}

// A dedicated output is valid only when all mapped views belong to the
// approved process. Floating dialogs are part of that application. The
// active node is captured per frame to invalidate queued stale input.
type focusInfo struct {
	ID              uint64
	Tiled, Floating int
}

// Single-view workers validate their one process at dispatch. Trials
// also bind every image to the focused view on both sides of capture.
func captureFocus(pid int) (focusInfo, bool) {
	if trackViews {
		return active(pid)
	}
	return focusInfo{}, true
}

type update struct {
	focus focusInfo
	px    []byte
	rects int
	err   error
}

var lostView = errors.New("unowned output")

// IDs 1–5 are permanent bindings, 7 and 8 the shm pool and buffer.
// Alternate two frame IDs so destroy and the next capture can be sent
// together. Only wl_display.delete_id permits reuse, never frame.ready.
// This private connection destroys no other objects during capture.
type frameIDs struct {
	current, retiring uint32
}

// Called initially and only after sending destroy for the current frame.
func (ids *frameIDs) next() (uint32, error) {
	if ids.retiring != 0 {
		return 0, fmt.Errorf("missing delete_id for frame %d", ids.retiring)
	}
	ids.retiring = ids.current
	if ids.current == 6 {
		ids.current = 9
	} else {
		ids.current = 6
	}
	return ids.current, nil
}

func (ids *frameIDs) frameEvent(obj uint32, op uint16, b []byte) (bool, error) {
	switch obj {
	case 1: // wl_display
		if op == 0 {
			return false, fmt.Errorf("Wayland error %q", b)
		}
		if op != 1 || len(b) != 4 || ids.retiring == 0 || binary.NativeEndian.Uint32(b) != ids.retiring {
			return false, fmt.Errorf("unexpected Wayland delete_id")
		}
		ids.retiring = 0
		return false, nil
	case 2, 3, 4, 5, 7, 8:
		return false, nil // e.g. wl_buffer.release
	}
	if obj != ids.current {
		return false, fmt.Errorf("unexpected screencopy object %d", obj)
	}
	return true, nil
}

func damage(c *net.UnixConn, pid int, stop chan struct{}, events chan update) error {
	if err := bind(c, "zwlr_screencopy_manager_v1", "wl_output", "wl_shm"); err != nil {
		return err
	}
	var f *os.File
	var format uint32
	raw := make([]byte, bytesPerFrame)
	fresh := false
	var ids frameIDs
	for {
		id, err := ids.next()
		if err != nil {
			return err
		}
		if err := request(c, 3, 0, id, 0, 4); err != nil {
			return err
		}
		var ev update
		var copied bool
		var before focusInfo
		var ok bool
		for {
			var hdr [8]byte
			if _, err := io.ReadFull(c, hdr[:]); err != nil {
				return err
			}
			u := binary.NativeEndian.Uint32
			obj, tag := u(hdr[:]), u(hdr[4:])
			size := int(tag>>16) - 8
			if size < 0 || size%4 != 0 {
				return fmt.Errorf("bad size")
			}
			b := make([]byte, size)
			if _, err := io.ReadFull(c, b); err != nil {
				return err
			}
			current, err := ids.frameEvent(obj, uint16(tag), b)
			if err != nil {
				return err
			}
			if !current {
				continue
			}
			switch uint16(tag) {
			case 0:
				if len(b) != 16 || u(b) > 1 || u(b[4:]) != width || u(b[8:]) != height || u(b[12:]) != width*4 {
					return fmt.Errorf("unexpected buffer %x", b)
				}
				if f == nil {
					format = u(b)
					var err error
					f, err = createBuffer(c, format)
					if err != nil {
						return err
					}
					defer f.Close()
				}
				if format != u(b) || copied {
					return fmt.Errorf("invalid buffer state")
				}
				// copy_with_damage can wait across a dialog opening. Compare the
				// selected view on either side of the actual screencopy and force an
				// immediate recapture after a transition, even if pixels stop changing.
				before, ok = captureFocus(pid)
				if !ok {
					return fmt.Errorf("%w before capture", lostView)
				}
				op := uint32(2)
				if fresh {
					op = 0
				}
				if err := request(c, id, op, 8); err != nil {
					return err
				}
				copied = true
			case 1:
				if len(b) != 4 || u(b) != 0 {
					return fmt.Errorf("unsupported flags %x", b)
				}
			case 2:
				if !copied {
					return fmt.Errorf("premature ready")
				}
				ev.focus, ok = captureFocus(pid)
				if !ok {
					return fmt.Errorf("%w after capture", lostView)
				}
				fresh = ev.focus != before
				if fresh {
					if err := request(c, id, 1); err != nil {
						return err
					}
					goto next
				}
				if _, err := f.ReadAt(raw, 0); err != nil {
					return err
				}
				ev.px = make([]byte, width*height*3)
				for i := 0; i < width*height; i++ {
					src, dst := raw[i*4:], ev.px[i*3:]
					dst[0], dst[1], dst[2] = src[2], src[1], src[0]
				}

				if err := request(c, id, 1); err != nil {
					return err
				}
				select {
				case events <- ev:
				case <-stop:
					return nil
				}
				goto next
			case 3:
				return fmt.Errorf("screencopy failed")
			case 4:
				ev.rects++
			}
		}
	next:
	}
}

// A nil done channel disables exit reporting for the browser, calculator
// and standalone editor. The managed editor publishes err by closing done.
type appExit struct {
	done chan struct{}
	err  error
}

func (x *appExit) finish(cause error, pid int, g *gate, cmds <-chan string, failed <-chan error, out io.Writer) error {
	if x.done == nil || !errors.Is(cause, lostView) {
		return cause
	}
	// The compositor can remove the final view just before the process
	// exits. Never infer success from a lost view, EOF or a Quit command.
	select {
	case <-x.done:
		if x.err != nil {
			return x.err
		}
	case <-time.After(2 * time.Second):
		return cause
	}

	// The encoder writes asynchronously. Its final image must have
	// reached Classic and been acknowledged before another record can
	// share this pipe. Discard any late input without dispatching it.
	for g.pending {
		select {
		case err := <-failed:
			return err
		case cmd, ok := <-cmds:
			if !ok {
				return io.ErrUnexpectedEOF
			}
			if !g.ack(cmd) {
				if verb, _, _ := parse(cmd, true); verb == "" {
					return errors.New("invalid command at exit")
				}
			}
		}
	}
	// A queued disconnect or failed encoder takes precedence even if
	// Wait was ready in the same dispatcher turn.
drain:
	for {
		select {
		case err := <-failed:
			return err
		case cmd, ok := <-cmds:
			if !ok {
				return io.ErrUnexpectedEOF
			}
			if verb, _, _ := parse(cmd, true); verb == "" {
				return errors.New("unexpected command after credit")
			}
		default:
			break drain
		}
	}
	if g.seq == 0 {
		return errors.New("exit without a frame")
	}
	if _, err := fmt.Fprintf(out, "UE CLOSED %d\n", pid); err != nil {
		return err
	}
	// The host sends STOP to the manager, which retires the process group.
	// Returning early would race that barrier and turn stdout EOF into FAILED.
	for range cmds {
	}
	return io.EOF
}

// Owned by one encoder goroutine. Reuse scratch space across writes, but
// finish each zlib stream: the receiver decodes every credited frame alone.
type frameEncoder struct {
	compressed bytes.Buffer
	z          *zlib.Writer
	record     []byte
}

func (e *frameEncoder) encode(out io.Writer, pid int, px []byte, rev uint32, f focusInfo) error {
	if rev == 0 || len(px) != width*height*3 {
		return fmt.Errorf("bad RGB frame")
	}
	e.compressed.Reset()
	if e.z == nil {
		z, err := zlib.NewWriterLevel(&e.compressed, zlib.BestSpeed)
		if err != nil {
			return err
		}
		e.z = z
	} else {
		e.z.Reset(&e.compressed)
	}
	if _, err := e.z.Write(px); err != nil {
		return err
	}
	if err := e.z.Close(); err != nil {
		return err
	}

	line := e.record[:0]
	if trackViews {
		line = fmt.Appendf(line, "UT %d %d %d %d %d\n", rev, pid, f.ID, f.Tiled, f.Floating)
	}
	line = fmt.Appendf(line, "UR %d ", rev)
	line = base64.StdEncoding.AppendEncode(line, e.compressed.Bytes())
	e.record = append(line, '\n')
	n, err := out.Write(e.record)
	if err == nil && n != len(e.record) {
		return io.ErrShortWrite
	}
	return err
}

// Do not put an image on the console during the login handoff. The first
// explicit GET subscribes to damage events. Every subsequent GET sends the
// most recently completed frame even when its pixels have not changed.
func colourServe(ptr, keyboard net.Conn, pid int, in io.Reader, out io.Writer, exit *appExit) error {
	reader := bufio.NewScanner(in)
	reader.Buffer(make([]byte, 64), 64)
	if !reader.Scan() || reader.Text() != "UW GET 0 0" || !focused(pid) {
		return fmt.Errorf("expected initial GET")
	}
	path := filepath.Join(os.Getenv("XDG_RUNTIME_DIR"), os.Getenv("WAYLAND_DISPLAY"))
	c, err := net.DialUnix("unix", nil, &net.UnixAddr{Name: path, Net: "unix"})
	if err != nil {
		return err
	}
	defer c.Close()
	stop := make(chan struct{})
	defer close(stop)
	events := make(chan update, 1)
	go func() {
		if err := damage(c, pid, stop, events); err != nil {
			select {
			case events <- update{err: err}:
			case <-stop:
			}
		}
	}()

	// Exactly one frame may be outstanding. The worker may block on
	// VirtIO, but Linux still accepts keyboard and pointer commands.
	type job struct {
		px  []byte
		rev uint32
		f   focusInfo
	}
	work := make(chan job, 1)
	failed := make(chan error, 1)
	go func() {
		var encoder frameEncoder
		for {
			select {
			case <-stop:
				return
			case j := <-work:
				if err := encoder.encode(out, pid, j.px, j.rev, j.f); err != nil {
					failed <- err
					return
				}
			}
		}
	}()
	var g gate
	var latest, pending, drawn focusInfo
	send := func() error {
		px, seq, err := g.take()
		if err != nil {
			return err
		}
		if px != nil {
			select {
			case work <- job{px, seq, latest}:
				pending = latest
			default:
				return fmt.Errorf("worker occupied")
			}
		}
		return nil
	}
	first := <-events
	if first.err != nil {
		return first.err
	}
	latest, ok := active(pid)
	if !ok || latest != first.focus {
		return fmt.Errorf("unexpected focus")
	}
	g.latest = first.px
	if err := send(); err != nil {
		return err
	}
	cmds := make(chan string)
	go func() {
		defer close(cmds)
		for reader.Scan() {
			select {
			case cmds <- reader.Text():
			case <-stop:
				return
			}
		}
	}()
	finish := func(err error) error {
		return exit.finish(err, pid, &g, cmds, failed, out)
	}
	for {
		select {
		case <-exit.done:
			return finish(lostView)
		case ev := <-events:
			if ev.err != nil {
				return finish(ev.err)
			}
			f, ok := active(pid)
			if !ok {
				return finish(fmt.Errorf("%w: unexpected focus", lostView))
			}
			// An image queued while the dispatcher was occupied must never
			// be relabelled with the new focus or grant input to that target.
			if ev.focus != f {
				continue
			}
			if f != latest {
				g.refresh = true
			}
			latest = f
			g.latest = ev.px
			if err := send(); err != nil {
				return err
			}
		case err := <-failed:
			return err
		case cmd, ok := <-cmds:
			if !ok {
				return reader.Err()
			}
			if g.ack(cmd) {
				drawn = pending
				cur, valid := active(pid)
				if !valid {
					return finish(fmt.Errorf("%w: target changed", lostView))
				}
				if !latest.current(cur) {
					drawn = focusInfo{}
					continue
				}
				if cur != drawn {
					drawn = focusInfo{}
				}
				if err := send(); err != nil {
					return err
				}
				continue
			}
			verb, args, key := parse(cmd, keyboard != nil)
			if verb == "" {
				return fmt.Errorf("bad command")
			}
			f, valid := active(pid)
			if !valid {
				return finish(fmt.Errorf("%w: unexpected target", lostView))
			}
			switch verb {
			case "GET":
				if !latest.current(f) {
					drawn = focusInfo{}
					continue
				}
				g.refresh = true
				err = send()
			case "KEY", "CLICK":
				if !drawn.current(f) {
					continue
				}
				err = deliver(ptr, keyboard, verb, args, key)
			default:
				return fmt.Errorf("bad command")
			}
			if err != nil {
				return err
			}
		}
	}
}

// Only whole snapshots are replaceable. The host compares successive
// transmitted images, so dropped intermediate damage cannot leave holes.
type gate struct {
	latest, sent     []byte
	pending, refresh bool
	seq              uint32
}

func (g *gate) ack(cmd string) bool {
	if !g.pending || cmd != fmt.Sprintf("UW ACK %d 0", g.seq) {
		return false
	}
	g.pending = false
	return true
}
func (g *gate) take() ([]byte, uint32, error) {
	if g.pending || (!g.refresh && bytes.Equal(g.latest, g.sent)) {
		return nil, 0, nil
	}
	if g.seq == 0xffffffff || len(g.latest) != width*height*3 {
		return nil, 0, fmt.Errorf("bad snapshot")
	}
	g.pending = true
	g.refresh = false
	g.seq++
	g.sent = g.latest
	return g.sent, g.seq, nil
}

// Galculator has no keyboard device. Each approved shortcut maps to a
// button on this exact fixed layout. A missing Firefox key must never
// fall back to a click. Only the dispatcher validates the guest focus.
func deliver(ptr, keyboard net.Conn, verb string, pos point, key stroke) error {
	switch {
	case verb == "KEY" && keyboard != nil:
		return press(keyboard, key)
	case verb == "CLICK" || (verb == "KEY" && keyboard == nil):
		return click(ptr, pos.x, pos.y)
	default:
		return fmt.Errorf("unexpected input")
	}
}
