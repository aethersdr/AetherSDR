package main

import (
	"context"
	"encoding/json"
	"errors"
	"io"
	"net/http"
	"net/netip"
	"strings"
)

const ServicePort = 48995

type apiError struct {
	Error string `json:"error"`
}

func writeJSON(w http.ResponseWriter, code int, v any) {
	w.Header().Set("Content-Type", "application/json")
	w.Header().Set("Cache-Control", "no-store")
	w.WriteHeader(code)
	_ = json.NewEncoder(w).Encode(v)
}

func bearer(r *http.Request) string {
	h := r.Header.Get("Authorization")
	if t, ok := strings.CutPrefix(h, "Bearer "); ok {
		return strings.TrimSpace(t)
	}
	return ""
}

func decode(r *http.Request, v any) error {
	dec := json.NewDecoder(io.LimitReader(r.Body, 4096))
	dec.DisallowUnknownFields()
	return dec.Decode(v)
}

func NewAPI(n *Node) http.Handler {
	read := func(context.Context) (aetherPDStatus, error) { return aetherPDStatus{}, errAetherPDNotManaged }
	if n.pdProcess != nil {
		read = n.pdProcess.queryStatus
	}
	return newAPIWithAetherPDReader(n, read)
}
func newAPIWithAetherPDReader(n *Node, read func(context.Context) (aetherPDStatus, error)) http.Handler {
	mux := http.NewServeMux()
	unauthorized := func(w http.ResponseWriter) { writeJSON(w, http.StatusUnauthorized, apiError{errUnauthorized.Error()}) }
	mux.HandleFunc("GET /v1/status", func(w http.ResponseWriter, r *http.Request) { writeJSON(w, http.StatusOK, n.Status()) })
	mux.HandleFunc("POST /v1/owner-key", ownerKeyHandler(n))
	mux.HandleFunc("POST /v1/service/restart", serviceRestartHandler(n))
	mux.HandleFunc("GET /v1/aetherpd/installation", aetherPDInstallationHandler(n, readPDInstallation))
	mux.HandleFunc("POST /v1/aetherpd/install-request", aetherPDInstallRequestHandler(n))
	mux.HandleFunc("GET /v1/aetherpd/install-request/{requestID}", aetherPDInstallStateHandler(n, false))
	mux.HandleFunc("DELETE /v1/aetherpd/install-request/{requestID}", aetherPDInstallStateHandler(n, true))
	mux.HandleFunc("POST /v1/aetherpd/start", aetherPDStartHandler(n))
	mux.HandleFunc("POST /v2/aetherpd/start", aetherPDStartVersionHandler(n, true))
	mux.HandleFunc("POST /v1/aetherpd/test-unkey", aetherPDTestUnkeyHandler(n, pdTestBegin))
	mux.HandleFunc("GET /v1/aetherpd/test-unkey/{testID}", aetherPDTestUnkeyHandler(n, pdTestStatus))
	mux.HandleFunc("POST /v1/aetherpd/test-unkey/{testID}/stop", aetherPDTestUnkeyHandler(n, pdTestStop))
	mux.HandleFunc("POST /v1/aetherpd/capture", aetherPDCaptureHandler(n, pdCaptureBegin))
	mux.HandleFunc("POST /v3/aetherpd/capture", aetherPDCaptureHandler(n, pdCaptureBeginWithTones))
	mux.HandleFunc("POST /v2/aetherpd/capture", aetherPDCaptureHandler(n, pdCaptureBeginWithSource))
	mux.HandleFunc("GET /v1/aetherpd/capture/{captureID}/{chunk}", aetherPDCaptureHandler(n, pdCaptureReadFirst))
	mux.HandleFunc("POST /v4/aetherpd/capture/{count}", aetherPDCaptureBatchHandler(n, true))
	mux.HandleFunc("GET /v4/aetherpd/capture/{captureID}/{frame}/{chunk}", aetherPDCaptureBatchHandler(n, false))
	mux.HandleFunc("GET /v1/aetherpd/status", aetherPDSessionHandler(n, 'S', aetherPDStatusHandler(n, read)))
	mux.HandleFunc("POST /v1/aetherpd/correction/enable", aetherPDSessionHandler(n, '1', aetherPDCalibrationHandler(n, '1')))
	mux.HandleFunc("POST /v1/aetherpd/correction/bypass", aetherPDSessionHandler(n, '0', aetherPDCalibrationHandler(n, '0')))
	mux.HandleFunc("POST /v2/aetherpd/measurement/arm", aetherPDToneArmHandler(n))
	mux.HandleFunc("POST /v1/aetherpd/measurement/arm", aetherPDSessionHandler(n, 'M', aetherPDCalibrationHandler(n, 'M')))
	mux.HandleFunc("POST /v1/aetherpd/calibration/arm", aetherPDSessionHandler(n, 'A', aetherPDCalibrationHandler(n, 'A')))
	mux.HandleFunc("POST /v1/aetherpd/calibration/cancel", aetherPDSessionHandler(n, 'X', aetherPDCalibrationHandler(n, 'X')))
	mux.HandleFunc("POST /v1/aetherpd/receive/restore", aetherPDSessionHandler(n, 'R', aetherPDReceiveRestoreHandler(n)))

	mux.HandleFunc("POST /v1/aetherpd/stop", aetherPDSessionHandler(n, 'T', func(w http.ResponseWriter, r *http.Request) {
		if !n.checkToken(bearer(r)) {
			unauthorized(w)
			return
		}
		if r.URL.RawQuery != "" || r.ContentLength != 0 {
			writeJSON(w, http.StatusBadRequest, apiError{"this endpoint accepts no parameters or body"})
			return
		}
		err := n.stopAetherPD(bearer(r))
		if errors.Is(err, errUnauthorized) {
			unauthorized(w)
			return
		}
		if err != nil {
			writeJSON(w, http.StatusConflict, apiError{err.Error()})
			return
		}
		writeJSON(w, http.StatusAccepted, map[string]string{"state": "stop_requested"})
	}))

	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		address, err := netip.ParseAddrPort(r.RemoteAddr)
		if err != nil {
			writeJSON(w, 403, apiError{"unknown caller"})
			return
		}
		ip := address.Addr().Unmap()
		if (!ip.IsPrivate() && !ip.IsLinkLocalUnicast() && !ip.IsLoopback()) || netip.MustParsePrefix("172.30.1.0/24").Contains(ip) {
			writeJSON(w, 403, apiError{"only LAN callers may use this API"})
			return
		}
		mux.ServeHTTP(w, r)
	})
}
