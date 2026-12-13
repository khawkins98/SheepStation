package main

import (
	"bytes"
	"math"
	"strings"
	"testing"
)

const scratchFile = ".gsf-save-0FuSZ3"
const creator = 1001

func createSave(t *testing.T, s *server, dir uint64) uint64 {
	t.Helper()
	name := []byte(scratchFile + "\x00")
	if _, e := s.operation(1, dir, name, creator); e != noEntry {
		t.Fatal(e)
	}
	b := make([]byte, 16)
	le.PutUint32(b[4:], 0100600)
	req := packet(35, dir, append(b, name...))
	le.PutUint32(req[24:], creator)
	reply := s.dispatch(req)
	if len(reply) != 160 || le.Uint32(reply[4:]) != 0 || le.Uint32(reply[116:]) != 0100600 || le.Uint32(reply[124:]) != creator || le.Uint32(reply[152:]) != 1 {
		t.Fatalf("bad scratch create %x", reply)
	}
	node := le.Uint64(reply[16:])
	if node < maxNodes {
		t.Fatal("scratch in regular node range")
	}
	return node
}

func ioPayload(off uint64, data []byte) []byte {
	b := make([]byte, 40)
	le.PutUint64(b[8:], off)
	le.PutUint32(b[16:], uint32(len(data)))
	return append(b, data...)
}

func renamePayload(op uint32, to uint64, src, dst string) []byte {
	b := make([]byte, 8)
	le.PutUint64(b, to)
	if op == 45 {
		b = append(b, 1, 0, 0, 0, 0, 0, 0, 0)
	}
	return append(b, src+"\x00"+dst+"\x00"...)
}

func noMac(t *testing.T) *server {
	t.Helper()
	return newServer(func(q request) (result, int) { t.Fatalf("forbidden request %+v", q); return result{}, denied })
}

func TestScratchPublish(t *testing.T) {
	for _, op := range []uint32{12, 45} {
		var written []byte
		var calls string
		s := newServer(func(q request) (result, int) {
			calls += string(q.op)
			if q.op == 'N' && q.path != "Docs/Sheet.gnumeric" {
				t.Fatal(q.path)
			}
			if q.op == 'A' {
				if q.path != "" || int(q.offset) != len(written) || int(q.length) != len(q.data) || q.length > maxIO {
					t.Fatal(q.offset, q.length)
				}
				written = append(written, q.data...)
			}
			return result{kind: file, size: uint32(len(written))}, 0
		})
		dir := s.intern("Docs")
		id := createSave(t, s, dir)
		data := bytes.Repeat([]byte{0xab}, maxIO)
		for _, write := range [][]byte{ioPayload(0, data), ioPayload(maxIO, []byte("ab")), ioPayload(0, []byte("b"))} {
			if out, e := s.operation(16, id, write, creator); e != 0 || int(le.Uint32(out)) != len(write)-40 {
				t.Fatal(e)
			}
		}
		got, e := s.operation(3, id, nil, creator)
		if e != 0 || le.Uint64(got[24:]) != maxIO+2 || le.Uint32(got[84:]) != creator {
			t.Fatal(got, e)
		}
		if got, e := s.operation(15, id, ioPayload(maxIO, []byte("abc"))[:40], creator); e != 0 || string(got) != "ab" {
			t.Fatal(got, e)
		}
		if _, e := s.operation(op, dir, renamePayload(op, dir, scratchFile, "Sheet.gnumeric"), creator); e != ioError {
			t.Fatal("published open scratch")
		}
		for _, closeOp := range []uint32{25, 18} {
			if _, e := s.operation(closeOp, id, nil, creator); e != 0 {
				t.Fatal(e)
			}
		}
		if calls != "" {
			t.Fatal("early publication")
		}
		if _, e := s.operation(op, dir, renamePayload(op, dir, scratchFile, "Sheet.gnumeric"), creator); e != 0 {
			t.Fatal(e)
		}
		data[0] = 'b'
		if calls != "NAAF" || !bytes.Equal(written, append(data, 'a', 'b')) || s.save != nil {
			t.Fatal(calls, len(written))
		}
		next := createSave(t, s, dir)
		if next == id {
			t.Fatal("recycled scratch inode")
		}
		if _, e := s.operation(16, id, ioPayload(0, []byte("z")), creator); e != noEntry {
			t.Fatal("stale handle")
		}
	}
}

