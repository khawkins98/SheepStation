package main

import (
	"bytes"
	"encoding/hex"
	"io"
	"net"
	"strings"
	"testing"
	"time"
)

func packet(op uint32, node uint64, b []byte) []byte {
	h := make([]byte, 40)
	le.PutUint32(h, uint32(len(h)+len(b)))
	le.PutUint32(h[4:], op)
	le.PutUint64(h[8:], 812)
	le.PutUint64(h[16:], node)
	return append(h, b...)
}

func TestFUSE(t *testing.T) {
	var ops string
	s := newServer(func(q request) (result, int) {
		ops += string(q.op)
		switch q.op {
		case 'S':
			if q.path != "Documents" {
				t.Fatal(q)
			}
			return result{kind: directory}, 0
		case 'C', 'Z':
			if q.path != "Documents/Read Me" {
				t.Fatal(q)
			}
			return result{kind: file}, 0
		case 'W':
			if hex.EncodeToString(q.encode()) != "570000110000000000000003446f63756d656e74732f52656164204d6500ff61" {
				t.Fatalf("%x", q.encode())
			}
			return q.decode([]byte{0, 1, 0, 0, 0, 0, 0, 3})
		case 'R':
			if q.path != "Documents/Read Me" || q.length != 3 {
				t.Fatal(q)
			}
			return q.decode([]byte{0, 1, 0, 3, 0, 0, 0, 3, 0, 255, 'a'})
		}
		t.Fatal(q)
		return result{}, ioError
	})
	send := func(op uint32, node uint64, b []byte, size int) []byte {
		reply := s.dispatch(packet(op, node, b))
		if len(reply) != 16+size || int(le.Uint32(reply)) != len(reply) || le.Uint32(reply[4:]) != 0 || le.Uint64(reply[8:]) != 812 {
			t.Fatalf("bad op %d reply %x", op, reply)
		}
		return reply[16:]
	}
	init := send(26, 0, []byte{7, 0, 0, 0, 39, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}, 64)
	if le.Uint32(init[4:]) != 31 || le.Uint32(init[20:]) != 4096 {
		t.Fatal(init)
	}
	folder := send(1, 1, []byte("Documents\x00"), 128)
	if le.Uint64(folder) != 2 || le.Uint32(folder[100:]) != 0040777 {
		t.Fatal(folder)
	}
	create := make([]byte, 16)
	le.PutUint32(create[4:], 0100644)
	opened := send(35, 2, append(create, []byte("Read Me\x00")...), 144)
	if le.Uint64(opened) != 3 || le.Uint32(opened[136:]) != 1 {
		t.Fatal(opened)
	}
	read := make([]byte, 40)
	le.PutUint32(read[16:], 3)
	wr := send(16, 3, append(read, 0, 255, 'a'), 8)
	if le.Uint32(wr) != 3 {
		t.Fatal(wr)
	}
	for range 2 {
		if !bytes.Equal(send(15, 3, read, 3), []byte{0, 255, 'a'}) {
			t.Fatal("data fork changed")
		}
	}
	trunc := make([]byte, 88)
	le.PutUint32(trunc, 8|64)
	send(4, 3, trunc, 104)
	if ops != "SCWRRZ" {
		t.Fatal(ops)
	}
}

func TestBoundaries(t *testing.T) {
	s := newServer(func(q request) (result, int) { t.Fatalf("forbidden request %+v", q); return result{}, 0 })
	for _, name := range []string{"", ".", "..", ".driver", "a/b", "a:b", "z\x00b", "a\\b", "ø", strings.Repeat("x", 32)} {
		if _, e := s.operation(1, 1, append([]byte(name), 0), 0); e == 0 {
			t.Fatal(name)
		}
	}
	if _, ok := child(strings.Repeat("x", 511), "a"); ok {
		t.Fatal("path crossed wire limit")
	}
	for _, op := range []uint32{4, 5, 6, 8, 9, 10, 11, 12, 13, 16, 35, 45} {
		if _, e := s.operation(op, 1, nil, 0); e == 0 {
			t.Fatal(op)
		}
	}
	for n := 0; n < 40; n++ {
		if s.dispatch(make([]byte, n)) != nil {
			t.Fatal(n)
		}
	}
	if s.dispatch(packet(42, 0, nil)) != nil {
		t.Fatal("batch forget reply")
	}
	if _, e := s.operation(3, 998, nil, 0); e != ioError {
		t.Fatal(e)
	}
}

func TestListResume(t *testing.T) {
	s := newServer(func(q request) (result, int) {
		if q.op != 'L' || q.path != "" {
			t.Fatal(q)
		}
		switch q.offset {
		case listProbe:
			return result{}, endDirectory
		case 1:
			return result{}, denied
		case 2:
			return result{kind: file, data: []byte("abc")}, 0
		case 3:
			return result{}, endDirectory
		}
		t.Fatal(q)
		return result{}, ioError
	})
	first, e := s.list(1, "", 0, 64)
	if e != 0 || len(first) != 64 || le.Uint64(first[40:]) != 2 {
		t.Fatal(first, e)
	}
	next, e := s.list(1, "", 2, 64)
	if e != 0 || len(next) != 32 || le.Uint64(next[8:]) != 4 || string(next[24:27]) != "abc" {
		t.Fatal(next, e)
	}
	if last, e := s.list(1, "", 4, 64); e != 0 || len(last) != 0 {
		t.Fatal(last, e)
	}
}

