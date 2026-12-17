package main

import (
	"bytes"
	"encoding/binary"
	"os"
	"path/filepath"
	"testing"
)

func TestPackAndSendPrintJobValidAndRejectsInvalid(t *testing.T) {
	if got := sanitizeTitle("../../etc/passwd"); got != "etc_passwd" {
		t.Fatalf("unexpected sanitized title %q", got)
	}
	if _, err := readBoundedPDF(bytes.NewReader([]byte("not a pdf"))); err == nil {
		t.Fatalf("expected non-PDF rejection")
	}

	tmp := t.TempDir()
	portFile := filepath.Join(tmp, "uc.print")
	if err := os.WriteFile(portFile, nil, 0o600); err != nil {
		t.Fatal(err)
	}
	sample := []byte("%PDF-1.4\n1 0 obj<<>>endobj\n%%EOF\n")
	if err := sendPrintJob(portFile, "Test Page", bytes.NewReader(sample)); err != nil {
		t.Fatalf("sendPrintJob: %v", err)
	}
	got, err := os.ReadFile(portFile)
	if err != nil {
		t.Fatal(err)
	}
	nlen := binary.BigEndian.Uint32(got[0:4])
	if string(got[4:4+nlen]) != "Test_Page" {
		t.Fatalf("unexpected frame title %q", got[4:4+nlen])
	}
	plen := binary.BigEndian.Uint32(got[4+nlen : 8+nlen])
	if !bytes.Equal(got[8+nlen:8+nlen+plen], sample) {
		t.Fatalf("PDF bytes mismatch")
	}
}
