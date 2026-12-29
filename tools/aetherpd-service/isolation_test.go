package main

import (
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func localIdentity(t *testing.T) *Node {
	t.Helper()
	n := &Node{StateDir: t.TempDir(), RunDir: t.TempDir()}
	if err := os.Chmod(n.StateDir, 0700); err != nil {
		t.Fatal(err)
	}
	n.cfg = controlConfig{"aetherpd-test", "aetherpd", 1, sha256Hex(strings.Repeat("a", 64)), strings.Repeat("c", 64)}
	data, err := json.Marshal(n.cfg)
	if err != nil {
		t.Fatal(err)
	}
	if err = os.WriteFile(n.cfgPath(), data, 0600); err != nil {
		t.Fatal(err)
	}
	if err = n.load(); err != nil {
		t.Fatal(err)
	}
	return n
}
func requestLocal(n *Node, method, path, body, token string) *httptest.ResponseRecorder {
	r := httptest.NewRequest(method, path, strings.NewReader(body))
	r.RemoteAddr = "192.168.50.20:25000"
	if token != "" {
		r.Header.Set("Authorization", "Bearer "+token)
	}
	w := httptest.NewRecorder()
	NewAPI(n).ServeHTTP(w, r)
	return w
}
func TestNoRemoteAccessEndpoints(t *testing.T) {
	n := localIdentity(t)
	for _, path := range []string{"/v1/provision", "/v1/signout", "/v1/routes", "/v1/allow", "/v1/session", "/v1/ports"} {
		w := requestLocal(n, http.MethodPost, path, `{"auth_key":"tskey-not-accepted"}`, strings.Repeat("a", 64))
		if w.Code != 404 {
			t.Errorf("%s: status %d", path, w.Code)
		}
	}
	entries, err := os.ReadDir(n.StateDir)
	if err != nil {
		t.Fatal(err)
	}
	if len(entries) != 1 || entries[0].Name() != "control.json" {
		t.Fatal("unexpected persistent state")
	}
}
func TestLocalOwnershipCannotUseRemoteAccessIdentity(t *testing.T) {
	n := localIdentity(t)
	if !n.checkToken(strings.Repeat("a", 64)) || n.checkToken(strings.Repeat("b", 64)) {
		t.Fatal("credential check")
	}
	w := requestLocal(n, http.MethodGet, "/v1/status", "", "")
	var status map[string]any
	if w.Code != 200 || json.Unmarshal(w.Body.Bytes(), &status) != nil || status["service"] != "aetherpd" {
		t.Fatal("local service identity")
	}
	for _, key := range []string{"tailnet_ip", "dns_name", "auth_key", "routes", "token_sha256"} {
		if _, ok := status[key]; ok {
			t.Fatalf("unrelated/private field %s", key)
		}
	}
	if err := os.Remove(n.cfgPath()); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(n.StateDir, "provision.json"), []byte(`{"token_sha256":"`+n.cfg.TokenSHA256+`"}`), 0600); err != nil {
		t.Fatal(err)
	}
	if n.load() == nil || n.checkToken(strings.Repeat("a", 64)) {
		t.Fatal("legacy remote-access state must not grant local authority")
	}
}
func TestStartAndCalibrationRequireLocalAuthority(t *testing.T) {
	n := localIdentity(t)
	for _, path := range []string{"/v2/aetherpd/start", "/v1/aetherpd/calibration/arm", "/v1/aetherpd/install-request"} {
		if w := requestLocal(n, http.MethodPost, path, "{}", strings.Repeat("b", 64)); w.Code != 401 {
			t.Fatalf("%s: %d", path, w.Code)
		}
	}
	if n.pdSession != nil || n.pdStarting != nil || n.pdInstall != nil {
		t.Fatal("unauthorized request created work")
	}
}
func TestOwnerReplacementTouchesOnlyLocalControl(t *testing.T) {
	n := localIdentity(t)
	sentinel := filepath.Join(n.StateDir, "provision.json")
	before := []byte(`{"unchanged":"legacy snapshot"}`)
	if err := os.WriteFile(sentinel, before, 0600); err != nil {
		t.Fatal(err)
	}
	receipt, err := n.replaceOwnerKey(strings.Repeat("a", 64), ownerKeyRequest{n.cfg.InstallationID, strings.Repeat("b", 64)})
	if err != nil || receipt.State != "owner_key_current" {
		t.Fatalf("replacement: %v", err)
	}
	after, err := os.ReadFile(sentinel)
	if err != nil || string(after) != string(before) {
		t.Fatal("unrelated state changed")
	}
	if err = n.load(); err != nil || !n.checkToken(strings.Repeat("b", 64)) || n.checkToken(strings.Repeat("a", 64)) {
		t.Fatal("replacement not durable")
	}
}

func TestInvalidStateDirectoryRevokesControl(t *testing.T) {
	n := localIdentity(t)
	if err := os.Chmod(n.StateDir, 0755); err != nil {
		t.Fatal(err)
	}
	if n.load() == nil || n.checkToken(strings.Repeat("a", 64)) {
		t.Fatal("invalid state directory retained control authority")
	}
}
