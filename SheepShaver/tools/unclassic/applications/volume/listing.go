package main

// These bounds and tags match mac/volume_protocol.h. A page is local to
// one FUSE READDIR. Path lookups and metadata always go back to Classic.
const (
	listProbe = 0x55434231
	batchSize = 16
	maxScan   = 64
)

// One skip byte or a kind and a Pascal name per catalog index. Only an
// explicit final 0xff can terminate a short page. Validate the entire
// reply before forwarding even its first entry.
func parsePage(data []byte, count uint32) ([]result, bool, int) {
	if count == 0 || count > batchSize {
		return nil, false, ioError
	}
	page := make([]result, 0, count)
	for range count {
		if len(data) == 0 {
			return nil, false, ioError
		}
		kind := data[0]
		data = data[1:]
		switch kind {
		case 255:
			if len(data) != 0 {
				return nil, false, ioError
			}
			return page, true, 0
		case 0:
			page = append(page, result{})
		case file, directory:
			if len(data) == 0 || int(data[0]) >= len(data) {
				return nil, false, ioError
			}
			n := 1 + int(data[0])
			name := data[1:n]
			if !validName(string(name)) {
				return nil, false, ioError
			}
			page = append(page, result{kind: kind, data: name})
			data = data[n:]
		default:
			return nil, false, ioError
		}
	}
	if len(data) != 0 {
		return nil, false, ioError
	}
	return page, false, 0
}

func (s *server) readPage(path string, index, count uint32) ([]result, bool, int) {
	if s.listOp == 0 {
		// Old clients return vEnd for L beyond INT16_MAX. Never probe
		// with an unknown operation, which would revoke their mount.
		r, e := s.call(request{op: 'L', offset: listProbe})
		switch {
		case e == endDirectory:
			s.listOp = 'L'
		case e == 0 && r.kind == directory && r.size == 0 && string(r.data) == "UC-B1":
			s.listOp = 'B'
		default:
			return nil, false, ioError
		}
	}
	if s.listOp == 'L' {
		r, e := s.call(request{op: 'L', path: path, offset: index})
		switch e {
		case endDirectory:
			return nil, true, 0
		case denied:
			return []result{{}}, false, 0
		case 0:
			return []result{r}, false, 0
		default:
			return nil, false, e
		}
	}
	r, e := s.call(request{op: 'B', path: path, offset: index, length: count})
	if e != 0 {
		return nil, false, e
	}
	return parsePage(r.data, count)
}
