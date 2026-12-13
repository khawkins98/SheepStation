// libgsf saves a local document by closing .gsf-save-XXXXXX and renaming
// it into place. A leading dot is unsafe on Classic. Keep one such file
// per Linux UID in RAM. Never send its name or a rename/delete to the Mac.
package main

import (
	"bytes"
	"math"
	"strings"
)

const (
	maxScratch = 1 << 20
	maxSaves   = 8 // at most 8 MiB of pending document data across the VM
)

type scratch struct {
	parent, name             string
	owner                    uint32
	data                     []byte
	failed, closed, released bool
}

func scratchName(name string) bool {
	suffix, ok := strings.CutPrefix(name, ".gsf-save-")
	if !ok || len(suffix) != 6 {
		return false
	}
	for _, c := range suffix {
		if !(c >= 'A' && c <= 'Z' || c >= 'a' && c <= 'z' || c >= '0' && c <= '9') {
			return false
		}
	}
	return true
}

func (f *scratch) info() result {
	return result{kind: file, size: uint32(len(f.data))}
}

// FUSE default_permissions checks mkstemp's private file against the
// creating UID, unlike shared Mac documents with synthetic mode 0666.
func (f *scratch) private(attr []byte) {
	le.PutUint32(attr[60:], 0100600)
	le.PutUint32(attr[68:], f.owner)
}

// The FUSE server handles one request at a time. A bounded scan avoids
// keeping secondary indexes in sync across publication and unlink.
func (s *server) ownerSave(uid uint32) (uint64, *scratch) {
	for id, f := range s.saves {
		if f.owner == uid {
			return id, f
		}
	}
	return 0, nil
}

func (s *server) lookupScratch(parent, name string, create bool, uid uint32) ([]byte, int) {
	if len(parent)+1+len(name) > maxPath {
		return nil, denied
	}
	// The kernel caches a single directory entry per name even when
	// multiple users share the mount. Never assign one name two nodes.
	for id, f := range s.saves {
		if f.parent == parent && f.name == name {
			if create {
				return nil, exists
			}
			if uid != f.owner {
				return nil, denied
			}
			return f.entry(id, false), 0
		}
	}
	if !create {
		return nil, noEntry
	}
	if s.serial == math.MaxUint64 {
		return nil, noSpace
	}
	if id, f := s.ownerSave(uid); f != nil {
		// A clean closed file may still be awaiting rename. Only a
		// permanently poisoned write with no open handle can be retired.
		if !f.failed || !f.released {
			return nil, noSpace
		}
		delete(s.saves, id)
	}
	if len(s.saves) >= maxSaves {
		return nil, noSpace
	}
	s.serial++
	f := &scratch{parent: parent, name: name, owner: uid, data: make([]byte, 0, maxScratch)}
	s.saves[s.serial] = f
	return f.entry(s.serial, true), 0
}

func (f *scratch) entry(id uint64, create bool) []byte {
	out := entry(id, f.info(), create)
	f.private(out[40:])
	return out
}

// RELEASE can trail FLUSH. Only the final close permits retiring a failed save.
func (f *scratch) release() {
	f.closed, f.released = true, true
}

func (f *scratch) operation(op uint32, id uint64, b []byte, uid uint32) ([]byte, int) {
	// A foreign FLUSH must not make an open document publishable.
	if uid != f.owner {
		return nil, denied
	}
	switch op {
	case 3: // GETATTR
		out := make([]byte, 104)
		attr(out[16:], id, f.info())
		f.private(out[16:])
		return out, 0
	case 18: // RELEASE
		f.release()
		return nil, 0
	case 25: // FLUSH
		// close(2) can report this error before the final RELEASE.
		// Still close the write side, even if the caller ignores EIO.
		f.closed = true
		if f.failed {
			return nil, ioError
		}
		return nil, 0
	case 15, 16: // READ, WRITE
		if len(b) < 40 {
			if op == 16 {
				f.failed = true
			}
			return nil, denied
		}
		off, n := le.Uint64(b[8:]), le.Uint32(b[16:])
		if op == 15 {
			if n > maxIO {
				return nil, invalid
			}
			if off >= uint64(len(f.data)) {
				return nil, 0
			}
			return f.data[off:min(off+uint64(n), uint64(len(f.data)))], 0
		}
		// Reject holes, oversized writes and publication of partial output
		// even if the caller ignores the failed write.
		// FLUSH may be a duplicate descriptor closing. The supported
		// one-shot writer must finish before its first close. A later
		// write invalidates that save regardless of the file size.
		if f.closed || f.failed {
			f.failed = true
			return nil, ioError
		}
		if n > maxIO || len(b)-40 != int(n) || off > uint64(len(f.data)) || off+uint64(n) > maxScratch {
			f.failed = true
			return nil, tooLarge
		}
		f.data = f.data[:max(len(f.data), int(off)+int(n))]
		copy(f.data[off:], b[40:])
		out := make([]byte, 8)
		le.PutUint32(out, n)
		return out, 0
	}
	// In particular, do not return ENOSYS for FSYNC. The kernel may
	// convert ENOSYS to success and suppress future sync requests.
	return nil, denied
}

func (s *server) finishScratch(op uint32, id uint64, b []byte, uid uint32) int {
	node, f := s.ownerSave(uid)
	if f == nil || f.parent != s.paths[id] {
		return denied
	}
	if op == 10 {
		if string(b) != f.name+"\x00" {
			return denied
		}
		delete(s.saves, node)
		return 0
	}
	// RENAME2 also carries flags and padding. Only NOREPLACE and zero
	// can express the new-file-only operation supported by Classic.
	header := 8
	if op == 45 {
		header = 16
		if len(b) < header || le.Uint32(b[8:]) > 1 {
			return denied
		}
	}
	if len(b) <= header || le.Uint64(b) != id || b[len(b)-1] != 0 {
		return denied
	}
	old, leaf, ok := bytes.Cut(b[header:len(b)-1], []byte{0})
	if !ok || string(old) != f.name {
		return denied
	}
	dest, ok := child(f.parent, string(leaf))
	if !ok {
		return denied
	}
	if f.failed || !f.closed {
		return ioError
	}
	if len(s.paths) >= maxNodes && s.nodes[pathKey(dest)] == 0 {
		return noSpace
	}

	// N creates and holds the new data fork until F closes it. An
	// interrupted A or F can leave a partial new document. Never attempt
	// rollback by deleting it or retrying against the same path.
	if _, e := s.call(request{op: 'N', path: dest}); e != 0 {
		return e
	}
	for off := 0; off < len(f.data); off += maxIO {
		part := f.data[off:min(off+maxIO, len(f.data))]
		if _, e := s.call(request{op: 'A', offset: uint32(off), length: uint32(len(part)), data: part}); e != 0 {
			return e
		}
	}
	if _, e := s.call(request{op: 'F'}); e != 0 {
		return e
	}
	delete(s.saves, node)
	return 0
}
