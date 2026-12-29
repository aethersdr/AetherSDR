package main

import (
	"context"
	"encoding/json"
	"errors"
	"io"
	"log"
	"net/http"
	"net/netip"
	"regexp"
	"strings"
	"time"
)

// ProvisionPort is where AetherSDR reaches the shim on the radio's LAN
// address. It is outside every port SmartSDR uses (4991-4994, 42607, 22,
// 123, 2947, 5000, 30001).
const ProvisionPort = 48992

// The provisioning API speaks plain HTTP on the LAN. The radio's own API and
// image upload are unauthenticated on the LAN, so first use is open, matching
// that trust. After that every change needs the admin token issued on first
// use. The auth key crosses the LAN in the clear but is single-use and spent
// within seconds by the tailnet login; it is never stored or logged.

var (
	authKeyRe  = regexp.MustCompile(`^tskey-[A-Za-z0-9_-]{8,200}$`)
	hostnameRe = regexp.MustCompile(`^[a-z0-9]([a-z0-9-]{0,61}[a-z0-9])?$`)
	allowRe    = regexp.MustCompile(`^(tag:[a-z0-9-]{1,63}|[A-Za-z0-9._%+-]{1,64}@[A-Za-z0-9.-]{1,190}|[A-Za-z0-9._-]{1,64}@github)$`)
)

type provisionRequest struct {
	AuthKey  string   `json:"auth_key"`
	Hostname string   `json:"hostname"`
	Allow    []string `json:"allow"`
	Routes   []string `json:"routes"`
	// Optional; absent means share discovered devices (the default).
	ShareDiscovered *bool `json:"share_discovered"`
}

type routesRequest struct {
	Routes          []string `json:"routes"`
	ShareDiscovered *bool    `json:"share_discovered"`
}

func validRoutes(routes []string) error {
	if len(routes) > 16 {
		return errors.New("at most 16 shared LAN devices")
	}
	for _, r := range routes {
		if _, err := parseRoute(r); err != nil {
			return err
		}
	}
	return nil
}

type announceRequest struct {
	Announce   string   `json:"announce"`
	AnnounceTo []string `json:"announce_to"`
}

var nodeIDRe = regexp.MustCompile(`^[A-Za-z0-9]{1,64}$`)

func validAnnounce(req announceRequest) error {
	switch req.Announce {
	case announceAll, announceOnly, announceOff:
	default:
		return errors.New(`announce must be "all", "only" or "off"`)
	}
	if len(req.AnnounceTo) > maxAnnounceTargets {
		return errors.New("too many devices to announce to")
	}
	for _, id := range req.AnnounceTo {
		if !nodeIDRe.MatchString(id) {
			return errors.New("announce_to lists tailnet node IDs")
		}
	}
	return nil
}

type allowRequest struct {
	Allow []string `json:"allow"`
}

type apiError struct {
	Error string `json:"error"`
}

func writeJSON(w http.ResponseWriter, code int, v any) {
	w.Header().Set("Content-Type", "application/json")
	w.Header().Set("Cache-Control", "no-store")
	w.WriteHeader(code)
	_ = json.NewEncoder(w).Encode(v)
}

func validAllow(allow []string) bool {
	if len(allow) > 32 {
		return false
	}
	for _, a := range allow {
		if !allowRe.MatchString(a) {
			return false
		}
	}
	return true
}

// lanAddr reports whether a is on the radio's LAN: private or link-local,
// and not its internal container network.
func lanAddr(a netip.Addr) bool {
	return !containerNet.Contains(a) && (a.IsPrivate() || a.IsLinkLocalUnicast())
}

// lanOnly admits callers on private or link-local addresses, excluding the
// radio's internal container network (172.30.1.0/24), so another container
// cannot provision the shim. The tailnet side never reaches this server: it
// lives in tsnet's own network stack.
func lanOnly(next http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		ap, err := netip.ParseAddrPort(r.RemoteAddr)
		if err != nil {
			writeJSON(w, http.StatusForbidden, apiError{"unknown caller"})
			return
		}
		ip := ap.Addr().Unmap()
		if !lanAddr(ip) {
			log.Printf("api: refused %s %s from %s", r.Method, r.URL.Path, ip)
			writeJSON(w, http.StatusForbidden, apiError{"only LAN callers may use this API"})
			return
		}
		next.ServeHTTP(w, r)
	})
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

// NewAPI returns the provisioning HTTP handler for n.
func NewAPI(n *Node) http.Handler {
	read := func(context.Context) (aetherPDStatus, error) { return aetherPDStatus{}, errAetherPDNotManaged }
	if n.pdProcess != nil {
		read = n.pdProcess.queryStatus
	}
	return newAPIWithAetherPDReader(n, read)
}

