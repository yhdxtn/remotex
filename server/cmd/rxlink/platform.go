package main

import (
	"context"
	"errors"
	"net"
	"net/http"
	"net/http/httptrace"
	"net/url"
	"strings"
	"sync/atomic"
	"time"
)

const (
	platformHost    = "remotex.astrogate.online"
	platformBackup  = "1.14.93.149:443"
	platformDNSWait = 300 * time.Millisecond
)

func directPlatform(rt http.RoundTripper, origin *url.URL) bool {
	tr, ok := rt.(*http.Transport)
	if !ok {
		return false
	}
	if tr.Proxy == nil {
		return true
	}
	proxy, err := tr.Proxy(&http.Request{URL: origin})
	return err == nil && proxy == nil
}

// Only the default public HTTPS origin has a known backup. Keep the original
// request authority, TLS configuration, certificate checks and proxy policy.
func platformTransport(rt http.RoundTripper, origin *url.URL) http.RoundTripper {
	if origin.Scheme != "https" || !strings.EqualFold(origin.Hostname(), platformHost) ||
		(origin.Port() != "" && origin.Port() != "443") || !directPlatform(rt, origin) {
		return rt
	}
	tr := rt.(*http.Transport).Clone()
	dial := tr.DialContext
	if dial == nil {
		return rt
	}
	tr.DialContext = func(ctx context.Context, network, addr string) (net.Conn, error) {
		if network != "tcp" || !strings.EqualFold(addr, platformHost+":443") {
			return dial(ctx, network, addr)
		}
		return dialPlatform(ctx, addr, dial)
	}
	return tr
}

// Race TCP sockets only, before net/http starts TLS or writes an API request.
// If the system resolved the name normally, a slow TCP connection or rejected
// certificate must not trigger an alternate route.
func dialPlatform(ctx context.Context, addr string, dial func(context.Context, string, string) (net.Conn, error)) (net.Conn, error) {
	ctx, cancel := context.WithCancel(ctx)
	defer cancel()
	type result struct {
		conn net.Conn
		err  error
	}
	results := make(chan result)
	start := func(dialCtx context.Context, target string) {
		go func() {
			conn, err := dial(dialCtx, "tcp", target)
			select {
			case results <- result{conn, err}:
			case <-ctx.Done():
				if conn != nil {
					_ = conn.Close()
				}
			}
		}()
	}
	var resolving atomic.Bool
	start(httptrace.WithClientTrace(ctx, &httptrace.ClientTrace{
		DNSStart: func(info httptrace.DNSStartInfo) { resolving.Store(strings.EqualFold(info.Host, platformHost)) },
		DNSDone:  func(httptrace.DNSDoneInfo) { resolving.Store(false) },
	}), addr)
	timer := time.NewTimer(platformDNSWait)
	defer timer.Stop()
	pending := 1
	backup := false
	for {
		select {
		case <-ctx.Done():
			return nil, ctx.Err()
		case <-timer.C:
			if !resolving.Load() || backup {
				continue
			}
		case r := <-results:
			if r.err == nil {
				return r.conn, nil
			}
			pending--
			var dns *net.DNSError
			if backup || !errors.As(r.err, &dns) {
				if pending == 0 {
					return nil, r.err
				}
				continue
			}
		}
		backup = true
		pending++
		start(ctx, platformBackup)
	}
}
