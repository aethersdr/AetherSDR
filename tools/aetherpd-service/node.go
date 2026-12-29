package main

import (
	"bytes"
	"context"
	"crypto/sha256"
	"crypto/subtle"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"sync"
)

var errBusy = errors.New("AetherPD control is busy")

var errUnauthorized = errors.New("AetherPD control credential required")

type controlConfig struct {
	Name           string `json:"name"`
	Service        string `json:"service"`
	Schema         int    `json:"schema"`
	TokenSHA256    string `json:"token_sha256"`
	InstallationID string `json:"installation_id"`
}

// Node owns only the local PD control credential and bounded DSP session.
// StateDir belongs to AetherPD; no remote-access identity is opened here.
type Node struct {
	pdInstall                 *pdInstallTask
	pdInstallRun              pdInstallRun
	pdProcess                 *aetherPDProcess
	pdSession                 *pdSessionChannel
	pdStarting                *pdSessionStart
	pdSessionStopped          bool
	pdSessionCleanupConfirmed bool
	pdSessionDial             func(context.Context, pdStartIdentity) (*pdSessionChannel, error)
	ownerKeyChanging          bool
	serviceRestartPending     bool
	serviceInstance           string
	serviceRestart            chan struct{}
	nativeStateUnavailable    bool
	configMu                  sync.Mutex
	opMu                      sync.Mutex
	mu                        sync.Mutex
	cfg                       controlConfig
	StateDir                  string
	RunDir                    string
}

func sha256Hex(s string) string { sum := sha256.Sum256([]byte(s)); return hex.EncodeToString(sum[:]) }
func (n *Node) checkTokenLocked(token string) bool {
	return !n.nativeStateUnavailable && !n.serviceRestartPending && ownerKeyHex(token) && ownerKeyHex(n.cfg.TokenSHA256) &&
		subtle.ConstantTimeCompare([]byte(sha256Hex(token)), []byte(n.cfg.TokenSHA256)) == 1
}
func (n *Node) checkToken(token string) bool {
	n.mu.Lock()
	defer n.mu.Unlock()
	return n.checkTokenLocked(token)
}
func (n *Node) beginOp(token string, firstUse bool) (func(), error) {
	n.opMu.Lock()
	if firstUse || !n.checkToken(token) {
		n.opMu.Unlock()
		return nil, errUnauthorized
	}
	return n.opMu.Unlock, nil
}
func (n *Node) cfgPath() string { return filepath.Join(n.StateDir, "control.json") }
func validControlName(value string) bool {
	if len(value) == 0 || len(value) > 63 || value[0] == '-' || value[len(value)-1] == '-' {
		return false
	}
	for _, c := range value {
		if !(c >= 'a' && c <= 'z' || c >= '0' && c <= '9' || c == '-') {
			return false
		}
	}
	return true
}
func (n *Node) load() error {
	n.nativeStateUnavailable = true
	info, err := os.Lstat(n.StateDir)
	if err != nil || !info.IsDir() || info.Mode().Perm() != 0700 {
		return errors.New("private AetherPD state directory required")
	}
	data, err := readNativeStateFile(n.cfgPath())
	if err != nil {
		n.nativeStateUnavailable = true
		return err
	}
	var cfg controlConfig
	decoder := json.NewDecoder(bytes.NewReader(data))
	decoder.DisallowUnknownFields()
	err = decoder.Decode(&cfg)
	if err != nil || decoder.Decode(new(any)) != io.EOF || !validControlName(cfg.Name) || cfg.Service != "aetherpd" || cfg.Schema != 1 ||
		!ownerKeyHex(cfg.TokenSHA256) || !ownerKeyHex(cfg.InstallationID) {
		n.nativeStateUnavailable = true
		return errors.New("invalid AetherPD control identity")
	}
	n.cfg = cfg
	n.nativeStateUnavailable = false
	return nil
}
func (n *Node) saveConfigLocked(cfg controlConfig) error {
	data, err := json.Marshal(cfg)
	if err != nil {
		return err
	}
	if err = writeNativeStateFile(n.cfgPath(), data); errors.Is(err, errNativeCommitUncertain) {
		n.mu.Lock()
		n.nativeStateUnavailable = true
		n.retirePDSessionLocked()
		if n.pdProcess != nil {
			n.pdProcess.Stop()
		}
		n.mu.Unlock()
	}
	return err
}
func (n *Node) Status() any {
	n.mu.Lock()
	defer n.mu.Unlock()
	state := "ready"
	if n.nativeStateUnavailable {
		state = "unavailable"
	}
	return struct {
		Name            string `json:"name"`
		Service         string `json:"service"`
		Version         string `json:"version"`
		State           string `json:"state"`
		ControlVersion  int    `json:"control_version"`
		OwnerKeyVersion int    `json:"owner_key_version"`
		InstallationID  string `json:"installation_id"`
		RestartVersion  int    `json:"service_restart_version,omitempty"`
		ControlInstance string `json:"control_instance,omitempty"`
	}{n.cfg.Name, "aetherpd", serviceVersion, state, 1, 1, n.cfg.InstallationID, n.restartVersionLocked(), n.serviceInstance}
}
func (n *Node) validateState() error {
	if n.StateDir == "" || n.RunDir == "" {
		n.nativeStateUnavailable = true
		return fmt.Errorf("AetherPD state and runtime directories are required")
	}
	return n.load()
}
