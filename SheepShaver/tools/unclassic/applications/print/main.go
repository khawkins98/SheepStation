package main

import (
	"bytes"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"os"
	"strings"
)

const (
	defaultPrintPort = "/dev/virtio-ports/uc.print"
	maxPDFBytes      = 64 * 1024 * 1024
	maxJobTitleLen   = 128
)

var pdfMagic = []byte("%PDF-")

func sanitizeTitle(raw string) string {
	var b strings.Builder
	for _, r := range raw {
		if b.Len() >= maxJobTitleLen {
			break
		}
		if (r >= 'A' && r <= 'Z') || (r >= 'a' && r <= 'z') || (r >= '0' && r <= '9') ||
			r == '.' || r == '_' || r == '-' {
			b.WriteRune(r)
		} else {
			b.WriteByte('_')
		}
	}
	s := strings.TrimLeft(b.String(), "._")
	if s == "" {
		return "document"
	}
	return s
}

func readBoundedPDF(r io.Reader) ([]byte, error) {
	lr := io.LimitReader(r, maxPDFBytes+1)
	data, err := io.ReadAll(lr)
	if err != nil {
		return nil, err
	}
	if len(data) > maxPDFBytes {
		return nil, errors.New("PDF job exceeds 64 MiB limit")
	}
	if !bytes.HasPrefix(data, pdfMagic) {
		return nil, errors.New("print job does not begin with %PDF-")
	}
	return data, nil
}

func packPrintFrame(title string, pdf []byte) ([]byte, error) {
	if len(pdf) > maxPDFBytes || !bytes.HasPrefix(pdf, pdfMagic) {
		return nil, errors.New("invalid PDF payload")
	}
	safe := sanitizeTitle(title)
	nameBytes := []byte(safe)
	frame := make([]byte, 8+len(nameBytes)+len(pdf))
	binary.BigEndian.PutUint32(frame[0:4], uint32(len(nameBytes)))
	copy(frame[4:4+len(nameBytes)], nameBytes)
	off := 4 + len(nameBytes)
	binary.BigEndian.PutUint32(frame[off:off+4], uint32(len(pdf)))
	copy(frame[off+4:], pdf)
	return frame, nil
}

func sendPrintJob(portPath, title string, src io.Reader) error {
	pdf, err := readBoundedPDF(src)
	if err != nil {
		return err
	}
	frame, err := packPrintFrame(title, pdf)
	if err != nil {
		return err
	}
	f, err := os.OpenFile(portPath, os.O_WRONLY, 0)
	if err != nil {
		return fmt.Errorf("open print port %s: %w", portPath, err)
	}
	defer f.Close()
	for len(frame) > 0 {
		n, err := f.Write(frame)
		if err != nil {
			return err
		}
		if n <= 0 {
			return io.ErrShortWrite
		}
		frame = frame[n:]
	}
	return nil
}

func main() {
	args := os.Args[1:]
	// CUPS invokes backends with zero arguments for device discovery.
	if len(args) == 0 {
		fmt.Println(`direct unclassic:/ "SheepStation" "SheepStation PDF Printer"`)
		return
	}
	if len(args) < 5 {
		fmt.Fprintln(os.Stderr, "Usage: unclassic job-id user title copies options [file]")
		os.Exit(1)
	}
	title := args[2]
	var r io.Reader = os.Stdin
	if len(args) >= 6 && args[5] != "" {
		f, err := os.Open(args[5])
		if err != nil {
			fmt.Fprintf(os.Stderr, "ERROR: open %s: %v\n", args[5], err)
			os.Exit(1)
		}
		defer f.Close()
		r = f
	}
	portPath := os.Getenv("UC_PRINT_PORT")
	if portPath == "" {
		portPath = defaultPrintPort
	}
	if err := sendPrintJob(portPath, title, r); err != nil {
		fmt.Fprintf(os.Stderr, "ERROR: %v\n", err)
		os.Exit(1)
	}
}
