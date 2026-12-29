package main

import (
	"io"
	"net/http"
	"time"
)

func (n *Node) restartVersionLocked() int {
	if n.serviceRestart != nil && ownerKeyHex(n.serviceInstance) {
		return 1
	}
	return 0
}

// Restart retires only an already quiet control process. No session, IQ
// selection, correction or calibration intent is carried across the exec.
func serviceRestartHandler(n *Node) http.HandlerFunc {
	return func(w http.ResponseWriter, r *http.Request) {
		token := bearer(r)
		if !n.checkToken(token) {
			writeJSON(w, 401, apiError{errUnauthorized.Error()})
			return
		}
		var id, instance string
		body, err := io.ReadAll(io.LimitReader(r.Body, 513))
		if err != nil || len(body) > 512 || r.URL.RawQuery != "" || r.URL.ForceQuery ||
			decodePDExactObject(body, map[string]any{"installation_id": &id, "control_instance": &instance}) != nil ||
			!ownerKeyHex(id) || !ownerKeyHex(instance) {
			writeJSON(w, 400, apiError{"restart accepts only its fixed installation and control-instance identity"})
			return
		}
		if !n.opMu.TryLock() {
			writeJSON(w, 409, apiError{"AetherPD setup operation is active"})
			return
		}
		defer n.opMu.Unlock()
		n.mu.Lock()
		if !n.checkTokenLocked(token) {
			n.mu.Unlock()
			writeJSON(w, 401, apiError{errUnauthorized.Error()})
			return
		}
		if r.Context().Err() != nil || n.restartVersionLocked() != 1 || n.cfg.InstallationID != id ||
			n.serviceInstance != instance || n.ownerKeyChanging || n.pdInstallActiveLocked() ||
			n.pdProcess != nil || n.pdStarting != nil ||
			(n.pdSession != nil && (!n.pdSessionStopped || !n.pdSessionCleanupConfirmed || n.pdSession.busy())) {
			n.mu.Unlock()
			writeJSON(w, 409, apiError{"stop AetherPD and confirm cleanup before restarting this service"})
			return
		}
		// All authenticated operations recheck this gate at their final admission.
		n.serviceRestartPending = true
		queue := n.serviceRestart
		n.mu.Unlock()
		controller := http.NewResponseController(w)
		_ = controller.SetWriteDeadline(time.Now().Add(2 * time.Second))
		writeJSON(w, 202, map[string]string{"state": "restart_requested", "installation_id": id, "control_instance": instance})
		if controller.Flush() != nil {
			n.mu.Lock()
			n.serviceRestartPending = false
			n.mu.Unlock()
			return
		}
		queue <- struct{}{}
	}
}
