package main

import (
	"bytes"
	"fmt"
	"math"
	"strings"
	"testing"
)

const scratchFile = ".gsf-save-0FuSZ3"
const creator = 1001

func createSave(t *testing.T, s *server, dir uint64) uint64 {
	t.Helper()
	return createFor(t, s, dir, scratchFile, creator)
}

func createFor(t *testing.T, s *server, dir uint64, leaf string, uid uint32) uint64 {
	t.Helper()
	name := []byte(leaf + "\x00")
	if _, e := s.operation(1, dir, name, uid); e != noEntry {
		t.Fatal(e)
	}
	b := make([]byte, 16)
	le.PutUint32(b[4:], 0100600)
	req := packet(35, dir, append(b, name...))
	le.PutUint32(req[24:], uid)
	reply := s.dispatch(req)
	if len(reply) != 160 || le.Uint32(reply[4:]) != 0 || le.Uint32(reply[116:]) != 0100600 || le.Uint32(reply[124:]) != uid || le.Uint32(reply[152:]) != 1 {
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
		if calls != "NAAF" || !bytes.Equal(written, append(data, 'a', 'b')) || len(s.saves) != 0 {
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
	if _, e := s.operation(10, 1, []byte(scratchFile+"\x00"), creator); e != 0 || len(s.saves) != 0 {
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

func TestInterleavedSaves(t *testing.T) {
	const other = creator + 1
	const second = ".gsf-save-aBC123"
	var events []string
	s := newServer(func(q request) (result, int) {
		events = append(events, string(q.op)+q.path+string(q.data))
		return result{kind: file}, 0
	})
	dir := s.intern("Docs")
	a := createSave(t, s, dir)
	b := createFor(t, s, dir, second, other)
	if a == b {
		t.Fatal("two users received one node")
	}
	if out, e := s.lookup("Docs", []byte(scratchFile+"\x00"), false, creator); e != 0 || le.Uint64(out) != a {
		t.Fatal("older lookup changed after another user's create", e)
	}
	for _, req := range []struct {
		op   uint32
		node uint64
		body []byte
		uid  uint32
		want int
	}{
		{16, a, ioPayload(0, []byte("first")), creator, 0},
		{16, b, ioPayload(0, []byte("other")), other, 0},
		{25, b, nil, other, 0},
		{18, b, nil, other, 0},
		{16, a, ioPayload(5, []byte("!")), creator, 0},
		{25, a, nil, creator, 0},
		{12, dir, renamePayload(12, dir, second, "Hijack"), creator, denied},
		{45, dir, renamePayload(45, dir, scratchFile, "Doc.abw"), creator, 0},
	} {
		if _, e := s.operation(req.op, req.node, req.body, req.uid); e != req.want {
			t.Fatalf("op %d node %d uid %d: %d", req.op, req.node, req.uid, e)
		}
	}
	// The kernel can deliver RELEASE after a successful FLUSH and
	// rename, even after the same application starts saving again.
	next := createSave(t, s, dir)
	if _, e := s.operation(16, a, ioPayload(0, []byte("late")), creator); e != noEntry {
		t.Fatal("retired WRITE addressed an active file", e)
	}
	if _, e := s.operation(18, a, nil, creator); e != noEntry {
		t.Fatal("retired RELEASE addressed an active file", e)
	}
	if _, e := s.operation(16, next, ioPayload(0, []byte("new")), creator); e != 0 {
		t.Fatal("delayed RELEASE closed the new file", e)
	}
	if _, e := s.operation(12, dir, renamePayload(12, dir, second, "Sheet.gnumeric"), other); e != 0 {
		t.Fatal(e)
	}
	if got := strings.Join(events, " "); got != "NDocs/Doc.abw Afirst! F NDocs/Sheet.gnumeric Aother F" {
		t.Fatal(got)
	}
}

func TestPrivateScratchNamespace(t *testing.T) {
	s := noMac(t)
	id := createSave(t, s, 1)
	name := []byte(scratchFile + "\x00")
	if _, e := s.lookup("", name, true, creator+1); e != exists {
		t.Fatal("one path cannot have two owners", e)
	}
	if _, e := s.lookup("", name, false, creator+1); e != denied {
		t.Fatal("foreign lookup", e)
	}
	for _, op := range []uint32{3, 15, 16, 25, 18} {
		if _, e := s.operation(op, id, ioPayload(0, []byte("x")), creator+1); e != denied {
			t.Fatal("foreign node request", op, e)
		}
	}
	if _, e := s.operation(12, 1, renamePayload(12, 1, scratchFile, "Doc"), creator); e != ioError {
		t.Fatal("foreign close permitted publication", e)
	}
	if _, e := s.operation(16, id, ioPayload(0, []byte("x")), creator); e != 0 {
		t.Fatal("foreign request poisoned owner's save", e)
	}
	// Names in separate directories remain independent.
	createFor(t, s, s.intern("Docs"), scratchFile, creator+1)
}

func TestScratchQuota(t *testing.T) {
	s := noMac(t)
	for i := 0; i < maxSaves; i++ {
		createFor(t, s, 1, fmt.Sprintf(".gsf-save-%06d", i), creator+uint32(i))
	}
	if len(s.saves) > 8 {
		t.Fatal("exceeded eight concurrent users")
	}
	if _, e := s.lookup("", []byte(scratchFile+"\x00"), true, creator+maxSaves); e != noSpace {
		t.Fatal("exceeded aggregate limit", e)
	}
	if _, e := s.operation(10, 1, []byte(".gsf-save-000000\x00"), creator); e != 0 {
		t.Fatal(e)
	}
	createFor(t, s, 1, scratchFile, creator+maxSaves)
	if len(s.saves) != maxSaves {
		t.Fatal("wrong number of occupied slots")
	}
}

func TestReclaimOnlyReleasedFailedWrites(t *testing.T) {
	const replacement = ".gsf-save-ABC123"
	for _, failed := range []bool{false, true} {
		s := noMac(t)
		id := createSave(t, s, 1)
		if failed {
			if _, e := s.operation(16, id, nil, creator); e != denied {
				t.Fatal(e)
			}
		}
		want := 0
		if failed {
			want = ioError
		}
		if _, e := s.operation(25, id, nil, creator); e != want || !s.saves[id].closed {
			t.Fatalf("FLUSH after failed=%v: errno %d, closed %v", failed, e, s.saves[id].closed)
		}
		if _, e := s.lookup("", []byte(replacement+"\x00"), true, creator); e != noSpace {
			t.Fatal("FLUSH may precede the final RELEASE", e)
		}
		if _, e := s.operation(18, id, nil, creator); e != 0 {
			t.Fatal(e)
		}
		if !failed {
			if _, e := s.lookup("", []byte(replacement+"\x00"), true, creator); e != noSpace {
				t.Fatal("closed output still awaits rename", e)
			}
			continue
		}
		if _, e := s.operation(12, 1, renamePayload(12, 1, scratchFile, "Doc"), creator); e != ioError {
			t.Fatal("published partial file", e)
		}
		next := createFor(t, s, 1, replacement, creator)
		if len(s.saves) != 1 || next == id || s.saves[id] != nil {
			t.Fatal("failed file was not retired")
		}
	}
}

func TestKernelScratchRelease(t *testing.T) {
	s := noMac(t)
	id := createSave(t, s, 1)
	// Linux fuse_release_in carries fh, open flags, release flags and
	// lock owner. The kernel supplies no process credentials on release.
	release := make([]byte, 24)
	le.PutUint32(release[8:], 2) // O_RDWR
	check := func(req []byte, want int) {
		t.Helper()
		reply := s.dispatch(req)
		if len(reply) != 16 || le.Uint32(reply[4:]) != uint32(-want) {
			t.Fatalf("op %d: reply %x, expected errno %d", le.Uint32(req[4:]), reply, want)
		}
	}
	for _, offset := range []int{24, 28, 32} {
		req := packet(18, id, release)
		le.PutUint32(req[offset:], creator+1)
		check(req, denied)
	}
	check(packet(18, id, release[:23]), invalid)
	check(packet(18, id, append(release, 0)), invalid)
	wrongHandle := packet(18, id, release)
	le.PutUint64(wrongHandle[40:], 1)
	check(wrongHandle, invalid)
	check(packet(25, id, make([]byte, 24)), denied)
	check(packet(15, id, ioPayload(0, nil)), denied)
	check(packet(16, id, ioPayload(0, []byte("x"))), denied)
	check(packet(12, 1, renamePayload(12, 1, scratchFile, "Doc")), denied)
	if s.saves[id].closed || s.saves[id].failed {
		t.Fatal("invalid packet changed owner's save")
	}

	// Simulate a failed write followed by close(2), then another Save As.
	write := packet(16, id, ioPayload(1, []byte("x")))
	le.PutUint32(write[24:], creator)
	check(write, tooLarge)
	flush := packet(25, id, make([]byte, 24))
	le.PutUint32(flush[24:], creator)
	check(flush, ioError)
	check(flush, ioError) // A second close must not mask the failed write.
	if s.saves[id].released {
		t.Fatal("FLUSH retired the final handle")
	}
	check(packet(18, id, release), 0)
	next := createFor(t, s, 1, ".gsf-save-abc987", creator)
	check(packet(18, id, release), noEntry)
	if _, e := s.operation(16, next, ioPayload(0, []byte("good")), creator); e != 0 {
		t.Fatal("delayed kernel RELEASE affected replacement", e)
	}
}

func TestWriteAfterFlushCannotPublish(t *testing.T) {
	s := noMac(t)
	id := createSave(t, s, 1)
	if _, e := s.operation(25, id, nil, creator); e != 0 {
		t.Fatal(e)
	}
	if _, e := s.operation(16, id, ioPayload(0, []byte{1}), creator); e != ioError {
		t.Fatal("late write must report an I/O failure", e)
	}
	if _, e := s.operation(25, id, nil, creator); e != ioError {
		t.Fatal("second close hid a failed write", e)
	}
	if _, e := s.operation(12, 1, renamePayload(12, 1, scratchFile, "Doc"), creator); e != ioError {
		t.Fatal("published incomplete file", e)
	}
	if _, e := s.operation(18, id, nil, creator); e != 0 {
		t.Fatal(e)
	}
	createFor(t, s, 1, ".gsf-save-ABC123", creator)
}
