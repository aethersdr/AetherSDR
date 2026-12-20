package main

import (
	"archive/tar"
	"compress/gzip"
	"encoding/json"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"slices"
	"strings"
	"testing"
)

// The container image turns off Tailscale's log uploads, as the native
// launcher does.
func TestImageTurnsOffTailscaleLogUploads(t *testing.T) {
	py, err := exec.LookPath("python3")
	if err != nil {
		t.Skip("python3 not found")
	}
	dir := t.TempDir()
	bin, lic, out := filepath.Join(dir, "bin"), filepath.Join(dir, "LICENSES"), filepath.Join(dir, "image.tar.gz")
	for _, f := range []string{bin, lic} {
		if err := os.WriteFile(f, []byte("x"), 0o644); err != nil {
			t.Fatal(err)
		}
	}
	if b, err := exec.Command(py, "-I", "mkimage.py", bin, lic, "0.0.0", out).CombinedOutput(); err != nil {
		t.Fatalf("mkimage.py: %v\n%s", err, b)
	}
	files := imageFiles(t, out)
	blob := func(digest string) []byte {
		return files["blobs/sha256/"+strings.TrimPrefix(digest, "sha256:")]
	}
	var index struct{ Manifests []struct{ Digest string } }
	var manifest struct{ Config struct{ Digest string } }
	var config struct{ Config struct{ Env []string } }
	if json.Unmarshal(files["index.json"], &index) != nil || len(index.Manifests) != 1 ||
		json.Unmarshal(blob(index.Manifests[0].Digest), &manifest) != nil ||
		json.Unmarshal(blob(manifest.Config.Digest), &config) != nil {
		t.Fatal("could not read the image config")
	}
	if !slices.Contains(config.Config.Env, "TS_NO_LOGS_NO_SUPPORT=true") {
		t.Fatalf("image Env %q lacks TS_NO_LOGS_NO_SUPPORT=true", config.Config.Env)
	}
}

// imageFiles reads a gzipped OCI layout tarball into name -> contents.
func imageFiles(t *testing.T, path string) map[string][]byte {
	t.Helper()
	f, err := os.Open(path)
	if err != nil {
		t.Fatal(err)
	}
	defer f.Close()
	zr, err := gzip.NewReader(f)
	if err != nil {
		t.Fatal(err)
	}
	files := map[string][]byte{}
	tr := tar.NewReader(zr)
	for {
		h, err := tr.Next()
		if err == io.EOF {
			return files
		}
		if err != nil {
			t.Fatal(err)
		}
		if h.Typeflag == tar.TypeReg {
			if files[h.Name], err = io.ReadAll(tr); err != nil {
				t.Fatal(err)
			}
		}
	}
}
