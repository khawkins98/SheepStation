// Fixed Linux arm64 FUSE ABI 7.31. Offsets and operation numbers follow
// include/uapi/linux/fuse.h. No locks, xattrs, links, Mac deletes or renames,
// page cache or writeback. The server serializes all requests to Classic.
package main

import (
	"encoding/binary"
	"math"
	"strings"
)

var le = binary.LittleEndian

// Each node denotes a path, not an open catalog object. Never reuse
// numbers for other paths in this boot, even after FUSE_FORGET.
const maxNodes = 32768

type server struct {
	paths  []string
	nodes  map[string]uint64
	call   func(request) (result, int)
	saves  map[uint64]*scratch
	serial uint64
	listOp byte
}

func newServer(call func(request) (result, int)) *server {
	return &server{
		paths: []string{"", ""}, nodes: map[string]uint64{"": 1}, call: call,
		saves: make(map[uint64]*scratch), serial: maxNodes,
	}
}

// The wire admits printable ASCII only. HFS treats case variants of
// each path component as the same name. Tools such as cp use st_ino
// to detect self-copies before truncating a destination. Fold the full
// lookup key while preserving the original spelling sent to Classic.
func pathKey(path string) string { return strings.ToLower(path) }

func (s *server) intern(path string) uint64 {
	if n := s.nodes[pathKey(path)]; n != 0 {
		return n
	}
	if len(s.paths) >= maxNodes {
		return 0
	}
	id := uint64(len(s.paths))
	s.nodes[pathKey(path)] = id
	s.paths = append(s.paths, path)
	return id
}

func (s *server) lookup(parent string, name []byte, create bool, uid uint32) ([]byte, int) {
	if len(name) < 2 || name[len(name)-1] != 0 {
		return nil, invalid
	}
	leaf := string(name[:len(name)-1])
	if scratchName(leaf) {
		return s.lookupScratch(parent, leaf, create, uid)
	}
	path, ok := child(parent, leaf)
	if !ok {
		return nil, denied
	}
	op := byte('S')
	if create {
		if len(s.paths) >= maxNodes && s.nodes[pathKey(path)] == 0 {
			return nil, noSpace
		}
		op = 'C'
	}
	r, e := s.call(request{op: op, path: path})
	if e != 0 {
		return nil, e
	}
	id := s.intern(path)
	if id == 0 {
		return nil, noSpace
	}
	return entry(id, r, create), 0
}

func entry(id uint64, r result, create bool) []byte {
	// fuse_entry_out, both TTLs zero so a Mac edit is visible on relookup.
	out := make([]byte, 128)
	le.PutUint64(out, id)
	le.PutUint64(out[8:], 1)
	attr(out[40:], id, r)
	if create {
		out = append(out, opened(false)...)
	}
	return out
}

func attr(b []byte, id uint64, r result) {
	le.PutUint64(b, id)
	le.PutUint64(b[8:], uint64(r.size))
	le.PutUint64(b[16:], (uint64(r.size)+511)/512)
	mode, nlink := uint32(0100666), uint32(1)
	if r.kind == directory {
		mode, nlink = 0040777, 2
	}
	le.PutUint32(b[60:], mode)
	le.PutUint32(b[64:], nlink)
	le.PutUint32(b[80:], maxIO)
}

func opened(dir bool) []byte {
	out := make([]byte, 16)
	if !dir {
		le.PutUint32(out[8:], 1)
	} // FOPEN_DIRECT_IO
	return out
}

func dirent(ino, next uint64, name string, dir bool) []byte {
	b := make([]byte, (24+len(name)+7)&^7)
	le.PutUint64(b, ino)
	le.PutUint64(b[8:], next)
	le.PutUint32(b[16:], uint32(len(name)))
	kind := uint32(8) // DT_REG
	if dir {
		kind = 4
	}
	le.PutUint32(b[20:], kind)
	copy(b[24:], name)
	return b
}

func (s *server) list(id uint64, path string, off uint64, size uint32) ([]byte, int) {
	var out []byte
	// Reserve 0 and 1 for the directory and its parent. Classic catalog indexes start at 1.
	var page []result
	var done bool
	scanned := 0
	for count := 0; count < batchSize && off <= 32768; off++ {
		// Even a one-byte name needs an aligned 32-byte dirent.
		if len(out) > 0 && len(out)+32 > int(size) {
			break
		}
		var item []byte
		switch off {
		case 0:
			item = dirent(id, 1, ".", true)
		case 1:
			parent := ""
			if i := strings.LastIndexByte(path, '/'); i >= 0 {
				parent = path[:i]
			}
			item = dirent(s.nodes[pathKey(parent)], 2, "..", true)
		default:
			if len(page) == 0 {
				// Return a nonempty batch before fetching another one. The
				// kernel resumes from the last visible item's actual index.
				if done || (s.listOp == 'B' && scanned > 0 && len(out) > 0) {
					return out, 0
				}
				// Unsupported names count against the scan budget too.
				// Never report false EOF when there was no usable cookie.
				if scanned == maxScan {
					if len(out) == 0 {
						return nil, ioError
					}
					return out, 0
				}
				n := min(batchSize-count, maxScan-scanned, 32769-int(off))
				var e int
				page, done, e = s.readPage(path, uint32(off-1), uint32(n))
				if e != 0 {
					return nil, e
				}
				if len(page) == 0 {
					return out, 0
				}
			}
			r := page[0]
			page = page[1:]
			scanned++
			if r.kind == 0 {
				continue
			}
			name := string(r.data)
			joined, ok := child(path, name)
			if !ok {
				continue
			}
			// Directory scans must not consume the bounded lookup table.
			ino := s.nodes[pathKey(joined)]
			if ino == 0 {
				ino = math.MaxUint64
			}
			item = dirent(ino, off+1, name, r.kind == directory)
		}
		if len(out)+len(item) > int(size) {
			if len(out) == 0 {
				return nil, invalid
			}
			break
		}
		out = append(out, item...)
		count++
	}
	return out, 0
}

