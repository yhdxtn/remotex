//go:build windows || linux

package main

import (
	"context"
	"crypto/rand"
	"crypto/rsa"
	"crypto/sha256"
	"crypto/x509"
	"crypto/x509/pkix"
	"encoding/json"
	"encoding/pem"
	"errors"
	"fmt"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strings"
	"time"
)

// A new Sunshine identity is valid only for this session. Allow the same
// two-minute clock skew as Moonlight's ephemeral client certificate.
func writeHostIdentity(dir string) error {
	key, err := rsa.GenerateKey(rand.Reader, 2048)
	if err != nil {
		return err
	}
	now := time.Now()
	cert := &x509.Certificate{
		Subject:     pkix.Name{CommonName: "RemoteX GameStream"},
		NotBefore:   now.Add(-2 * time.Minute),
		NotAfter:    now.Add(time.Hour),
		IPAddresses: []net.IP{net.IPv4(127, 0, 0, 1), net.IPv4(127, 0, 0, 2)},
		KeyUsage:    x509.KeyUsageDigitalSignature | x509.KeyUsageKeyEncipherment,
		ExtKeyUsage: []x509.ExtKeyUsage{x509.ExtKeyUsageServerAuth},
	}
	der, err := x509.CreateCertificate(rand.Reader, cert, cert, &key.PublicKey, key)
	if err != nil {
		return err
	}
	private := pem.EncodeToMemory(&pem.Block{Type: "RSA PRIVATE KEY", Bytes: x509.MarshalPKCS1PrivateKey(key)})
	if err := os.WriteFile(filepath.Join(dir, "server.key"), private, 0600); err != nil {
		return err
	}
	return os.WriteFile(filepath.Join(dir, "server.crt"), pem.EncodeToMemory(&pem.Block{Type: "CERTIFICATE", Bytes: der}), 0600)
}

func writeHostConfig(dir, options string) (string, error) {
	if !filepath.IsAbs(dir) || strings.ContainsAny(dir, "\r\n#") {
		return "", errors.New("unsafe Sunshine configuration path")
	}
	if err := writeHostIdentity(dir); err != nil {
		return "", err
	}
	salt := rand.Text()
	state, _ := json.Marshal(map[string]string{"username": "RemoteX", "salt": salt, "password": fmt.Sprintf("%X", sha256.Sum256([]byte(rand.Text()+salt)))})
	if err := os.WriteFile(filepath.Join(dir, "state.json"), state, 0600); err != nil {
		return "", err
	}
	if err := os.WriteFile(filepath.Join(dir, "apps.json"), []byte(`{"env":{},"apps":[{"name":"Desktop","image-path":"desktop.png"}]}`), 0600); err != nil {
		return "", err
	}
	conf := `bind_address = 127.0.0.1
address_family = ipv4
port = 47989
origin_web_ui_allowed = pc
upnp = disabled
lan_encryption_mode = 2
wan_encryption_mode = 2
system_tray = disabled
controller = disabled
hevc_mode = 1
av1_mode = 1
` + options
	for field, name := range map[string]string{"file_apps": "apps.json", "file_state": "state.json", "log_path": "host.log", "cert": "server.crt", "pkey": "server.key"} {
		conf += field + " = " + filepath.ToSlash(filepath.Join(dir, name)) + "\n"
	}
	file := filepath.Join(dir, "sunshine.conf")
	if err := os.WriteFile(file, []byte(conf), 0600); err != nil {
		return "", err
	}
	return file, nil
}

func prepareHost(ctx context.Context, secureHost bool) (func(context.Context, string) error, func(), error) {
	for _, port := range tcpPorts {
		l, e := net.Listen("tcp4", addr(false, port))
		if e != nil {
			return nil, nil, fmt.Errorf("Sunshine port %d is in use", port)
		}
		l.Close()
	}
	base, engine, options, err := hostPaths(secureHost)
	if err != nil {
		return nil, nil, err
	}
	dir, err := os.MkdirTemp(base, "remotex-session-")
	if err != nil {
		return nil, nil, err
	}
	defer func() {
		if err != nil {
			_ = os.RemoveAll(dir)
		}
	}()
	file, err := writeHostConfig(dir, options)
	if err != nil {
		return nil, nil, err
	}
	cmd := exec.CommandContext(ctx, engine, file, "-0")
	cmd.Dir = filepath.Dir(engine)
	input, err := cmd.StdinPipe()
	if err != nil {
		return nil, nil, err
	}
	stop, err := startSunshine(cmd, dir)
	if err != nil {
		input.Close()
		return nil, nil, err
	}
	done := make(chan error, 1)
	go func() { done <- cmd.Wait(); close(done) }()
	cleanup := func() {
		input.Close()
		stop()
		<-done
		_ = os.RemoveAll(dir)
	}
	started := time.Now()
	return func(ctx context.Context, pin string) error {
		ctx, cancel := context.WithDeadline(ctx, started.Add(55*time.Second))
		defer cancel()
		// On Windows a failed loopback connect can otherwise take seconds to
		// report refusal. Probe immediately if ICE finished after Sunshine.
		dial := net.Dialer{Timeout: 60 * time.Millisecond}
		retry := time.NewTicker(60 * time.Millisecond)
		defer retry.Stop()
		for {
			conn, dialErr := dial.DialContext(ctx, "tcp4", addr(false, 47989))
			if dialErr == nil {
				conn.Close()
				if err := ctx.Err(); err != nil {
					return err
				}
				if runtime.GOOS == "linux" && desktopState() != desktopUnlocked {
					return errors.New("X11 session is no longer active and unlocked")
				}
				_, err := fmt.Fprintln(input, pin)
				return err
			}
			select {
			case <-ctx.Done():
				if errors.Is(ctx.Err(), context.DeadlineExceeded) {
					return errors.New("Sunshine startup timed out")
				}
				return ctx.Err()
			case reason := <-done:
				return fmt.Errorf("Sunshine exited before pairing: %v", reason)
			case <-retry.C:
			}
		}
	}, cleanup, nil
}
