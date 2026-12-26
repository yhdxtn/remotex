package main

import (
	"bufio"
	"bytes"
	"context"
	"crypto/tls"
	"encoding/binary"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net"
	"net/http"
	"net/http/httptrace"
	"net/url"
	"os"
	"regexp"
	"strings"
	"sync"
	"sync/atomic"
	"time"

	"github.com/pion/ice/v4"
	"github.com/pion/stun/v4"
	"remotex.local/server/transport"
)

type config struct {
	Origin, Session, Credential string
	Viewer, Progress, Aux       bool
	hostDisplay
}
type linkInfo struct {
	Viewer                         bool
	TrustedHost                    bool `json:"trusted_host"`
	Expires                        time.Time
	Stun, Turn, Username, Password string
}
type offer struct {
	Description transport.Description
	Pin         [32]byte
	Aux         bool `json:"aux,omitempty"`
	Probe       bool `json:"probe,omitempty"`
	Display     bool `json:"display,omitempty"`
	Trickle     bool `json:"trickle,omitempty"`
	More        bool `json:"more,omitempty"`
}
type api struct {
	client          *http.Client
	endpoint, token string
}

// Keep the original six-second fail-closed bound, including the retry.
// A transport timeout on a read-only operation is recoverable. Never replay
// a signal, ignore a denial or reuse a cached authorization decision.
func (a api) request(ctx context.Context, path string, body, result any) error {
	if body != nil || (path != "link" && !strings.HasPrefix(path, "signals?after=")) {
		return a.once(ctx, path, body, result)
	}
	budget := a.client.Timeout
	if budget <= 0 || budget > 6*time.Second {
		budget = 6 * time.Second
	}
	ctx, cancel := context.WithTimeout(ctx, budget)
	defer cancel()
	first, stop := context.WithTimeout(ctx, budget/2)
	err := a.once(first, path, nil, result)
	stop()
	var ne net.Error
	if err == nil || ctx.Err() != nil || !(errors.Is(err, io.EOF) || errors.Is(err, io.ErrUnexpectedEOF) ||
		(errors.As(err, &ne) && ne.Timeout())) {
		return err
	}
	a.client.CloseIdleConnections()
	return a.once(ctx, path, nil, result)
}

func (a api) once(ctx context.Context, path string, body, result any) error {
	method := "GET"
	var input io.Reader
	if body != nil {
		method = "POST"
		data, err := json.Marshal(body)
		if err != nil {
			return err
		}
		input = bytes.NewReader(data)
	}
	req, err := http.NewRequestWithContext(ctx, method, a.endpoint+path, input)
	if err != nil {
		return err
	}
	req.Header.Set("Authorization", "Bearer "+a.token)
	req.Header.Set("Content-Type", "application/json")
	res, err := a.client.Do(req)
	if err != nil {
		return err
	}
	defer res.Body.Close()
	if res.StatusCode/100 != 2 {
		return fmt.Errorf("session %s: HTTP %d", path, res.StatusCode)
	}
	if result == nil {
		return nil
	}
	// Decode only complete messages. A truncated response must not leave
	// a partial authorization or candidate list behind for the second read.
	data, err := io.ReadAll(io.LimitReader(res.Body, (512<<10)+1))
	if err != nil {
		return err
	}
	if len(data) > 512<<10 {
		return errors.New("oversized platform response")
	}
	return json.Unmarshal(data, result)
}

