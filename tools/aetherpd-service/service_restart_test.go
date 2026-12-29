package main

import (
	"context"
	"errors"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
)

type failedRestartFlush struct{ *httptest.ResponseRecorder }

func (w failedRestartFlush) FlushError() error { return errors.New("injected closed response") }

func TestServiceRestartFailedAcknowledgment(t *testing.T) {
	n := localIdentity(t)
	n.serviceInstance = strings.Repeat("d", 64)
	n.serviceRestart = make(chan struct{}, 1)
	r := httptest.NewRequest(http.MethodPost, "/v1/service/restart", strings.NewReader(
		`{"installation_id":"`+n.cfg.InstallationID+`","control_instance":"`+n.serviceInstance+`"}`))
	r.RemoteAddr = "192.168.50.20:25000"
	r.Header.Set("Authorization", "Bearer "+strings.Repeat("a", 64))
	NewAPI(n).ServeHTTP(failedRestartFlush{httptest.NewRecorder()}, r)
	if len(n.serviceRestart) != 0 || n.serviceRestartPending || !n.checkToken(strings.Repeat("a", 64)) {
		t.Fatal("failed response queued a restart or stranded the old process")
	}
}

// Handler injection only: no listener, peer process, radio or restart is run.
func TestServiceRestartAdmission(t *testing.T) {
	owner := strings.Repeat("a", 64)
	id, instance := strings.Repeat("c", 64), strings.Repeat("d", 64)
	body := `{"installation_id":"` + id + `","control_instance":"` + instance + `"}`
	for _, mode := range []string{"ready", "wrong-owner", "wrong-installation", "stale-instance", "missing-contract", "key-change", "starting", "dsp", "installer", "session", "unconfirmed-cleanup", "busy-session", "query", "duplicate-key", "extra-field", "canceled", "setup-lock"} {
		t.Run(mode, func(t *testing.T) {
			n := localIdentity(t)
			n.serviceInstance = instance
			n.serviceRestart = make(chan struct{}, 1)
			token, data, path := owner, body, "/v1/service/restart"
			switch mode {
			case "wrong-owner":
				token = strings.Repeat("b", 64)
			case "wrong-installation":
				data = strings.Replace(data, id, strings.Repeat("e", 64), 1)
			case "stale-instance":
				n.serviceInstance = strings.Repeat("e", 64)
			case "missing-contract":
				n.serviceInstance = ""
			case "key-change":
				n.ownerKeyChanging = true
			case "starting":
				n.pdStarting = &pdSessionStart{}
			case "dsp":
				n.pdProcess = &aetherPDProcess{}
			case "installer":
				n.pdInstall = &pdInstallTask{done: make(chan struct{})}
			case "session", "unconfirmed-cleanup", "busy-session":
				n.pdSession = &pdSessionChannel{pending: make(map[uint32]chan pdSessionReply)}
				n.pdSessionStopped = mode != "session"
				n.pdSessionCleanupConfirmed = mode == "busy-session"
				if mode == "busy-session" {
					n.pdSession.pending[1] = make(chan pdSessionReply, 1)
				}
			case "query":
				path += "?"
			case "duplicate-key":
				data = strings.TrimSuffix(data, "}") + `,"control_instance":"` + instance + `"}`
			case "extra-field":
				data = strings.TrimSuffix(data, "}") + `,"start":true}`
			case "setup-lock":
				n.opMu.Lock()
				defer n.opMu.Unlock()
			}
			r := httptest.NewRequest(http.MethodPost, path, strings.NewReader(data))
			r.RemoteAddr = "192.168.50.20:25000"
			r.Header.Set("Authorization", "Bearer "+token)
			if mode == "canceled" {
				ctx, cancel := context.WithCancel(r.Context())
				cancel()
				r = r.WithContext(ctx)
			}
			w := httptest.NewRecorder()
			NewAPI(n).ServeHTTP(w, r)
			if mode != "ready" {
				if w.Code < 400 || len(n.serviceRestart) != 0 || n.serviceRestartPending {
					t.Fatalf("unsafe restart: %d %s", w.Code, w.Body.String())
				}
				return
			}
			if w.Code != 202 || len(n.serviceRestart) != 1 || !n.serviceRestartPending || !strings.Contains(w.Body.String(), instance) {
				t.Fatalf("restart admission: %d %s", w.Code, w.Body.String())
			}
			if n.checkToken(owner) {
				t.Fatal("old-process mutation authority survived restart admission")
			}
			duplicate := requestLocal(n, http.MethodPost, path, body, owner)
			if duplicate.Code != 401 || len(n.serviceRestart) != 1 {
				t.Fatal("duplicate restart admitted")
			}
			start := requestLocal(n, http.MethodPost, "/v1/aetherpd/start", pdStartFixture, owner)
			if start.Code != 401 || n.pdStarting != nil || n.pdSession != nil {
				t.Fatal("restart allowed a correction session")
			}
		})
	}
}