func newAPIWithAetherPDReader(n *Node, read func(context.Context) (aetherPDStatus, error)) http.Handler {
	mux := http.NewServeMux()
	// The token is checked by the Node, inside the same lock as the change
	// it authorizes; checked here, a token rotated by a concurrent provision
	// could still authorize a queued change.
	unauthorized := func(w http.ResponseWriter) {
		time.Sleep(500 * time.Millisecond)
		writeJSON(w, http.StatusUnauthorized, apiError{errUnauthorized.Error()})
	}

	mux.HandleFunc("GET /v1/status", func(w http.ResponseWriter, r *http.Request) {
		st := n.Status()
		if !n.checkToken(bearer(r)) {
			st.hideDevices()
		}
		writeJSON(w, http.StatusOK, st)
	})
	mux.HandleFunc("POST /v1/owner-key", ownerKeyHandler(n))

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

	mux.HandleFunc("POST /v1/provision", func(w http.ResponseWriter, r *http.Request) {
		var req provisionRequest
		if err := decode(r, &req); err != nil {
			writeJSON(w, http.StatusBadRequest, apiError{"malformed request"})
			return
		}
		// No auth key means sign-in by URL (login.go), shown as a QR code.
		req.AuthKey = strings.TrimSpace(req.AuthKey)
		if req.AuthKey != "" && !authKeyRe.MatchString(req.AuthKey) {
			writeJSON(w, http.StatusBadRequest, apiError{"that doesn't look like a Tailscale auth key (tskey-…)"})
			return
		}
		if req.Hostname == "" {
			req.Hostname = "flex-radio"
		}
		if !hostnameRe.MatchString(req.Hostname) {
			writeJSON(w, http.StatusBadRequest, apiError{"hostname must be lowercase letters, digits and dashes"})
			return
		}
		if !validAllow(req.Allow) {
			writeJSON(w, http.StatusBadRequest, apiError{"allowlist entries must be tailnet logins or tag:names"})
			return
		}
		if err := validRoutes(req.Routes); err != nil {
			writeJSON(w, http.StatusBadRequest, apiError{"shared LAN devices: " + err.Error()})
			return
		}
		log.Printf("api: provisioning requested by %s (hostname %q)", r.RemoteAddr, req.Hostname)
		var token, authURL string
		var err error
		if req.AuthKey == "" {
			token, authURL, err = n.ProvisionInteractive(bearer(r), req.Hostname, req.Allow, req.Routes, req.ShareDiscovered)
		} else {
			token, err = n.Provision(bearer(r), req.AuthKey, req.Hostname, req.Allow, req.Routes, req.ShareDiscovered)
		}
		if errors.Is(err, errUnauthorized) {
			unauthorized(w)
			return
		}
		if err != nil && token == "" {
			writeJSON(w, http.StatusBadGateway, apiError{"could not join the tailnet: " + err.Error()})
			return
		}
		// An interactive join that failed after saving its token still
		// returns the token, with the error: the caller must keep it to
		// change or sign out the node it now owns.
		reply := struct {
			AdminToken string `json:"admin_token"`
			AuthURL    string `json:"auth_url,omitempty"`
			Error      string `json:"error,omitempty"`
			Status     Status `json:"status"`
		}{AdminToken: token, AuthURL: authURL, Status: n.Status()}
		if err != nil {
			reply.Error = err.Error()
		}
		writeJSON(w, http.StatusOK, reply)
	})

	// The sign-in URL while the node waits for one, to the admin-token holder
	// only: whoever opens it first claims the radio.
	mux.HandleFunc("GET /v1/login", func(w http.ResponseWriter, r *http.Request) {
		reply, err := n.Login(bearer(r))
		if errors.Is(err, errUnauthorized) {
			unauthorized(w)
			return
		}
		writeJSON(w, http.StatusOK, reply)
	})

	mux.HandleFunc("PUT /v1/allow", func(w http.ResponseWriter, r *http.Request) {
		var req allowRequest
		if err := decode(r, &req); err != nil || !validAllow(req.Allow) {
			writeJSON(w, http.StatusBadRequest, apiError{"allowlist entries must be tailnet logins or tag:names"})
			return
		}
		if err := n.SetAllow(bearer(r), req.Allow); errors.Is(err, errUnauthorized) {
			unauthorized(w)
			return
		} else if errors.Is(err, errAccessListRetired) {
			writeJSON(w, http.StatusBadRequest, apiError{err.Error()})
			return
		} else if err != nil {
			writeJSON(w, http.StatusInternalServerError, apiError{err.Error()})
			return
		}
		writeJSON(w, http.StatusOK, n.Status())
	})

	mux.HandleFunc("PUT /v1/routes", func(w http.ResponseWriter, r *http.Request) {
		var req routesRequest
		if err := decode(r, &req); err != nil {
			writeJSON(w, http.StatusBadRequest, apiError{"malformed request"})
			return
		}
		if err := validRoutes(req.Routes); err != nil {
			writeJSON(w, http.StatusBadRequest, apiError{"shared LAN devices: " + err.Error()})
			return
		}
		if err := n.SetSharing(bearer(r), req.Routes, req.ShareDiscovered); errors.Is(err, errUnauthorized) {
			unauthorized(w)
			return
		} else if err != nil {
			writeJSON(w, http.StatusInternalServerError, apiError{err.Error()})
			return
		}
		writeJSON(w, http.StatusOK, n.Status())
	})

	mux.HandleFunc("PUT /v1/announce", func(w http.ResponseWriter, r *http.Request) {
		var req announceRequest
		if err := decode(r, &req); err != nil {
			writeJSON(w, http.StatusBadRequest, apiError{"malformed request"})
			return
		}
		if err := validAnnounce(req); err != nil {
			writeJSON(w, http.StatusBadRequest, apiError{err.Error()})
			return
		}
		if err := n.SetAnnounce(bearer(r), req.Announce, req.AnnounceTo); errors.Is(err, errUnauthorized) {
			unauthorized(w)
			return
		} else if err != nil {
			writeJSON(w, http.StatusInternalServerError, apiError{err.Error()})
			return
		}
		writeJSON(w, http.StatusOK, n.Status())
	})

	mux.HandleFunc("POST /v1/signout", func(w http.ResponseWriter, r *http.Request) {
		log.Printf("api: sign-out requested by %s", r.RemoteAddr)
		if err := n.SignOut(bearer(r)); errors.Is(err, errUnauthorized) {
			unauthorized(w)
			return
		} else if err != nil {
			// The status says whether the node is still provisioned: if it
			// is, nothing changed and the client keeps its token.
			writeJSON(w, http.StatusInternalServerError, struct {
				Error  string `json:"error"`
				Status Status `json:"status"`
			}{err.Error(), n.Status()})
			return
		}
		writeJSON(w, http.StatusOK, n.Status())
	})
	// Apps on the radio itself publish a port to the tailnet here. This is
	// the one path for callers lanOnly refuses: it is open only to the
	// radio, and it can only publish a port already reachable on the LAN.
	local := http.NewServeMux()
	local.HandleFunc("POST /v1/local/expose", func(w http.ResponseWriter, r *http.Request) {
		var req struct {
			Port int    `json:"port"`
			Name string `json:"name"`
		}
		if err := decode(r, &req); err != nil {
			writeJSON(w, http.StatusBadRequest, apiError{"bad request: " + err.Error()})
			return
		}
		lease, listening, err := n.exposed.register(req.Port, req.Name)
		switch {
		case errors.Is(err, errExposeConflict):
			writeJSON(w, http.StatusConflict, apiError{err.Error()})
			return
		case errors.Is(err, errExposeListen), errors.Is(err, errExposeLookup):
			writeJSON(w, http.StatusServiceUnavailable, apiError{err.Error()})
			return
		case err != nil:
			writeJSON(w, http.StatusBadRequest, apiError{err.Error()})
			return
		}
		// listening is false while the tailnet node is down; the port opens
		// when it comes up.
		writeJSON(w, http.StatusOK, map[string]any{"port": req.Port, "expires_in_s": int(lease.Seconds()),
			"listening": listening})
	})
	lan := lanOnly(mux)
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if !strings.HasPrefix(r.URL.Path, "/v1/local/") {
			lan.ServeHTTP(w, r)
			return
		}
		ap, err := netip.ParseAddrPort(r.RemoteAddr)
		if err != nil || !n.localCaller(ap.Addr()) {
			writeJSON(w, http.StatusForbidden, apiError{"only apps on the radio may use this API"})
			return
		}
		local.ServeHTTP(w, r)
	})
}

// ServeAPI runs the provisioning API. It starts before, and independently
// of, the tailnet, so a radio with no internet yet can still be provisioned.
func ServeAPI(n *Node, addr string) {
	srv := &http.Server{
		Addr:              addr,
		Handler:           NewAPI(n),
		ReadHeaderTimeout: 5 * time.Second,
		ReadTimeout:       10 * time.Second,
		WriteTimeout:      120 * time.Second, // provisioning waits for the tailnet login
		MaxHeaderBytes:    8 << 10,
	}
	for {
		err := srv.ListenAndServe()
		if errors.Is(err, http.ErrServerClosed) {
			return
		}
		log.Printf("api: %v; retrying", err)
		time.Sleep(5 * time.Second)
	}
}
