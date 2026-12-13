package main

import (
	"bufio"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"io"
	"regexp"
	"strconv"
	"strings"
)

var version = "1"

type Doc struct {
	Name, Text string
	Dirty      bool
}
type State struct {
	Rev   uint64
	Docs  [2]Doc
	Saved map[string]string
}

var label = regexp.MustCompile("^[a-z0-9]{1,16}$")
var text = regexp.MustCompile("^[ -{}~]{0,192}$")

func valid(s State) bool {
	if len(s.Saved) > 16 || s.Saved == nil {
		return false
	}
	for k, v := range s.Saved {
		if !label.MatchString(k) || !text.MatchString(v) {
			return false
		}
	}
	for i, d := range s.Docs {
		if !text.MatchString(d.Text) {
			return false
		}
		if d.Name == "" {
			if !d.Dirty && d.Text != "" {
				return false
			}
			continue
		}
		old, ok := s.Saved[d.Name]
		if !ok || (!d.Dirty && old != d.Text) || d.Name == s.Docs[1-i].Name {
			return false
		}
	}
	return true
}
func (s State) edit(cmd string) (State, string) {
	if len(cmd) < 2 || cmd[1] < '0' || cmd[1] > '1' {
		return s, "Invalid"
	}
	i := int(cmd[1] - '0')
	arg := cmd[2:]
	next := s
	d := &next.Docs[i]
	next.Saved = map[string]string{}
	for k, v := range s.Saved {
		next.Saved[k] = v
	}
	switch cmd[0] {
	case 'K':
		x, e := strconv.ParseUint(arg, 16, 8)
		if e != nil || len(arg) != 2 {
			return s, "Invalid"
		}
		if x == 8 {
			if d.Text == "" {
				return s, "Start"
			}
			d.Text = d.Text[:len(d.Text)-1]
		} else {
			if x == 13 {
				x = 126
			} else if x < 32 || x > 125 || x == 124 {
				return s, "Unsupported"
			}
			if len(d.Text) >= 192 {
				return s, "Full"
			}
			d.Text += string(byte(x))
		}
		d.Dirty = true
	case 'S':
		if arg == "" {
			arg = d.Name
		}
		if !label.MatchString(arg) {
			return s, "NameRequired"
		}
		if _, used := s.Saved[arg]; used && arg != d.Name {
			return s, "NameTaken"
		}
		limit := 16
		if s.Docs[1-i].Name == "" {
			limit--
		}
		if _, used := s.Saved[arg]; !used && len(s.Saved) >= limit {
			return s, "StorageFull"
		}
		d.Name = arg
		d.Dirty = false
		next.Saved[arg] = d.Text
	case 'O':
		if d.Dirty {
			return s, "SaveFirst"
		}
		t, ok := s.Saved[arg]
		if !ok {
			return s, "Missing"
		}
		if next.Docs[1-i].Name == arg {
			return s, "AlreadyOpen"
		}
		*d = Doc{Name: arg, Text: t}
	default:
		return s, "Invalid"
	}
	next.Rev++
	if next.Rev == 0 || !valid(next) {
		return s, "Invalid"
	}
	return next, "OK"
}
func (s State) view(status string) string {
	out := fmt.Sprintf("%s|%s|%d", version, status, s.Rev)
	for _, d := range s.Docs {
		flag := "0"
		if d.Dirty {
			flag = "1"
		}
		out += "|" + flag + d.Name + "|" + d.Text
	}
	return out
}
func serve(in io.Reader, out io.Writer) {
	scan := bufio.NewScanner(in)
	fmt.Fprintln(out, "READY", version)
	if !scan.Scan() {
		return
	}
	s := State{Saved: map[string]string{}}
	if scan.Text() != "NEW" {
		if !strings.HasPrefix(scan.Text(), "LOAD ") {
			return
		}
		payload, err := hex.DecodeString(strings.TrimPrefix(scan.Text(), "LOAD "))
		if err != nil || json.Unmarshal(payload, &s) != nil || !valid(s) {
			return
		}
		canonical, _ := json.Marshal(s)
		if string(canonical) != string(payload) || s.Rev == 0 {
			return
		}
	}
	fmt.Fprintln(out, "LOADED")
	for scan.Scan() {
		cmd := scan.Text()
		status := "OK"
		if cmd != "VIEW" {
			next, result := s.edit(cmd)
			status = result
			if result == "OK" {
				b, _ := json.Marshal(next)
				fmt.Fprintln(out, "COMMIT", hex.EncodeToString(b))
				if !scan.Scan() {
					return
				}
				if scan.Text() == "OK" {
					s = next
				} else {
					status = "WriteFailed"
				}
			}
		}
		fmt.Fprintln(out, "VIEW", s.view(status))
	}
}
