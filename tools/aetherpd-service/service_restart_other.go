//go:build !linux

package main

import "errors"

func configureServiceRestart(n *Node) {}
func reexecControlService() error {
	return errors.New("service restart requires the native Linux installation")
}
