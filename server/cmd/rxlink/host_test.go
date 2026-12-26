//go:build windows || linux

package main

import (
	"bytes"
	"context"
	"crypto/tls"
	"errors"
	"os"
	"path/filepath"
	"testing"
	"time"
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

func TestHostLaunchDuringHandshake(t *testing.T) {
	timing := hostTiming{begin: time.Now()}
	entered := make(chan struct{})
	secure := make(chan struct{})
	var paired, stopped bool
	ctx, cancel := context.WithTimeout(t.Context(), 3*time.Second)
	defer cancel()
	pair, cleanup := launchDuringHandshake(ctx, &timing, func(ctx context.Context) (pairHost, func(), error) {
		close(entered)
		select {
		case <-secure:
		case <-ctx.Done():
			return nil, nil, ctx.Err()
		}
		return func(_ context.Context, _ string) error {
			paired = true
			return nil
		}, func() { stopped = true }, nil
	})
	<-entered
	close(secure)
	if paired {
		t.Fatal("paired before the secure handshake")
	}
	err := pair(ctx, "test")
	cleanup()
	if err != nil || !paired || !stopped || timing.handshake.Before(timing.begin) {
		t.Fatalf("pairing or cleanup failed: %v", err)
	}
}

func TestHostCleanupDuringLaunch(t *testing.T) {
	entered := make(chan struct{})
	var stopped bool
	pair, cleanup := launchDuringHandshake(t.Context(), &hostTiming{}, func(ctx context.Context) (pairHost, func(), error) {
		close(entered)
		<-ctx.Done() // cancellation races with a successful process start
		return func(context.Context, string) error {
			return errors.New("paired after cancellation")
		}, func() { stopped = true }, nil
	})
	<-entered
	peer, cancel := context.WithCancel(t.Context())
	cancel()
	if err := pair(peer, "test"); !errors.Is(err, context.Canceled) {
		t.Fatal("canceled peer waited for the process")
	}
	cleanup()
	if !stopped {
		t.Fatal("cleanup returned before stopping the process")
	}
}

func TestHostLaunchError(t *testing.T) {
	failure := errors.New("startup failed")
	pair, cleanup := launchDuringHandshake(t.Context(), &hostTiming{}, func(context.Context) (pairHost, func(), error) {
		return nil, nil, failure
	})
	defer cleanup()
	if err := pair(t.Context(), "test"); !errors.Is(err, failure) {
		t.Fatalf("lost host error: %v", err)
	}
}