func TestReplyBounds(t *testing.T) {
	q := request{op: 'R', path: "a", length: 1}
	for _, b := range [][]byte{{}, {0, 1, 0, 1, 0, 0, 0, 1}, {0, 2, 0, 0, 0, 0, 0, 0}, {0, 1, 0, 2, 0, 0, 0, 2, 3, 4}, {5, 0, 0, 0, 0, 0, 0, 0}} {
		if _, e := q.decode(b); e != ioError {
			t.Fatal(b, e)
		}
	}
	if _, e := q.decode([]byte{1, 0, 0, 0, 0, 0, 0, 0}); e != noEntry {
		t.Fatal(e)
	}
}

func TestIdleRevoke(t *testing.T) {
	a, b := net.Pipe()
	defer a.Close()
	defer b.Close()
	a.SetDeadline(time.Now().Add(time.Second * 3))
	b.SetDeadline(time.Now().Add(time.Second * 3))
	done := make(chan bool, 2)
	l := link{port: a, replies: make(chan []byte), stop: func() { done <- true }}
	go l.receive()
	got := make(chan int, 1)
	go func() { _, e := l.call(request{op: 'S'}); got <- e }()
	var buf [12]byte
	if _, err := io.ReadFull(b, buf[:]); err != nil || buf[0] != 'S' {
		t.Fatal(buf, err)
	}
	for _, c := range []byte{0, 2, 0, 0, 0, 0, 0, 0} {
		if _, err := b.Write([]byte{c}); err != nil {
			t.Fatal(err)
		}
	}
	select {
	case e := <-got:
		if e != 0 {
			t.Fatal(e)
		}
	case <-time.After(time.Second):
		t.Fatal("no reply")
	}
	if _, err := b.Write([]byte{'-'}); err != nil {
		t.Fatal(err)
	}
	select {
	case <-done:
	case <-time.After(time.Second):
		t.Fatal("mount survived revoke")
	}
}

func TestCaseInsensitiveIdentity(t *testing.T) {
	s := newServer(func(q request) (result, int) {
		switch q.op {
		case 'L':
			if q.offset == 1 {
				return result{kind: file, data: []byte("TeSt")}, 0
			}
			return result{}, endDirectory
		case 'S':
			if !strings.Contains(q.path, "/") {
				return result{kind: directory}, 0
			}
			return result{kind: file}, 0
		case 'R':
			if q.path != "Docs/Test" {
				t.Fatal("lost original case", q.path)
			}
			return result{kind: file}, 0
		}
		t.Fatal("unexpected mutation", q)
		return result{}, ioError
	})
	for _, pair := range [][2]string{{"Docs", "Test"}, {"DOCS", "test"}, {"docs", "TEST"}} {
		folder, e := s.lookup("", append([]byte(pair[0]), 0), false, 0)
		if e != 0 || le.Uint64(folder) != 2 {
			t.Fatal(folder, e)
		}
		f, e := s.lookup(pair[0], append([]byte(pair[1]), 0), false, 0)
		if e != 0 || le.Uint64(f) != 3 || le.Uint64(f[40:]) != 3 {
			t.Fatal(f, e)
		}
	}
	listing, e := s.list(2, "docs", 2, 4096)
	if e != 0 || le.Uint64(listing) != 3 || string(listing[24:28]) != "TeSt" {
		t.Fatal(listing, e)
	}
	subdir := s.intern("Docs/Subdir")
	listing, e = s.list(subdir, "DOCS/subdir", 1, 32)
	if e != 0 || le.Uint64(listing) != 2 {
		t.Fatal(listing, e)
	}
	if _, e = s.operation(15, 3, make([]byte, 40), 0); e != 0 {
		t.Fatal(e)
	}
}

func TestCreateAndTruncateGuards(t *testing.T) {
	mutations := 0
	s := newServer(func(q request) (result, int) {
		if q.op != 'Z' || q.path != "temp" {
			t.Fatal(q)
		}
		mutations++
		return result{kind: file}, 0
	})
	id := s.intern("temp")
	for _, mode := range []uint32{0644, 0040755, 0120777, 0060666} {
		b := make([]byte, 16)
		le.PutUint32(b[4:], mode)
		if _, e := s.operation(35, 1, append(b, []byte("bad\x00")...), 0); e != denied {
			t.Fatal(mode, e)
		}
	}
	for _, flags := range []uint32{8, 8 | 1<<9, 8 | 1<<5 | 1<<8 | 1<<10, 8 | 1<<6 | 1<<9 | 1<<11} {
		b := make([]byte, 88)
		le.PutUint32(b, flags)
		if _, e := s.operation(4, id, b, 0); e != 0 {
			t.Fatal(flags, e)
		}
		le.PutUint64(b[16:], 1)
		if _, e := s.operation(4, id, b, 0); e != denied {
			t.Fatal("nonzero size accepted")
		}
		le.PutUint64(b[16:], 0)
		le.PutUint32(b, flags|1)
		if _, e := s.operation(4, id, b, 0); e != denied {
			t.Fatal("mode accepted")
		}
	}
	if mutations != 4 {
		t.Fatal(mutations)
	}
}