func TestScratchConstraints(t *testing.T) {
	s := noMac(t)
	for _, name := range []string{".gsf-save-", ".gsf-save-ABC12", ".gsf-save-1234567", ".gsf-save-ab/c12", ".gsf-save-A\x00bcde", ".gsf-save-Abcde!", ".gsf-save-abc_00", ".GSF-save-aBC123", ".goutputstream-aBC123"} {
		if _, e := s.lookup("", []byte(name+"\x00"), true, creator); e != denied {
			t.Fatal(name, e)
		}
	}
	id := createSave(t, s, 1)
	if _, e := s.lookup("", []byte(scratchFile+"\x00"), true, creator); e != exists {
		t.Fatal(e)
	}
	if _, e := s.lookup("", []byte(".gsf-save-aaaaaA\x00"), true, creator); e != noSpace {
		t.Fatal(e)
	}
	other := s.intern("Docs")
	r := renamePayload(12, 1, scratchFile, "New")
	for _, op := range []uint32{10, 12, 45} {
		for i := 0; i < len(r); i++ {
			if _, e := s.operation(op, 1, r[:i], creator); e == 0 {
				t.Fatal("malformed", op, i)
			}
		}
	}
	for _, name := range []string{"", "..", ".driver", scratchFile, "a/b", "a:b", "a\\b", "a\x00b", strings.Repeat("x", 32)} {
		if _, e := s.operation(12, 1, renamePayload(12, 1, scratchFile, name), creator); e == 0 {
			t.Fatal(name)
		}
	}
	bad := renamePayload(45, 1, scratchFile, "New")
	bad[8] = 2 // RENAME_EXCHANGE
	for _, req := range []struct {
		op  uint32
		id  uint64
		b   []byte
		uid uint32
	}{
		{45, 1, bad, creator}, {12, other, r, creator}, {12, 1, renamePayload(12, other, scratchFile, "New"), creator},
		{12, 1, renamePayload(12, 1, "Doc", "New"), creator}, {12, 1, r, creator + 1},
		{10, 1, []byte("Doc\x00"), creator}, {10, 1, []byte(scratchFile + "\x00"), creator + 1},
		{20, id, make([]byte, 16), creator}, {16, id, ioPayload(0, []byte("x")), creator + 1},
		{15, id, ioPayload(0, nil), creator + 1}, {1, id, []byte("child\x00"), creator},
	} {
		if _, e := s.operation(req.op, req.id, req.b, req.uid); e != denied {
			t.Fatal(req.op, e)
		}
	}
	if _, e := s.operation(10, 1, []byte(scratchFile+"\x00"), creator); e != 0 || s.save != nil {
		t.Fatal(e)
	}
}

func TestScratchBounds(t *testing.T) {
	s := noMac(t)
	id := createSave(t, s, 1)
	for i := 0; i < maxScratch; i += maxIO {
		if _, e := s.operation(16, id, ioPayload(uint64(i), make([]byte, maxIO)), creator); e != 0 {
			t.Fatal(i, e)
		}
	}
	if _, e := s.operation(16, id, ioPayload(maxScratch, []byte{1}), creator); e != tooLarge {
		t.Fatal(e)
	}
	if _, e := s.operation(12, 1, renamePayload(12, 1, scratchFile, "New"), creator); e != ioError {
		t.Fatal(e)
	}
	for _, write := range [][]byte{ioPayload(1, []byte{1}), ioPayload(math.MaxUint64, []byte{1}), ioPayload(0, make([]byte, maxIO+1)), ioPayload(0, []byte{1})[:40]} {
		s = noMac(t)
		id = createSave(t, s, 1)
		if _, e := s.operation(16, id, write, creator); e == 0 {
			t.Fatal("bad write accepted")
		}
	}
}

func TestScratchFailures(t *testing.T) {
	for _, fail := range []struct {
		prefix string
		status int
	}{{"N", exists}, {"N", denied}, {"NA", ioError}, {"NAA", noSpace}, {"NAAF", ioError}} {
		calls := ""
		s := newServer(func(q request) (result, int) {
			calls += string(q.op)
			if calls == fail.prefix {
				return result{}, fail.status
			}
			return result{kind: file}, 0
		})
		id := createSave(t, s, 1)
		for _, off := range []uint64{0, maxIO} {
			if _, e := s.operation(16, id, ioPayload(off, make([]byte, maxIO)), creator); e != 0 {
				t.Fatal(e)
			}
		}
		if _, e := s.operation(25, id, nil, creator); e != 0 {
			t.Fatal(e)
		}
		if _, e := s.operation(12, 1, renamePayload(12, 1, scratchFile, "New"), creator); e != fail.status || calls != fail.prefix {
			t.Fatal(e, calls)
		}
		if _, e := s.operation(10, 1, []byte(scratchFile+"\x00"), creator); e != 0 || calls != fail.prefix {
			t.Fatal("attempted Mac rollback", e, calls)
		}
	}
}
