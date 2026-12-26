package main

import (
	"context"
	"crypto/tls"
	"errors"
	"net"
	"net/http"
	"net/http/httptest"
	"net/http/httptrace"
	"net/url"
	"sync/atomic"
	"testing"
	"time"

	"github.com/pion/stun/v4"
)

func TestPlatformDNSBackup(t *testing.T) {
	for _, tc := range []string{"system", "lookup_error", "stalled_lookup", "slow_tcp", "backup_failure"} {
		t.Run(tc, func(t *testing.T) {
			ctx, cancel := context.WithTimeout(t.Context(), 3*time.Second)
			defer cancel()
			var primary, backup atomic.Int32
			left, right := net.Pipe()
			defer left.Close()
			defer right.Close()
			dial := func(ctx context.Context, network, target string) (net.Conn, error) {
				if network != "tcp" {
					return nil, errors.New("unexpected network")
				}
				switch target {
				case platformHost + ":443":
					primary.Add(1)
					trace := httptrace.ContextClientTrace(ctx)
					trace.DNSStart(httptrace.DNSStartInfo{Host: platformHost})
					switch tc {
					case "lookup_error":
						err := &net.DNSError{Name: platformHost, Err: "test DNS error"}
						trace.DNSDone(httptrace.DNSDoneInfo{Err: err})
						return nil, &net.OpError{Op: "dial", Net: network, Err: err}
					case "stalled_lookup":
						<-ctx.Done()
						return nil, ctx.Err()
					case "backup_failure":
						time.Sleep(platformDNSWait + 100*time.Millisecond)
					}
					trace.DNSDone(httptrace.DNSDoneInfo{})
					if tc == "slow_tcp" {
						time.Sleep(platformDNSWait + 100*time.Millisecond)
					}
					return left, nil
				case platformBackup:
					backup.Add(1)
					if tc == "backup_failure" {
						return nil, errors.New("backup unreachable")
					}
					return right, nil
				}
				return nil, errors.New("unexpected destination")
			}
			started := time.Now()
			conn, err := dialPlatform(ctx, platformHost+":443", dial)
			if err != nil || primary.Load() != 1 {
				t.Fatalf("primary dial: %v", err)
			}
			wantBackup := tc == "lookup_error" || tc == "stalled_lookup"
			if (conn == right) != wantBackup || (backup.Load() == 1) != (wantBackup || tc == "backup_failure") {
				t.Fatalf("unexpected route, backup attempts %d", backup.Load())
			}
			if tc == "stalled_lookup" && time.Since(started) < platformDNSWait {
				t.Fatal("backup did not wait for the DNS grace period")
			}
		})
	}
}

func TestPlatformTransportScope(t *testing.T) {
	tr := &http.Transport{DialContext: (&net.Dialer{}).DialContext}
	for _, raw := range []string{"http://" + platformHost, "https://local.invalid", "https://" + platformHost + ":8443", "https://other." + platformHost} {
		origin, _ := url.Parse(raw)
		if platformTransport(tr, origin) != tr {
			t.Fatalf("changed transport for %s", raw)
		}
	}
	origin, _ := url.Parse("https://" + platformHost + ":443")
	proxy, _ := url.Parse("http://proxy.invalid:8080")
	tr.Proxy = http.ProxyURL(proxy)
	if platformTransport(tr, origin) != tr {
		t.Fatal("changed proxy routing")
	}
}

