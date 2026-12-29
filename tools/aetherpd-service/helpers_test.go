package main

import (
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"os"
	"strings"
	"testing"
	"time"
)

func newTestNode(t *testing.T, token string) *Node {
	n := localIdentity(t)
	n.cfg.TokenSHA256 = sha256Hex(token)
	return n
}
func pdFixture(t *testing.T, name string) []byte {
	t.Helper()
	data, err := os.ReadFile("testdata/aetherpd/" + name + ".json")
	if err != nil {
		t.Fatal(err)
	}
	return data
}
func call(t *testing.T, h http.Handler, method, path, remote, token, body string) *httptest.ResponseRecorder {
	t.Helper()
	r := httptest.NewRequest(method, path, strings.NewReader(body))
	r.RemoteAddr = remote
	if token != "" {
		r.Header.Set("Authorization", "Bearer "+token)
	}
	w := httptest.NewRecorder()
	h.ServeHTTP(w, r)
	return w
}

const pdStartFixture = `{"gui_client_id":"0D3EA0E8-B052-4AC6-9D32-D96918634469","gui_handle":52540638}`

func pdSessionTestPair(t *testing.T, op pdSessionOperation) (*pdSessionChannel, <-chan struct{}) {
	t.Helper()
	client, server := net.Pipe()
	done := make(chan struct{})
	go func() { defer close(done); _ = servePDSession(server, op, func() {}) }()
	client.SetReadDeadline(time.Now().Add(time.Second))
	var ready [8]byte
	if _, err := io.ReadFull(client, ready[:]); err != nil || string(ready[:]) != "PDTALK02" {
		t.Fatal(err, string(ready[:]))
	}
	client.SetReadDeadline(time.Time{})
	channel := newPDSessionChannel(client)
	channel.captureSupported = true
	t.Cleanup(func() {
		channel.Close()
		select {
		case <-done:
		case <-time.After(time.Second):
			t.Error("private server did not retire")
		}
	})
	return channel, done
}

func captureStoreFixture() aetherPDIQCapture {
	iq := make([]byte, 8*aetherPDCaptureSamples)
	for i := range iq {
		iq[i] = byte(i % 251)
	}
	return aetherPDIQCapture{ID: 1, CenterHz: 7150000, Generation: 7, FirstReceiveNS: 1000000000,
		LastReceiveNS: 1085000000, Rate: 192000, Stream: 0x40000001, Flags: 3, IQ: iq}
}
