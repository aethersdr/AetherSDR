//go:build linux

package main

import (
	"os"
	"os/exec"
	"strconv"
	"testing"
)

// Only an owned test process is re-executed. No HTTP server or radio is used.
func TestServiceReexecImage(t *testing.T) {
	switch os.Getenv("AETHERPD_REEXEC_TEST_STAGE") {
	case "before":
		if err := os.Setenv("AETHERPD_REEXEC_TEST_PID", strconv.Itoa(os.Getpid())); err != nil {
			t.Fatal(err)
		}
		if err := os.Setenv("AETHERPD_REEXEC_TEST_STAGE", "after"); err != nil {
			t.Fatal(err)
		}
		if err := reexecControlService(); err != nil {
			t.Fatal(err)
		}
		t.Fatal("exec returned")
	case "after":
		if strconv.Itoa(os.Getpid()) != os.Getenv("AETHERPD_REEXEC_TEST_PID") {
			t.Fatal("process identity changed")
		}
	default:
		cmd := exec.Command(os.Args[0], "-test.run=^TestServiceReexecImage$")
		cmd.Env = append(os.Environ(), "AETHERPD_REEXEC_TEST_STAGE=before")
		if out, err := cmd.CombinedOutput(); err != nil {
			t.Fatalf("reexec: %v: %s", err, out)
		}
	}
}