func TestPlatformBackupEnforcesTLS(t *testing.T) {
	var calls atomic.Int32
	var correctSNI atomic.Bool
	s := httptest.NewUnstartedServer(http.HandlerFunc(func(http.ResponseWriter, *http.Request) { calls.Add(1) }))
	// The local server has a trusted certificate for example.com, not the
	// public platform. Neither a TLS retry nor any HTTP request is allowed.
	s.TLS = &tls.Config{GetConfigForClient: func(hello *tls.ClientHelloInfo) (*tls.Config, error) {
		correctSNI.Store(hello.ServerName == platformHost)
		return nil, nil
	}}
	s.StartTLS()
	defer s.Close()
	var attempts atomic.Int32
	tr := s.Client().Transport.(*http.Transport).Clone()
	tr.DialContext = func(ctx context.Context, network, addr string) (net.Conn, error) {
		attempts.Add(1)
		switch addr {
		case platformHost + ":443":
			return nil, &net.DNSError{Name: platformHost, Err: "test DNS error"}
		case platformBackup:
			return (&net.Dialer{}).DialContext(ctx, network, s.Listener.Addr().String())
		}
		return nil, errors.New("unexpected dial")
	}
	origin, _ := url.Parse("https://" + platformHost)
	client := &http.Client{Transport: platformTransport(tr, origin), Timeout: 3 * time.Second}
	defer client.CloseIdleConnections()
	res, err := client.Get(origin.String())
	if res != nil {
		res.Body.Close()
	}
	var certErr *tls.CertificateVerificationError
	if !errors.As(err, &certErr) || !correctSNI.Load() || calls.Load() != 0 || attempts.Load() != 2 {
		t.Fatalf("unexpected standby TLS result: %v, dials=%d requests=%d", err, attempts.Load(), calls.Load())
	}
}

func TestInitialLinkPeer(t *testing.T) {
	// httptest's certificate covers example.com. Only the local test dialer
	// knows the loopback address. Keep the real TLS and HTTP host checks.
	s := httptest.NewUnstartedServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.Host != "example.com" || r.TLS == nil || r.TLS.ServerName != "example.com" {
			t.Error("platform authority changed")
		}
		if r.URL.Path != "/link" {
			w.WriteHeader(http.StatusForbidden)
			return
		}
		_, _ = w.Write([]byte(`{"Stun":"stun:example.com:53479"}`))
	}))
	s.EnableHTTP2 = true
	s.StartTLS()
	defer s.Close()
	tr := s.Client().Transport.(*http.Transport).Clone()
	defer tr.CloseIdleConnections()
	tr.Proxy = nil
	tr.DialContext = func(ctx context.Context, network, _ string) (net.Conn, error) {
		return (&net.Dialer{}).DialContext(ctx, network, s.Listener.Addr().String())
	}
	origin, _ := url.Parse("https://example.com")
	a := api{client: &http.Client{Transport: tr}, endpoint: origin.String() + "/"}
	info, ip, err := a.initialLink(t.Context(), origin)
	if err != nil || ip != "127.0.0.1" || info.Stun != "stun:example.com:53479" {
		t.Fatalf("unexpected direct link %q: %v", ip, err)
	}
	a.endpoint += "denied/"
	if _, ip, err = a.initialLink(t.Context(), origin); err == nil || ip != "" {
		t.Fatal("unauthorized request produced an ICE address")
	}
	wrong, _ := url.Parse("https://untrusted.invalid")
	a.endpoint = wrong.String() + "/"
	if _, ip, err = a.initialLink(t.Context(), wrong); err == nil || ip != "" {
		t.Fatal("certificate mismatch produced an ICE address")
	}
}

func TestPlatformICEAddresses(t *testing.T) {
	const ip = "192.0.2.1"
	info := linkInfo{Stun: "stun:EXAMPLE.com:53479", Turn: "turn:example.com:53479?transport=tcp", Username: "u", Password: "p"}
	servers, err := info.iceServers("example.com", ip)
	if err != nil || len(servers) != 2 || servers[0].Host != ip || servers[1].Host != ip ||
		servers[1].Port != 53479 || servers[1].Proto != stun.ProtoTypeTCP || servers[1].Username != info.Username || servers[1].Password != info.Password {
		t.Fatal("same-host ICE address or TURN options were lost")
	}
	for _, tc := range []struct{ raw, address, want string }{
		{"turn:example.com:53479", "", "example.com"},
		{"turn:other.example.com:53479", ip, "other.example.com"},
		{"turns:example.com:53479", ip, "example.com"},
		{"stuns:example.com:53479", ip, "example.com"},
	} {
		servers, err := (linkInfo{Turn: tc.raw}).iceServers("example.com", tc.address)
		if err != nil || len(servers) != 1 || servers[0].Host != tc.want {
			t.Fatalf("changed %s unexpectedly: %v", tc.raw, err)
		}
	}
}
