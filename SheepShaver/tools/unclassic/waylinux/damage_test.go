package main

import (
	"bytes"
	"compress/zlib"
	"encoding/base64"
	"fmt"
	"io"
	"math/rand"
	"testing"
)

// A flat toolbar, text-like dark marks, and an optional noisy media panel.
// Generate outside the timed loop so both workloads measure only the encoder.
func browserPixels(media bool) []byte {
	px := bytes.Repeat([]byte{249, 249, 249}, width*height)
	rng := rand.New(rand.NewSource(42))
	for y := 0; y < height; y++ {
		row := px[y*width*3:][:width*3]
		switch {
		case y < 36:
			for i := range row {
				row[i] = 196
			}
		case media && y >= 64 && y < 244:
			rng.Read(row[96*3 : 416*3])
		case y%16 < 10:
			for x := 24; x < width-24; x++ {
				if x%7 < 5 && rng.Intn(3) == 0 {
					clear(row[x*3 : x*3+3])
				}
			}
		}
	}
	return px
}

func BenchmarkFrameEncoder(b *testing.B) {
	for _, media := range []bool{false, true} {
		b.Run(fmt.Sprintf("media=%t", media), func(b *testing.B) {
			var enc frameEncoder
			px := browserPixels(media)
			b.ReportAllocs()
			b.ResetTimer()
			for i := 0; i < b.N; i++ {
				if err := enc.encode(io.Discard, 7, px, uint32(i+1), focusInfo{5, 1, 0}); err != nil {
					b.Fatal(err)
				}
			}
		})
	}
}

func TestIndependentFrames(t *testing.T) {
	var enc frameEncoder
	for i, px := range [][]byte{browserPixels(true), browserPixels(false), make([]byte, width*height*3)} {
		var out bytes.Buffer
		rev := uint32(i + 1)
		if err := enc.encode(&out, 7, px, rev, focusInfo{5, 1, i}); err != nil {
			t.Fatal(err)
		}
		prefix := fmt.Sprintf("UR %d ", rev)
		if trackViews {
			prefix = fmt.Sprintf("UT %d 7 5 1 %d\n", rev, i) + prefix
		}
		if string(out.Next(len(prefix))) != prefix || out.Len() == 0 || out.Bytes()[out.Len()-1] != '\n' {
			t.Fatal("bad frame header or terminator")
		}
		data, err := base64.StdEncoding.DecodeString(string(out.Next(out.Len() - 1)))
		if err != nil {
			t.Fatal(err)
		}
		buf := bytes.NewReader(data)
		z, err := zlib.NewReader(buf)
		if err != nil {
			t.Fatal(err)
		}
		got, err := io.ReadAll(z)
		if err != nil || z.Close() != nil || buf.Len() != 0 || !bytes.Equal(got, px) {
			t.Fatal("expected one complete, independent RGB snapshot", rev, err)
		}
	}
	for _, frame := range []struct {
		n   int
		rev uint32
	}{{width * height * 3, 0}, {width*height*3 - 1, 1}, {width*height*3 + 1, 1}} {
		if enc.encode(io.Discard, 7, make([]byte, frame.n), frame.rev, focusInfo{}) == nil {
			t.Fatal("invalid frame accepted", frame)
		}
	}
}

type shortFrameWriter struct{}

func (shortFrameWriter) Write(p []byte) (int, error) { return len(p) - 1, nil }

func TestShortFrameWrite(t *testing.T) {
	var enc frameEncoder
	if err := enc.encode(shortFrameWriter{}, 7, browserPixels(false), 1, focusInfo{5, 1, 0}); err != io.ErrShortWrite {
		t.Fatal("expected failure on truncated frame", err)
	}
}
