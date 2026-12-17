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
	"syscall"
	"time"
	"unsafe"

	"golang.org/x/sys/windows"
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

func hostJob() (windows.Handle, error) {
	job, err := windows.CreateJobObject(nil, nil)
	if err != nil {
		return 0, err
	}
	limit := windows.JOBOBJECT_EXTENDED_LIMIT_INFORMATION{}
	limit.BasicLimitInformation.LimitFlags = windows.JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
	if _, err = windows.SetInformationJobObject(job, windows.JobObjectExtendedLimitInformation, uintptr(unsafe.Pointer(&limit)), uint32(unsafe.Sizeof(limit))); err != nil {
		windows.CloseHandle(job)
		return 0, err
	}
	return job, nil
}

func prepareHost(ctx context.Context, secureHost bool) (func(context.Context, string) error, func(), error) {
	for _, port := range tcpPorts {
		l, e := net.Listen("tcp4", addr(false, port))
		if e != nil {
			return nil, nil, fmt.Errorf("Sunshine port %d is in use", port)
		}
		l.Close()
	}
	self, err := os.Executable()
	if err != nil {
		return nil, nil, err
	}
	engine := filepath.Join(filepath.Dir(self), "sunshine", "sunshine.exe")
	var base string
	if secureHost {
		base = filepath.Join(filepath.Dir(self), "runtime")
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
	if err = writeHostIdentity(dir); err != nil {
		return nil, nil, err
	}
	salt := rand.Text()
	state, _ := json.Marshal(map[string]string{"username": "RemoteX", "salt": salt, "password": fmt.Sprintf("%X", sha256.Sum256([]byte(rand.Text()+salt)))})
	if err = os.WriteFile(filepath.Join(dir, "state.json"), state, 0600); err != nil {
		return nil, nil, err
	}
	if err = os.WriteFile(filepath.Join(dir, "apps.json"), []byte(`{"env":{},"apps":[{"name":"Desktop","image-path":"desktop.png"}]}`), 0600); err != nil {
		return nil, nil, err
	}
	conf := `bind_address = 127.0.0.1
address_family = ipv4
port = 47989
origin_web_ui_allowed = pc
upnp = disabled
lan_encryption_mode = 2
wan_encryption_mode = 2
nvenc_opengl_vulkan_on_dxgi = disabled
install_steam_audio_drivers = disabled
system_tray = disabled
controller = disabled
hevc_mode = 1
av1_mode = 1
`
	for field, name := range map[string]string{"file_apps": "apps.json", "file_state": "state.json", "log_path": "host.log", "cert": "server.crt", "pkey": "server.key"} {
		conf += field + " = " + filepath.ToSlash(filepath.Join(dir, name)) + "\n"
	}
	file := filepath.Join(dir, "sunshine.conf")
	if err = os.WriteFile(file, []byte(conf), 0600); err != nil {
		return nil, nil, err
	}
	// A job closes the host if the desktop application or bridge exits.
	job, err := hostJob()
	if err != nil {
		return nil, nil, err
	}
	cmd := exec.CommandContext(ctx, engine, file, "-0")
	cmd.Dir = filepath.Dir(engine)
	cmd.SysProcAttr = &syscall.SysProcAttr{HideWindow: true}
	input, err := cmd.StdinPipe()
	if err != nil {
		windows.CloseHandle(job)
		return nil, nil, err
	}
	if err = cmd.Start(); err != nil {
		windows.CloseHandle(job)
		return nil, nil, err
	}
	done := make(chan error, 1)
	go func() { done <- cmd.Wait(); close(done) }()
	cleanup := func() {
		input.Close()
		_ = cmd.Process.Kill()
		windows.CloseHandle(job)
		<-done
		_ = os.RemoveAll(dir)
	}
	handle, err := windows.OpenProcess(windows.PROCESS_SET_QUOTA|windows.PROCESS_TERMINATE, false, uint32(cmd.Process.Pid))
	if err != nil {
		cleanup()
		return nil, nil, err
	}
	err = windows.AssignProcessToJobObject(job, handle)
	windows.CloseHandle(handle)
	if err != nil {
		cleanup()
		return nil, nil, err
	}
	started := time.Now()
	return func(ctx context.Context, pin string) error {
		deadline := time.NewTimer(max(0, time.Until(started.Add(55*time.Second))))
		defer deadline.Stop()
		retry := time.NewTicker(100 * time.Millisecond)
		defer retry.Stop()
		for {
			select {
			case <-ctx.Done():
				return ctx.Err()
			case <-deadline.C:
				return errors.New("Sunshine startup timed out")
			case reason := <-done:
				return fmt.Errorf("Sunshine exited before pairing: %v", reason)
			case <-retry.C:
				conn, dialErr := net.DialTimeout("tcp4", addr(false, 47989), 200*time.Millisecond)
				if dialErr == nil {
					conn.Close()
					_, err := fmt.Fprintln(input, pin)
					return err
				}
			}
		}
	}, cleanup, nil
}