// Reuse only the direct peer of this process's authenticated HTTPS request.
// In particular, a secure desktop worker never accepts a dial address from
// the caller, and an HTTP CONNECT proxy is not the platform's ICE endpoint.
func (a api) initialLink(ctx context.Context, origin *url.URL) (linkInfo, string, error) {
	var info linkInfo
	var address atomic.Pointer[net.TCPAddr]
	rt := a.client.Transport
	if rt == nil {
		rt = http.DefaultTransport
	}
	if directPlatform(rt, origin) {
		ctx = httptrace.WithClientTrace(ctx, &httptrace.ClientTrace{GotConn: func(c httptrace.GotConnInfo) {
			address.Store(nil)
			conn, ok := c.Conn.(*tls.Conn)
			if !ok {
				return
			}
			state := conn.ConnectionState()
			if state.HandshakeComplete && len(state.VerifiedChains) != 0 && strings.EqualFold(state.ServerName, origin.Hostname()) {
				peer, _ := conn.RemoteAddr().(*net.TCPAddr)
				address.Store(peer)
			}
		}})
	}
	if err := a.request(ctx, "link", nil, &info); err != nil {
		return linkInfo{}, "", err
	}
	if peer := address.Load(); peer != nil && peer.IP.To4() != nil {
		return info, peer.IP.To4().String(), nil
	}
	return info, "", nil
}

func (info linkInfo) iceServers(host, ipv4 string) ([]*stun.URI, error) {
	var servers []*stun.URI
	for _, raw := range []string{info.Stun, info.Turn} {
		if raw == "" {
			continue
		}
		uri, err := stun.ParseURI(raw)
		if err != nil {
			return nil, err
		}
		// Pion also uses Host for SNI and certificate checks on secure URIs.
		if ipv4 != "" && strings.EqualFold(uri.Host, host) && (uri.Scheme == stun.SchemeTypeSTUN || uri.Scheme == stun.SchemeTypeTURN) {
			uri.Host = ipv4
		}
		if raw == info.Turn {
			uri.Username, uri.Password = info.Username, info.Password
		}
		servers = append(servers, uri)
	}
	return servers, nil
}

const trickleHello = "trickle-v1"

type candidateBatch struct {
	Candidates []string `json:"candidates,omitempty"`
	More       bool     `json:"more,omitempty"`
}

func (a api) signal(ctx context.Context, kind, value string) error {
	return a.request(ctx, "signals", map[string]string{"type": kind, "value": value}, nil)
}

func (a api) publish(ctx context.Context, kind string, ep *transport.Endpoint, local offer, early <-chan struct{}, sent chan<- struct{}) error {
	// Older peers ignore candidate messages. Do not send a partial offer until
	// support is confirmed, and send ICE credentials and the TLS pin only once.
	select {
	case <-ep.Gathered():
	default:
		if err := a.signal(ctx, "candidate", trickleHello); err != nil {
			return err
		}
		select {
		case <-early:
		case <-ep.Gathered():
		case <-ctx.Done():
			return ctx.Err()
		}
	}
	known := make(map[string]bool)
	for initial := true; ; initial = false {
		desc, complete, err := ep.NextDescription(ctx)
		if err != nil {
			return err
		}
		var batch candidateBatch
		for _, candidate := range desc.Candidates {
			if !known[candidate] {
				known[candidate] = true
				batch.Candidates = append(batch.Candidates, candidate)
			}
		}
		if len(batch.Candidates) == 0 && !complete {
			continue
		}
		batch.More = !complete
		var payload any = batch
		if initial {
			local.Description, local.Trickle, local.More = desc, true, !complete
			payload = local
		}
		data, err := json.Marshal(payload)
		if err != nil {
			return err
		}
		if err = a.signal(ctx, kind, string(data)); err != nil {
			return err
		}
		if initial {
			close(sent)
			kind = "candidate"
		}
		if complete {
			return nil
		}
	}
}

