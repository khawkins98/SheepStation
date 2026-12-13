// The D channel has exactly one caller and one outstanding transaction.
// The Classic File Manager owns name resolution and all storage operations.
package main

import (
	"encoding/binary"
	"io"
	"math"
	"strings"
	"sync/atomic"
	"time"
)

const (
	maxPath   = 512
	maxIO     = 4096
	file      = 1
	directory = 2
)

// Linux arm64 errno values, also used in host-side wire tests.
const (
	noEntry        = 2
	ioError        = 5
	denied         = 13
	exists         = 17
	notDir         = 20
	isDir          = 21
	invalid        = 22
	tooLarge       = 27
	noSpace        = 28
	notImplemented = 38
	endDirectory   = -1 // private to L
)

func validName(s string) bool {
	if len(s) == 0 || len(s) > 31 || s[0] == '.' {
		return false
	}
	for i := range s {
		if s[i] < ' ' || s[i] > '~' || strings.ContainsRune("/:\\", rune(s[i])) {
			return false
		}
	}
	return true
}

func child(parent, name string) (string, bool) {
	if !validName(name) {
		return "", false
	}
	if parent != "" {
		name = parent + "/" + name
	}
	return name, len(name) <= maxPath
}

type result struct {
	kind byte
	size uint32
	data []byte
}

type request struct {
	op     byte
	path   string
	offset uint32
	length uint32
	data   []byte
}

var be = binary.BigEndian

func (q request) encode() []byte {
	b := make([]byte, 12+len(q.path)+len(q.data))
	b[0] = q.op
	be.PutUint16(b[2:], uint16(len(q.path)))
	be.PutUint32(b[4:], q.offset)
	be.PutUint32(b[8:], q.length)
	copy(b[12:], q.path)
	copy(b[12+len(q.path):], q.data)
	return b
}

func (q request) decode(b []byte) (result, int) {
	if len(b) < 8 || int(be.Uint16(b[2:])) != len(b)-8 {
		return result{}, ioError
	}
	if b[0] != 0 {
		if len(b) != 8 || b[1] != 0 || b[0] > 8 || (b[0] == 5 && q.op != 'L') {
			return result{}, ioError
		}
		return result{}, [...]int{0, noEntry, denied, ioError, exists, endDirectory, denied, notDir, isDir}[b[0]]
	}
	r := result{b[1], be.Uint32(b[4:]), b[8:]}
	if r.size > math.MaxInt32 || (r.kind != file && r.kind != directory) {
		return result{}, ioError
	}
	switch q.op {
	case 'A':
		if r.kind != file || r.size != q.offset+q.length || len(r.data) != 0 {
			return result{}, ioError
		}
	case 'F':
		if r.kind != directory || r.size != 0 || len(r.data) != 0 {
			return result{}, ioError
		}
	case 'B':
		if r.kind != directory || r.size != 0 || len(r.data) == 0 || len(r.data) > batchSize*33 {
			return result{}, ioError
		}
	case 'L':
		if !validName(string(r.data)) {
			return result{}, ioError
		}
	case 'R':
		// Classic dataFork clips the request at EOF and rejects a
		// short FSRead. Do not turn a truncated reply into early EOF.
		var expected uint32
		if q.offset < r.size {
			expected = min(q.length, r.size-q.offset)
		}
		if r.kind != file || len(r.data) != int(expected) {
			return result{}, ioError
		}
	case 'S':
		if len(r.data) != 0 || (q.path == "" && r.kind != directory) {
			return result{}, ioError
		}
	case 'C', 'Z', 'N':
		// Classic creates an empty data fork or sets EOF to zero.
		if q.path == "" || r.kind != file || r.size != 0 || len(r.data) != 0 {
			return result{}, ioError
		}
	case 'W':
		// The Mac returns post-write EOF, not a byte count. An interior
		// overwrite leaves a longer fork intact. Never acknowledge a
		// write whose last byte falls outside the reported fork.
		if q.path == "" || r.kind != file || len(r.data) != 0 || uint64(r.size) < uint64(q.offset)+uint64(q.length) {
			return result{}, ioError
		}
	default:
		return result{}, ioError
	}
	return r, 0
}

type link struct {
	port    io.ReadWriter
	waiting atomic.Bool
	replies chan []byte
	stop    func()
}

// Keep reading even while /mac is idle so a single '-' from the relay
// immediately tears down the mount. No timeout applies between requests.
func (l *link) receive() {
	defer l.stop()
	for {
		var header [8]byte
		if _, err := io.ReadFull(l.port, header[:1]); err != nil || header[0] > 8 || !l.waiting.Swap(false) {
			return
		}
		if _, err := io.ReadFull(l.port, header[1:]); err != nil {
			return
		}
		n := int(be.Uint16(header[2:]))
		if n > maxIO {
			return
		}
		b := make([]byte, 8+n)
		copy(b, header[:])
		if _, err := io.ReadFull(l.port, b[8:]); err != nil {
			return
		}
		l.replies <- b
	}
}

func (l *link) call(q request) (result, int) {
	// A Classic modal menu can temporarily prevent event processing.
	// On timeout tear down the entire connection. Never replay a mutation.
	timer := time.AfterFunc(120*time.Second, l.stop)
	defer timer.Stop()
	b := q.encode()
	l.waiting.Store(true)
	if n, err := l.port.Write(b); err != nil || n != len(b) {
		l.stop()
		return result{}, ioError
	}
	return q.decode(<-l.replies)
}
