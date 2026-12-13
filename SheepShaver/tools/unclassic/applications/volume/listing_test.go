package main

import (
	"bytes"
	"fmt"
	"testing"
)

func capability(t *testing.T, q request) (result, int) {
	t.Helper()
	if !bytes.Equal(q.encode(), []byte{'L', 0, 0, 0, 0x55, 0x43, 0x42, 0x31, 0, 0, 0, 0}) {
		t.Fatal("bad probe")
	}
	return q.decode([]byte{0, directory, 0, 5, 0, 0, 0, 0, 'U', 'C', '-', 'B', '1'})
}

func TestListingRPCCount(t *testing.T) {
	// Count round trips for 17 visible names, dot entries and the final
	// kernel EOF read. No wall-clock assertions or access to a real disk.
	for _, batched := range []bool{false, true} {
		probes, calls, stats := 0, 0, 0
		s := newServer(func(q request) (result, int) {
			if q.op == 'S' {
				stats++
				return result{kind: file, size: uint32(stats)}, 0
			}
			if q.offset == listProbe {
				probes++
				r, e := capability(t, q)
				if !batched {
					return result{}, endDirectory
				}
				return r, e
			}
			calls++
			if !batched {
				if q.op != 'L' || q.length != 0 {
					t.Fatal("new op sent to old Classic client")
				}
				if q.offset > 17 {
					return result{}, endDirectory
				}
				return result{kind: file, data: []byte(fmt.Sprintf("f%d", q.offset))}, 0
			}
			if q.op != 'B' || q.length == 0 || q.length > 16 {
				t.Fatal("invalid batch")
			}
			b := []byte{0, directory, 0, 0, 0, 0, 0, 0}
			for i := range q.length {
				if q.offset+i > 17 {
					b = append(b, 255)
					break
				}
				name := fmt.Sprintf("f%d", q.offset+i)
				b = append(b, file, byte(len(name)))
				b = append(b, name...)
			}
			be.PutUint16(b[2:], uint16(len(b)-8))
			return q.decode(b)
		})
		off := uint64(0)
		for range 4 {
			b, e := s.list(1, "", off, 4096)
			if e != 0 {
				t.Fatal(e)
			}
			if len(b) == 0 {
				break
			}
			for len(b) > 0 {
				next := le.Uint64(b[8:])
				if next != off+1 {
					t.Fatal("skipped visible item", off, next)
				}
				off = next
				b = b[32:]
			}
		}
		want := 19
		if batched {
			want = 3
		}
		if off != 19 || probes != 1 || calls != want || len(s.paths) != 2 {
			t.Fatal(batched, off, probes, calls, len(s.paths))
		}
		for i := uint32(1); i <= 2; i++ {
			b, e := s.lookup("", []byte("f1\x00"), false, 1000)
			if e != 0 || le.Uint64(b[48:]) != uint64(i) {
				t.Fatal("stale metadata")
			}
		}
	}
}

func TestPageOffsets(t *testing.T) {
	s := newServer(func(q request) (result, int) {
		if q.op == 'L' {
			return capability(t, q)
		}
		if q.path != "docs" || q.op != 'B' {
			t.Fatal("wrong request")
		}
		switch q.offset {
		case 1:
			return result{kind: directory, data: []byte{0, directory, 1, 'X', file, 1, 'Y', 255}}, 0
		case 3:
			return result{kind: directory, data: []byte{file, 1, 'Z', 255}}, 0
		case 32767:
			if q.length != 1 {
				t.Fatal("index beyond Classic bound")
			}
			return result{kind: directory, data: []byte{file, 1, 'W'}}, 0
		}
		t.Fatal(q.offset)
		return result{}, ioError
	})
	for _, test := range []struct {
		off, next uint64
		name      byte
		kind      uint32
	}{{2, 4, 'X', 4}, {4, 5, 'Z', 8}, {32768, 32769, 'W', 8}} {
		b, e := s.list(1, "docs", test.off, 32)
		if e != 0 || len(b) != 32 || le.Uint64(b[8:]) != test.next || le.Uint32(b[20:]) != test.kind || b[24] != test.name {
			t.Fatal(test, e)
		}
	}
}

func TestPageBounds(t *testing.T) {
	for _, b := range [][]byte{nil, {0}, {0, 0, 0}, {255, 0}, {0, 3}, {file, 0, 0}, {0, directory, 2, 'a'}, {0, file, 1, '.'}, {file, 1, 'a', file, 1, ':'}} {
		if _, _, e := parsePage(b, 2); e != ioError {
			t.Fatal("accepted malformed page")
		}
	}
	q := request{op: 'B', offset: 1, length: 2}
	for _, b := range [][]byte{{0, file, 0, 1, 0, 0, 0, 0, 255}, {0, directory, 0, 1, 0, 0, 0, 1, 255}, {5, 0, 0, 0, 0, 0, 0, 0}} {
		if _, e := q.decode(b); e != ioError {
			t.Fatal("accepted malformed header")
		}
	}
	s := newServer(func(q request) (result, int) { return result{kind: directory, data: []byte("wrong")}, 0 })
	if _, e := s.list(1, "", 2, 4096); e != ioError {
		t.Fatal("bad capability")
	}
}

func TestUnsupportedRunBounded(t *testing.T) {
	scanned := 0
	s := newServer(func(q request) (result, int) {
		if q.op == 'L' {
			return capability(t, q)
		}
		if q.offset != uint32(scanned+1) || q.length != batchSize {
			t.Fatal("wrong range")
		}
		scanned += int(q.length)
		return result{kind: directory, data: make([]byte, q.length)}, 0
	})
	if _, e := s.list(1, "", 2, 4096); e != ioError || scanned != maxScan {
		t.Fatal("false EOF or unbounded scan", e, scanned)
	}
}
