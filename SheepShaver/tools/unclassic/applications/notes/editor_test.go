package main

import (
	"bytes"
	"strings"
	"testing"
)

func TestSafety(t *testing.T) {
	s := State{Saved: map[string]string{}}
	for _, c := range []string{"K061", "K162", "S0memo", "S0copy", "S1second", "O0memo"} {
		n, r := s.edit(c)
		if r != "OK" {
			t.Fatal(c, r)
		}
		s = n
	}
	if s.Docs[0].Text != "a" || s.Saved["copy"] != "a" || s.Docs[1].Text != "b" {
		t.Fatal(s)
	}
	for _, c := range []string{"S1memo", "S1../bad", "O1memo", "K27f", "K07c", "K07e", "K000"} {
		if _, r := s.edit(c); r == "OK" {
			t.Fatal(c)
		}
	}
	s, _ = s.edit("K063")
	if _, r := s.edit("O0copy"); r != "SaveFirst" {
		t.Fatal(r)
	}
}
func TestFailure(t *testing.T) {
	var b bytes.Buffer
	serve(strings.NewReader("NEW\nK061\nNO\nVIEW\n"), &b)
	if !strings.Contains(b.String(), "WriteFailed|0|0||0|") {
		t.Fatal(b.String())
	}
}
func TestInvalidLoad(t *testing.T) {
	for _, line := range []string{"LOAD 6e756c6c", "LOAD 7b7d", "7b7d", "LOAD 00"} {
		var b bytes.Buffer
		serve(strings.NewReader(line+"\n"), &b)
		if strings.Contains(b.String(), "LOADED") {
			t.Fatal(line)
		}
	}
}
func TestReserve(t *testing.T) {
	s := State{Saved: map[string]string{}}
	for c := 'a'; c < 'p'; c++ {
		s, _ = s.edit("S0" + string(c))
	}
	if _, r := s.edit("S0full"); r != "StorageFull" {
		t.Fatal(r)
	}
	if _, r := s.edit("S1last"); r != "OK" {
		t.Fatal(r)
	}
}