func TestSync(t *testing.T) {
	for _, op := range []uint32{20, 30} {
		for _, status := range []int{0, denied, ioError} {
			called := 0
			s := newServer(func(q request) (result, int) {
				called++
				if q.op != 'F' || q.path != "" || len(q.encode()) != 12 {
					t.Fatal(q)
				}
				return result{}, status
			})
			if _, e := s.operation(op, 1, make([]byte, 16), 0); e != status || called != 1 {
				t.Fatal(op, e, called)
			}
		}
	}
	q := request{op: 'F'}
	if _, e := q.decode([]byte{0, directory, 0, 0, 0, 0, 0, 0}); e != 0 {
		t.Fatal(e)
	}
	if _, e := q.decode([]byte{0, file, 0, 0, 0, 0, 0, 0}); e != ioError {
		t.Fatal(e)
	}
}

func TestMutationReplies(t *testing.T) {
	for _, op := range []byte{'C', 'Z', 'N', 'W'} {
		q := request{op: op, path: "Doc"}
		for _, bad := range [][]byte{
			{0, directory, 0, 0, 0, 0, 0, 0},
			{0, file, 0, 1, 0, 0, 0, 0, 'x'},
		} {
			if _, e := q.decode(bad); e != ioError {
				t.Fatalf("%c accepted malformed success %x", op, bad)
			}
		}
		if op != 'W' {
			if _, e := q.decode([]byte{0, file, 0, 0, 0, 0, 0, 0}); e != 0 {
				t.Fatalf("%c rejected empty file", op)
			}
			if _, e := q.decode([]byte{0, file, 0, 0, 0, 0, 0, 1}); e != ioError {
				t.Fatalf("%c accepted nonempty file", op)
			}
		}
	}
	// A wrapped sum could otherwise match a short reported data fork.
	q := request{op: 'W', path: "Doc", offset: ^uint32(0), length: 1}
	if _, e := q.decode([]byte{0, file, 0, 0, 0, 0, 0, 0}); e != ioError {
		t.Fatal("accepted wrapped write end")
	}
}

func TestWriteAcknowledgement(t *testing.T) {
	// Write three bytes at offset four. The reported size can exceed
	// seven when replacing existing bytes, but cannot be smaller.
	for _, size := range []byte{6, 7, 8} {
		s := newServer(func(q request) (result, int) {
			return q.decode([]byte{0, file, 0, 0, 0, 0, 0, size})
		})
		reply := s.dispatch(packet(16, s.intern("Doc"), ioPayload(4, []byte("abc"))))
		if size < 7 {
			if len(reply) != 16 || int32(le.Uint32(reply[4:])) != -ioError {
				t.Fatalf("short write acknowledged by FUSE: %x", reply)
			}
		} else if len(reply) != 24 || le.Uint32(reply[4:]) != 0 || le.Uint32(reply[16:]) != 3 {
			t.Fatalf("valid write rejected at size %d: %x", size, reply)
		}
	}
}

func TestReadAcknowledgement(t *testing.T) {
	// All frames describe the same 500-byte fork. Linux must see a
	// short successful read only when the requested range reaches EOF.
	for _, tc := range []struct {
		offset, length, returned int
		want                     int
	}{
		{0, 500, 0, ioError},
		{0, 500, 499, ioError},
		{0, 500, 500, 0},
		{10, 4, 4, 0},
		{497, 10, 2, ioError},
		{497, 10, 3, 0},
		{497, 10, 4, ioError},
		{500, 10, 0, 0},
		{500, 10, 1, ioError},
		{501, 10, 0, 0},
		{501, 10, 1, ioError},
		{5, 0, 0, 0},
	} {
		s := newServer(func(q request) (result, int) {
			frame := make([]byte, 8+tc.returned)
			frame[1] = file
			be.PutUint16(frame[2:], uint16(tc.returned))
			be.PutUint32(frame[4:], 500)
			return q.decode(frame)
		})
		read := ioPayload(uint64(tc.offset), make([]byte, tc.length))[:40]
		reply := s.dispatch(packet(15, s.intern("Doc"), read))
		wantBytes := tc.returned
		if tc.want != 0 {
			wantBytes = 0
		}
		if len(reply) != 16+wantBytes || le.Uint32(reply[4:]) != uint32(-tc.want) {
			t.Errorf("%+v: got FUSE reply %d bytes, errno %d", tc, len(reply), -int32(le.Uint32(reply[4:])))
		}
	}
}
