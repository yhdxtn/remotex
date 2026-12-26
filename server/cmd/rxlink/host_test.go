//go:build windows || linux

package main

import (
	"bytes"
	"crypto/tls"
	"os"
	"path/filepath"
	"testing"
)

func TestSessionHostConfig(t *testing.T) {
	var previous []byte
	for range 2 {
		dir := t.TempDir()
		path, err := writeHostConfig(dir, "capture = x11\n")
		if err != nil {
			t.Fatal(err)
		}
		conf, err := os.ReadFile(path)
		if err != nil {
			t.Fatal(err)
		}
		for _, setting := range []string{"bind_address = 127.0.0.1", "upnp = disabled",
			"lan_encryption_mode = 2", "wan_encryption_mode = 2", "capture = x11",
			"file_state = " + filepath.ToSlash(filepath.Join(dir, "state.json"))} {
			if !bytes.Contains(conf, []byte(setting+"\n")) {
				t.Errorf("missing setting %s", setting)
			}
		}
		cert, err := tls.LoadX509KeyPair(filepath.Join(dir, "server.crt"), filepath.Join(dir, "server.key"))
		if err != nil {
			t.Fatal(err)
		}
		if bytes.Equal(previous, cert.Certificate[0]) {
			t.Fatal("Sunshine identity reused across sessions")
		}
		previous = cert.Certificate[0]
	}
}