func (a api) receive(ctx context.Context, other string, ep *transport.Endpoint, early chan<- struct{}, peer chan<- offer) error {
	var after int64
	for retry := 50 * time.Millisecond; ; retry = min(2*retry, 350*time.Millisecond) {
		var messages []struct {
			ID      int64
			Payload struct{ Type, Value string }
		}
		if err := a.request(ctx, fmt.Sprintf("signals?after=%d", after), nil, &messages); err != nil {
			return err
		}
		for _, m := range messages {
			if m.ID <= after {
				return errors.New("invalid signaling cursor")
			}
			after = m.ID
			retry = 50 * time.Millisecond
			switch {
			case m.Payload.Type == other && peer != nil:
				var remote offer
				if err := json.Unmarshal([]byte(m.Payload.Value), &remote); err != nil {
					return err
				}
				if remote.Trickle && early != nil {
					close(early)
				}
				peer <- remote
				peer = nil
				if !remote.Trickle || !remote.More {
					return nil
				}
			case m.Payload.Type == "candidate" && peer != nil && m.Payload.Value == trickleHello:
				if early != nil {
					close(early)
					early = nil
				}
			case m.Payload.Type == "candidate" && peer == nil:
				var batch candidateBatch
				if err := json.Unmarshal([]byte(m.Payload.Value), &batch); err != nil {
					return err
				}
				if err := ep.AddRemoteCandidates(batch.Candidates); err != nil {
					return err
				}
				if !batch.More {
					return nil
				}
			}
		}
		select {
		case <-ctx.Done():
			return ctx.Err()
		case <-time.After(retry):
		}
	}
}

func (a api) exchange(ctx context.Context, ep *transport.Endpoint, local offer, viewer bool, progress func(string)) (offer, net.Conn, error) {
	kind, other := "offer", "answer"
	if !viewer {
		kind, other = other, kind
	}
	ctx, cancel := context.WithCancelCause(ctx)
	var workers sync.WaitGroup
	defer func() {
		cancel(nil)
		workers.Wait()
	}()
	early, sent := make(chan struct{}), make(chan struct{})
	peer := make(chan offer, 1)
	workers.Go(func() {
		if err := a.publish(ctx, kind, ep, local, early, sent); err != nil {
			cancel(err)
		}
	})
	workers.Go(func() {
		if err := a.receive(ctx, other, ep, early, peer); err != nil {
			cancel(err)
		}
	})
	select {
	case <-ctx.Done():
		return offer{}, nil, context.Cause(ctx)
	case <-sent:
	}
	var remote offer
	select {
	case <-ctx.Done():
		return offer{}, nil, context.Cause(ctx)
	case remote = <-peer:
	}
	progress("route")
	socket, err := ep.Connect(ctx, remote.Description, viewer)
	if cause := context.Cause(ctx); cause != nil {
		return offer{}, nil, cause
	}
	return remote, socket, err
}

var extraOptions []ice.AgentOption
var onNominated func(string, string)
var sessionID = regexp.MustCompile("^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$")

