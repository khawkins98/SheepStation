package main

import (
	"bytes"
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
