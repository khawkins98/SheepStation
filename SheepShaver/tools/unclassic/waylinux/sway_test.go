package main

import (
	"bytes"
	"encoding/binary"
	"io"
	"net"
	"os"
	"testing"
	"testing/iotest"
	"time"
)

func treePacket(body string) []byte {
	p := make([]byte, 14)
	copy(p, "i3-ipc")
	binary.NativeEndian.PutUint32(p[6:], uint32(len(body)))
	binary.NativeEndian.PutUint32(p[10:], 4)
	return append(p, body...)
}

func TestTreeFraming(t *testing.T) {
	packet := treePacket(`{"pid":7}`)
	if tree, err := readTree(iotest.OneByteReader(bytes.NewReader(packet))); err != nil || tree.PID != 7 {
		t.Fatal("fragmented tree", tree, err)
	}
	magic, event, large := treePacket("{}"), treePacket("{}"), treePacket("{}")
	magic[0] = 'x'
	binary.NativeEndian.PutUint32(event[10:], 0x80000004)
	binary.NativeEndian.PutUint32(large[6:], 1<<20+1)
	for _, bad := range [][]byte{magic, event, packet[:13], packet[:len(packet)-1], treePacket(""), treePacket("{")} {
		if _, err := readTree(bytes.NewReader(bad)); err == nil {
			t.Fatalf("accepted invalid frame: %x", bad)
		}
	}
	r := bytes.NewReader(large)
	if _, err := readTree(r); err == nil || r.Len() != 2 {
		t.Fatal("oversize frame must be rejected before reading payload")
	}
}

// Run against both worker variants. A second check for the same view ID
// must see a changed PID, and a disconnected compositor grants no access.
func TestFreshOwnership(t *testing.T) {
	// Keep the socket path below the Darwin limit even with long test names.
	dir, err := os.MkdirTemp("/tmp", "sway-test-")
	if err != nil {
		t.Fatal(err)
	}
	defer os.RemoveAll(dir)
	t.Setenv("SWAYSOCK", dir+"/ipc")
	ln, err := net.ListenUnix("unix", &net.UnixAddr{Name: os.Getenv("SWAYSOCK"), Net: "unix"})
	if err != nil {
		t.Fatal(err)
	}
	defer ln.Close()
	for _, pid := range []string{"7", "8"} {
		result := make(chan bool, 1)
		go func() { result <- focused(7) }()
		deadline := time.Now().Add(3 * time.Second)
		ln.SetDeadline(deadline)
		c, err := ln.Accept()
		if err != nil {
			t.Fatal(err)
		}
		c.SetDeadline(deadline)
		var request [14]byte
		if _, err := io.ReadFull(c, request[:]); err != nil || !bytes.Equal(request[:], treePacket("")) {
			c.Close()
			t.Fatal("expected empty GET_TREE request", request, err)
		}
		_, err = c.Write(treePacket(`{"pid":` + pid + `,"id":5,"shell":"xdg_shell","focused":true,"rect":{"width":512,"height":384}}`))
		c.Close()
		if err != nil || <-result != (pid == "7") {
			t.Fatal("incorrect ownership for pid", pid, err)
		}
	}
	ln.Close()
	if focused(7) {
		t.Fatal("accepted ownership without a compositor")
	}
}
