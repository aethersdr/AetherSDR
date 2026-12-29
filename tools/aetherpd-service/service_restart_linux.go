//go:build linux

package main

import (
	"crypto/rand"
	"encoding/hex"
	"os"
	"syscall"
)

func configureServiceRestart(n *Node) {
	// The standalone boot entry drops privilege and supplies no DSP handoff.
	// Legacy inherited-session invocations never advertise a process restart.
	if os.Geteuid() == 0 || n.pdProcess != nil || os.Getenv("SHIM_PD_CONTROL_FD") != "" {
		return
	}
	var instance [32]byte
	if _, err := rand.Read(instance[:]); err != nil {
		return
	}
	n.serviceInstance = hex.EncodeToString(instance[:])
	n.serviceRestart = make(chan struct{}, 1)
}

func reexecControlService() error {
	// Exec the running image, not a caller-selected path or a replaced payload.
	return syscall.Exec("/proc/self/exe", os.Args, os.Environ())
}
