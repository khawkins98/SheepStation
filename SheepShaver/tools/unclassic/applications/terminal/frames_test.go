package main

import (
	"bytes"
	"fmt"
	"io"
	"testing"
	"testing/iotest"
)

func TestStart(t *testing.T) {
	for _, bad := range []string{"", "GO", "GO ", "go\n", "GO\r\n", " GO\n"} {
		if startRequested(bytes.NewBufferString(bad)) {
			t.Errorf("accepted %q", bad)
		}
	}
	stream := iotest.OneByteReader(bytes.NewBufferString("GO\n\x03id\r\x00"))
	if !startRequested(stream) {
		t.Fatal("broken handshake")
	}
	ch := make(chan []byte, 2)
	inputs(stream, ch)
	if string(<-ch) != "id\r" {
		t.Fatal("lost first input")
	}
	if _, ok := <-ch; ok {
		t.Fatal("input remained open after hangup")
	}
}

func TestInvalidInput(t *testing.T) {
	for _, data := range [][]byte{nil, {0, 1, 'q'}, {129}, {128, 'x'}, {2, 'x'}} {
		ch := make(chan []byte, 1)
		inputs(bytes.NewReader(data), ch)
		if _, ok := <-ch; ok {
			t.Errorf("accepted invalid request %q", data)
		}
	}
}

func TestInputBackpressure(t *testing.T) {
	for _, suffix := range [][]byte{{0}, {1, 'a', 0}} {
		ch := make(chan []byte, 1)
		body := bytes.Repeat([]byte{0}, 128)
		packet := append([]byte{128}, body...)
		inputs(bytes.NewReader(append(packet, suffix...)), ch)
		if !bytes.Equal(<-ch, body) {
			t.Fatal("truncated valid frame")
		}
		if _, ok := <-ch; ok {
			t.Fatal("blocked PTY did not hang up")
		}
	}
}

func TestBinaryOutput(t *testing.T) {
	var want, got, encoded bytes.Buffer
	for i := 0; i < 1024; i++ {
		want.WriteByte(byte(i))
	}
	output(&encoded, bytes.NewReader(want.Bytes()))
	for {
		n, err := encoded.ReadByte()
		if err != nil {
			t.Fatal("missing EOF")
		}
		if n == 0 {
			break
		}
		if _, err := io.CopyN(&got, &encoded, int64(n)); err != nil {
			t.Fatal(err)
		}
	}
	if encoded.Len() != 0 || !bytes.Equal(got.Bytes(), want.Bytes()) {
		t.Fatal("output corrupted")
	}
}

func TestManagedFrames(t *testing.T) {
	for _, tc := range []struct {
		in, want string
	}{
		{"GO 1\n\x00GO 2\n\x00", "END 1\nEND 2\n"},
		{"GO 1\n\x00GO 1\n\x00", "END 1\n"},
		{"GO 1\n\x00GO 3\n\x00", "END 1\n"},
		{"GO 1\n\x02A", ""},
		{"GO 1\n\x81", ""},
		{"GO 1\n\x01z", ""},
		{"GO 01\n\x00", ""},
		{"GO\n\x00", ""},
	} {
		var out bytes.Buffer
		stream := struct {
			io.Reader
			io.Writer
		}{iotest.OneByteReader(bytes.NewBufferString(tc.in)), &out}
		managed(stream, func() bool { return inputs(stream, make(chan []byte, 2)) })
		if out.String() != tc.want {
			t.Fatal("unexpected retirement fence")
		}
	}
}

func TestLaunchLimit(t *testing.T) {
	var requests, replies bytes.Buffer
	for i := 1; i <= maxLaunches+1; i++ {
		fmt.Fprintf(&requests, "GO %d\n", i)
	}
	count := 0
	managed(struct {
		io.Reader
		io.Writer
	}{&requests, &replies}, func() bool { count++; return true })
	if count != maxLaunches || requests.Len() == 0 {
		t.Fatal("manager exceeded launch budget")
	}
}

func TestNoBarrierOnIncompleteCleanup(t *testing.T) {
	var out bytes.Buffer
	managed(struct {
		io.Reader
		io.Writer
	}{bytes.NewBufferString("GO 1\nGO 2\n"), &out}, func() bool { return false })
	if out.Len() != 0 {
		t.Fatal("sent a barrier after unsuccessful cleanup")
	}
}
