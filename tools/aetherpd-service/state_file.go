package main

import (
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
)

// The authenticated native installer can transfer at most 64 KiB per identity
// file (pd_state_transfer.c). Include JSON/base64 overhead in this limit.
const nativeStateFileLimit = 64 * 1024

var errNativeStateLimit = errors.New("native identity file exceeds the 64 KiB limit")
var errNativeCommitUncertain = errors.New("native identity replacement durability or selection is uncertain")
var errNativeStateUnavailable = errors.New("native identity is unavailable; explicit recovery required")

// Per-write operations allow independent file/directory sync failures in tests
// without global hooks or another persistent file.
type nativeStateCommitOps struct {
	sync   func(*os.File) error
	rename func(*os.File, string, string) error
}

func nativeStateCommitOperations() nativeStateCommitOps {
	return nativeStateCommitOps{sync: (*os.File).Sync, rename: renameNativeStateFileAt}
}

func readNativeStateFile(path string) ([]byte, error) {
	f, err := openNativeStateFile(path, false)
	if err != nil {
		return nil, err
	}
	defer f.Close()
	info, err := f.Stat()
	if err != nil {
		return nil, err
	}
	if !info.Mode().IsRegular() {
		return nil, errors.New("native identity is not a regular file")
	}
	if info.Size() > nativeStateFileLimit {
		return nil, errNativeStateLimit
	}
	data, err := io.ReadAll(io.LimitReader(f, nativeStateFileLimit+1))
	if err != nil {
		return nil, err
	}
	if len(data) > nativeStateFileLimit {
		return nil, errNativeStateLimit
	}
	return data, nil
}

// A fixed, private temporary name bounds crash remnants to one file per
// identity. Callers serialize writes. Sync the parent before mutation and again
// after file sync and rename. An error after rename is an uncertain commit,
// not proof that the previous file remains selected.
func writeNativeStateFile(path string, data []byte) error {
	return writeNativeStateFileWithOps(path, data, nativeStateCommitOperations())
}

func writeNativeStateFileWithOps(path string, data []byte, ops nativeStateCommitOps) (err error) {
	if len(data) > nativeStateFileLimit {
		return errNativeStateLimit
	}
	parent, err := openNativeStateDirectory(filepath.Dir(path))
	if err != nil {
		return err
	}
	defer parent.Close()
	if err = ops.sync(parent); err != nil {
		return err
	}
	parentInfo, err := parent.Stat()
	if err != nil {
		return err
	}
	selectedParent := func() error {
		current, statErr := os.Lstat(filepath.Dir(path))
		if statErr != nil {
			return statErr
		}
		if !os.SameFile(parentInfo, current) {
			return errors.New("native identity parent changed")
		}
		return nil
	}
	if err = selectedParent(); err != nil {
		return err
	}
	name := filepath.Base(path)
	temporary := name + ".tmp"
	f, err := openNativeStateFileAt(parent, temporary)
	if err != nil {
		return err
	}
	defer func() {
		f.Close()
		if err != nil {
			removeNativeStateFileAt(parent, temporary)
		}
	}()
	if err = f.Chmod(0600); err != nil {
		return err
	}
	if err = f.Truncate(0); err != nil {
		return err
	}
	if _, err = f.Write(data); err != nil {
		return err
	}
	if err = ops.sync(f); err != nil {
		return err
	}
	if err = f.Close(); err != nil {
		return err
	}
	if err = ops.rename(parent, temporary, name); err != nil {
		return err
	}
	if err = ops.sync(parent); err != nil {
		return fmt.Errorf("%w: %w", errNativeCommitUncertain, err)
	}
	if err = selectedParent(); err != nil {
		return fmt.Errorf("%w: %w", errNativeCommitUncertain, err)
	}
	return nil
}