func (s *server) operation(op uint32, id uint64, b []byte, uid uint32) ([]byte, int) {
	if op == 26 { // INIT
		if len(b) < 16 || le.Uint32(b) != 7 || le.Uint32(b[4:]) < 31 {
			return nil, invalid
		}
		out := make([]byte, 64)
		le.PutUint32(out, 7)
		le.PutUint32(out[4:], 31)
		le.PutUint32(out[20:], maxIO)
		return out, 0
	}
	// Temporary IDs live outside the permanent path table. A stale
	// descriptor must never resolve to another save or to a Mac path.
	if id >= maxNodes {
		f := s.saves[id]
		if f == nil {
			return nil, noEntry
		}
		return f.operation(op, id, b, uid)
	}
	if id == 0 || id >= uint64(len(s.paths)) {
		return nil, ioError
	}
	path := s.paths[id]
	switch op {
	case 1: // LOOKUP
		return s.lookup(path, b, false, uid)
	case 35: // CREATE
		if len(b) < 16 || le.Uint32(b[4:])&0170000 != 0100000 {
			return nil, denied
		}
		return s.lookup(path, b[16:], true, uid)
	case 10, 12, 45: // UNLINK, RENAME, RENAME2
		return nil, s.finishScratch(op, id, b, uid)
	case 3, 4: // GETATTR, SETATTR
		q := request{op: 'S', path: path}
		if op == 4 {
			// Without FUSE_ATOMIC_O_TRUNC Linux uses SETATTR. Accept
			// only a zero size plus incidental handle and time flags.
			const (
				size        = 1 << 3
				times       = 1<<4 | 1<<5 | 1<<7 | 1<<8 | 1<<10
				handle      = 1<<6 | 1<<9 // FH and LOCKOWNER
				killSuidGid = 1 << 11     // synthetic modes already have neither
				incidental  = times | handle | killSuidGid
			)
			if len(b) < 88 || le.Uint32(b)&^uint32(incidental) != size || le.Uint64(b[16:]) != 0 || path == "" {
				return nil, denied
			}
			q.op = 'Z'
		}
		r, e := s.call(q)
		if e != 0 {
			return nil, e
		}
		out := make([]byte, 104)
		attr(out[16:], id, r)
		return out, 0
	case 14, 27: // OPEN, OPENDIR
		return opened(op == 27), 0
	case 15, 16, 28: // READ, WRITE, READDIR
		if len(b) < 40 {
			return nil, invalid
		}
		off, n := le.Uint64(b[8:]), le.Uint32(b[16:])
		if op == 28 {
			return s.list(id, path, off, n)
		}
		if off > math.MaxInt32 || n > maxIO || path == "" {
			return nil, tooLarge
		}
		q := request{op: 'R', path: path, offset: uint32(off), length: n}
		if op == 16 {
			if len(b)-40 != int(n) || off+uint64(n) > math.MaxInt32 {
				return nil, invalid
			}
			q.op = 'W'
			q.data = b[40:]
		}
		r, e := s.call(q)
		if e != 0 {
			return nil, e
		}
		if op == 15 {
			return r.data, 0
		}
		out := make([]byte, 8)
		le.PutUint32(out, n)
		return out, 0
	case 17: // STATFS. Capacity is unknown.
		out := make([]byte, 80)
		le.PutUint32(out[40:], maxIO)
		le.PutUint32(out[44:], 31)
		le.PutUint32(out[48:], maxIO)
		return out, 0
	case 18, 25, 29: // RELEASE, FLUSH, RELEASEDIR. W closes before reply.
		return nil, 0
	case 20, 30: // FSYNC, FSYNCDIR
		// Every write closes its data fork before reply. Ask the Mac to
		// flush that volume and propagate errors, including lost consent.
		if len(b) != 16 {
			return nil, invalid
		}
		_, e := s.call(request{op: 'F'})
		return nil, e
	}
	return nil, notImplemented
}

func (s *server) dispatch(b []byte) []byte {
	if len(b) < 40 || int(le.Uint32(b)) != len(b) {
		return nil
	}
	op := le.Uint32(b[4:])
	if op == 2 || op == 42 {
		return nil
	} // FORGET has no reply
	id, uid := le.Uint64(b[16:]), le.Uint32(b[24:])
	var body []byte
	var e int
	if op == 18 && id >= maxNodes {
		// Linux v6.18 fs/fuse/file.c fuse_prepare_release sets nocreds
		// for RELEASE. Only this final close may have zero UID/GID/PID.
		// CREATE returns fh=0 and the scratch node is never recycled.
		f := s.saves[id]
		switch {
		case len(b) != 40+24 || le.Uint64(b[40:]) != 0:
			e = invalid
		case f == nil:
			e = noEntry
		case uid == 0 && le.Uint32(b[28:]) == 0 && le.Uint32(b[32:]) == 0:
			f.release()
		default:
			body, e = f.operation(op, id, b[40:], uid)
		}
	} else {
		body, e = s.operation(op, id, b[40:], uid)
	}
	out := make([]byte, 16+len(body))
	le.PutUint32(out, uint32(len(out)))
	le.PutUint32(out[4:], uint32(-e))
	copy(out[8:16], b[8:16])
	copy(out[16:], body)
	return out
}
