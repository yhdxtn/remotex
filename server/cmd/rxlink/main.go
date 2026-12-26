package main

import (
	"bufio"
	"bytes"
	"context"
	"encoding/binary"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"net/url"
	"os"
	"regexp"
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
}
type api struct {
	client          *http.Client
	endpoint, token string
}

func (a api) request(ctx context.Context, path string, body, result any) error {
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
	return json.NewDecoder(io.LimitReader(res.Body, 512<<10)).Decode(result)
}

func (a api) exchange(ctx context.Context, local offer, viewer bool) (offer, error) {
	data, err := json.Marshal(local)
	if err != nil {
		return offer{}, err
	}
	kind, other := "offer", "answer"
	if !viewer {
		kind, other = other, kind
	}
	if err = a.request(ctx, "signals", map[string]string{"type": kind, "value": string(data)}, nil); err != nil {
		return offer{}, err
	}
	for retry := 80 * time.Millisecond; ; retry = min(2*retry, 350*time.Millisecond) {
		var messages []struct{ Payload struct{ Type, Value string } }
		if err = a.request(ctx, "signals", nil, &messages); err != nil {
			return offer{}, err
		}
		for _, m := range messages {
			if m.Payload.Type == other {
				var remote offer
				err = json.Unmarshal([]byte(m.Payload.Value), &remote)
				return remote, err
			}
		}
		select {
		case <-ctx.Done():
			return offer{}, ctx.Err()
		case <-time.After(retry):
		}
	}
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
	client := &http.Client{Timeout: 6 * time.Second, CheckRedirect: func(*http.Request, []*http.Request) error { return http.ErrUseLastResponse }}
	a := api{client, c.Origin + "/api/connections/" + c.Session + "/", c.Credential}
	var info linkInfo
	if err = a.request(ctx, "link", nil, &info); err != nil {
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
	var servers []*stun.URI
	for _, raw := range []string{info.Stun, info.Turn} {
		if raw == "" {
			continue
		}
		uri, err := stun.ParseURI(raw)
		if err != nil {
			return err
		}
		if raw == info.Turn {
			uri.Username, uri.Password = info.Username, info.Password
		}
		servers = append(servers, uri)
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
	desc, err := ep.Description(handshake)
	if err != nil {
		return err
	}
	progress("peer")
	local := offer{Description: desc, Pin: id.Fingerprint(), Aux: c.Aux, Probe: true, Display: true}
	peer, err := a.exchange(handshake, local, c.Viewer)
	if err != nil {
		return err
	}
	progress("route")
	socket, err := ep.Connect(handshake, peer.Description, c.Viewer)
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