func run(ctx context.Context, c config, input io.Reader, sink io.Writer, secureHost bool) error {
	output := &sessionOutput{encoder: json.NewEncoder(sink)}
	started := time.Now()
	progress := func(stage string) {
		if c.Viewer && c.Progress {
			_ = output.Encode(map[string]any{"stage": stage, "elapsed_ms": time.Since(started).Milliseconds()})
		}
	}
	origin, err := url.Parse(c.Origin)
	if err != nil || origin.Scheme != "https" || origin.Host == "" || origin.User != nil || origin.RawQuery != "" || origin.Path != "" || origin.Fragment != "" || !sessionID.MatchString(c.Session) {
		return errors.New("invalid platform or session")
	}
	client := &http.Client{Transport: platformTransport(http.DefaultTransport, origin), Timeout: 6 * time.Second, CheckRedirect: func(*http.Request, []*http.Request) error { return http.ErrUseLastResponse }}
	a := api{client, c.Origin + "/api/connections/" + c.Session + "/", c.Credential}
	info, platformIPv4, err := a.initialLink(ctx, origin)
	if err != nil {
		return err
	}
	if info.Viewer != c.Viewer || (secureHost && (info.Viewer || !info.TrustedHost)) {
		return errors.New("wrong session direction")
	}
	ctx, cancel := context.WithDeadline(ctx, info.Expires)
	defer cancel()
	if info.TrustedHost && !secureHost {
		if handled, err := relaySecureHost(ctx, c, input, sink); handled || err != nil {
			return err
		}
	}
	messages := localMessages(ctx, input, cancel)
	go func() {
		tick := time.NewTicker(2 * time.Second)
		defer tick.Stop()
		for {
			select {
			case <-ctx.Done():
				return
			case <-tick.C:
				var current linkInfo
				if a.request(ctx, "link", nil, &current) != nil || (secureHost && !current.TrustedHost) {
					cancel()
					return
				}
			}
		}
	}()
	handshake, stop := context.WithTimeout(ctx, 50*time.Second)
	defer stop()
	servers, err := info.iceServers(origin.Hostname(), platformIPv4)
	if err != nil {
		return err
	}
	progress("gather")
	ep, err := transport.StartGather(servers, append(transport.DesktopOptions(), extraOptions...)...)
	if err != nil {
		return err
	}
	defer ep.Close()
	var hostReady func(context.Context, string) error
	if !c.Viewer {
		var cleanup func()
		hostReady, cleanup, err = prepareHost(ctx, secureHost)
		if err != nil {
			return err
		}
		defer cleanup()
	}
	id, err := transport.NewIdentity()
	if err != nil {
		return err
	}
	progress("peer")
	local := offer{Pin: id.Fingerprint(), Aux: c.Aux, Probe: true, Display: true}
	peer, socket, err := a.exchange(handshake, ep, local, c.Viewer, progress)
	if err != nil {
		return err
	}
	progress("secure")
	channel, err := transport.OpenSecure(handshake, socket, id, peer.Pin, c.Viewer)
	if err != nil {
		return err
	}
	defer channel.Close()
	path, err := ep.SelectedPath()
	if err != nil {
		return err
	}
	if onNominated != nil {
		onNominated(path.Local, path.Remote)
	}
	state := channel.Conn.ConnectionState().TLS
	secret, err := state.ExportKeyingMaterial("EXPORTER-RemoteX-GameStream", []byte(c.Session), 8)
	if err != nil {
		return err
	}
	pin := fmt.Sprintf("%04d", binary.BigEndian.Uint64(secret)%10000)
	ctx, closeLink := context.WithCancel(ctx)
	defer closeLink()
	context.AfterFunc(channel.Conn.Context(), closeLink)
	probe := startDownlinkProbe(ctx, channel.Conn, c.Viewer, local.Probe && peer.Probe)
	if hostReady != nil {
		if err := hostReady(ctx, pin); err != nil {
			return err
		}
	}
	progress("host")
	var tools *auxiliary
	if c.Aux && peer.Aux {
		tools = &auxiliary{input: messages, output: output}
	}
	var display *hostDisplay
	if local.Display && peer.Display {
		display = &c.hostDisplay
	}
	return bridge(ctx, channel.Conn, c.Viewer, display, func() error {
		message := map[string]any{"pin": pin, "path": path, "viewer": c.Viewer}
		if c.Viewer {
			kbps := 0
			if probe != nil {
				select {
				case kbps = <-probe:
				case <-ctx.Done():
					return ctx.Err()
				}
			}
			message["downlink_kbps"] = kbps
			if probe != nil && kbps == 0 {
				message["probe_incomplete"] = true
			}
			if display != nil {
				display.addTo(message)
			}
		} else {
			go a.report(ctx, channel.Conn, ep)
		}
		return output.Encode(message)
	}, progress, secureHost, tools)
}

func main() {
	if err := runMain(); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}

func runMain() error {
	if len(os.Args) > 1 {
		return serviceMode(os.Args[1:])
	}
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	input := bufio.NewReader(os.Stdin)
	var c config
	line, err := input.ReadSlice('\n')
	if err != nil || json.Unmarshal(line, &c) != nil {
		return errors.New("invalid startup data")
	}
	if err = run(ctx, c, input, os.Stdout, false); ctx.Err() == nil {
		return err
	}
	return nil
}
