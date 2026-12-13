package main

import "testing"

func TestCredit(t *testing.T) {
	a := make([]byte, width*height*3)
	g := gate{latest: a}
	if _, n, e := g.take(); n != 1 || e != nil {
		t.Fatal(n, e)
	}
	for i := 1; i <= 21; i++ {
		g.latest = append([]byte(nil), g.latest...)
		g.latest[i] = byte(i)
		if p, _, e := g.take(); p != nil || e != nil {
			t.Fatal("escaped credit")
		}
	}
	if g.ack("UW ACK 2 0") || !g.ack("UW ACK 1 0") || g.ack("UW ACK 1 0") {
		t.Fatal("ack")
	}
	p, n, e := g.take()
	if n != 2 || e != nil || p[1] != 1 || p[21] != 21 {
		t.Fatal("lost damage")
	}
	if !g.ack("UW ACK 2 0") {
		t.Fatal("credit")
	}
	if p, _, _ := g.take(); p != nil {
		t.Fatal("duplicate")
	}
	g.refresh = true
	if _, n, _ := g.take(); n != 3 {
		t.Fatal("refresh")
	}
}
func TestReplacement(t *testing.T) {
	defer func() { targetID = 0 }()
	n := node{ID: 91, PID: 1, Shell: "xdg_shell", Focused: true}
	n.Rect.Width = 512
	n.Rect.Height = 384
	if !n.matches(1) {
		t.Fatal("initial")
	}
	n.ID++
	if n.matches(1) {
		t.Fatal("same-process replacement")
	}
}
