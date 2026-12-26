package main

import (
	"context"
	"crypto/rand"
	"encoding/json"
	"net"
	"net/http"
	"net/http/httptest"
	"strconv"
	"strings"
	"sync"
	"testing"
	"time"

	"github.com/pion/ice/v4"
	"github.com/pion/stun/v4"
	"github.com/pion/turn/v5"
	"remotex.local/server/transport"
)

// Reproduce the approved-session signal queue, including cursor and sender
// filtering. All ICE, TURN and HTTPS traffic remains on loopback.
func signalPair(t *testing.T) [2]api {
	t.Helper()
	type signal struct {
		ID      int
		Payload struct{ Type, Value string }
		sender  string
	}
	var mu sync.Mutex
	var queue []signal
	tokens := [2]string{rand.Text(), rand.Text()}
	server := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		token := strings.TrimPrefix(r.Header.Get("Authorization"), "Bearer ")
		if r.URL.Path != "/signals" || token != tokens[0] && token != tokens[1] {
			w.WriteHeader(http.StatusForbidden)
			return
		}
		mu.Lock()
		defer mu.Unlock()
		if r.Method == http.MethodPost {
			m := signal{ID: len(queue) + 1, sender: token}
			if json.NewDecoder(r.Body).Decode(&m.Payload) != nil || len(m.Payload.Value) > 4096 {
				w.WriteHeader(http.StatusBadRequest)
				return
			}
			if m.Payload.Type == "candidate" && m.Payload.Value != trickleHello {
				var batch candidateBatch
				dec := json.NewDecoder(strings.NewReader(m.Payload.Value))
				dec.DisallowUnknownFields()
				if dec.Decode(&batch) != nil {
					t.Error("unexpected fields in candidate signal")
				}
			}
			queue = append(queue, m)
			w.WriteHeader(http.StatusNoContent)
			return
		}
		after, _ := strconv.Atoi(r.URL.Query().Get("after"))
		var out []signal
		for _, m := range queue {
			if m.sender != token && m.ID > after {
				out = append(out, m)
			}
		}
		_ = json.NewEncoder(w).Encode(out)
	}))
	t.Cleanup(server.Close)
	return [2]api{{server.Client(), server.URL + "/", tokens[0]}, {server.Client(), server.URL + "/", tokens[1]}}
}

func TestTricklePaths(t *testing.T) {
	for _, tc := range []struct {
		name  string
		relay bool
	}{{"LAN_before_stalled_TURN", false}, {"late_TURN_after_direct_failure", true}} {
		t.Run(tc.name, func(t *testing.T) {
			ctx, cancel := context.WithTimeout(t.Context(), 6*time.Second)
			defer cancel()
			control, err := net.ListenPacket("udp4", "127.0.0.1:0")
			if err != nil {
				t.Fatal(err)
			}
			defer control.Close()
			uri, err := stun.ParseURI("turn:" + control.LocalAddr().String() + "?transport=udp")
			if err != nil {
				t.Fatal(err)
			}
			secret := rand.Text()
			uri.Username, uri.Password, err = turn.GenerateLongTermCredentials(secret, time.Minute)
			if err != nil {
				t.Fatal(err)
			}
			options := append(transport.DesktopOptions(), ice.WithIncludeLoopback(), ice.WithIPFilter(net.IP.IsLoopback), ice.WithCandidateTypes([]ice.CandidateType{ice.CandidateTypeHost, ice.CandidateTypeRelay}))
			relayIP := net.IPv4(127, 0, 0, 2)
			if tc.relay {
				// Keep real host gathering enabled, but only allow packets
				// from the loopback TURN relay's distinct address.
				options = append(options, ice.WithRemoteIPFilter(relayIP.Equal))
			}
			apis := signalPair(t)
			var endpoints [2]*transport.Endpoint
			var local [2]offer
			for i := range endpoints {
				id, err := transport.NewIdentity()
				if err != nil {
					t.Fatal(err)
				}
				local[i] = offer{Pin: id.Fingerprint(), Aux: true, Probe: true, Display: true}
			}
			type result struct {
				conn   net.Conn
				err    error
				remote offer
			}
			var results [2]result
			checking := make(chan struct{}, 2)
			var wg sync.WaitGroup
			start := time.Now()
			for i := range endpoints {
				ep, err := transport.StartGather([]*stun.URI{uri}, options...)
				if err != nil {
					t.Fatal(err)
				}
				defer ep.Close()
				endpoints[i] = ep
				wg.Go(func() {
					res := &results[i]
					res.remote, res.conn, res.err = apis[i].exchange(ctx, ep, local[i], i == 0, func(stage string) {
						if stage == "route" {
							checking <- struct{}{}
						}
					})
				})
			}
			if tc.relay {
				for range endpoints {
					select {
					case <-checking:
					case <-ctx.Done():
						t.Fatal("ICE did not start before TURN was available")
					}
				}
				server, err := turn.NewServer(turn.ServerConfig{
					Realm: "remotex.test", AuthHandler: turn.NewLongTermAuthHandler(secret, nil),
					PacketConnConfigs: []turn.PacketConnConfig{{
						PacketConn: control, RelayAddressGenerator: &turn.RelayAddressGeneratorStatic{RelayAddress: relayIP, Address: relayIP.String()},
					}},
				})
				if err != nil {
					t.Fatal(err)
				}
				defer server.Close()
			}
			wg.Wait()
			for i, res := range results {
				if res.err != nil {
					t.Fatal(res.err)
				}
				if res.remote.Pin != local[1-i].Pin || !res.remote.More || !res.remote.Aux || !res.remote.Probe || !res.remote.Display {
					t.Fatal("missing partial offer or modified peer capabilities")
				}
				path, err := endpoints[i].SelectedPath()
				if err != nil || path.Relayed != tc.relay {
					t.Fatalf("unexpected path %+v %v", path, err)
				}
				if !tc.relay {
					select {
					case <-endpoints[i].Gathered():
						t.Fatal("direct path waited for TURN")
					default:
					}
				}
				t.Logf("nominated %s/%s in %v", path.Local, path.Remote, time.Since(start))
			}
			for i, res := range results {
				if _, err := res.conn.Write([]byte("actual packet")); err != nil {
					t.Fatal(err)
				}
				other := results[1-i].conn
				if err := other.SetReadDeadline(time.Now().Add(time.Second)); err != nil {
					t.Fatal(err)
				}
				buf := make([]byte, 64)
				if n, err := other.Read(buf); err != nil || string(buf[:n]) != "actual packet" {
					t.Fatalf("packet lost: %v", err)
				}
			}
		})
	}
}

func TestTrickleLegacyPeer(t *testing.T) {
	ctx, cancel := context.WithTimeout(t.Context(), 5*time.Second)
	defer cancel()
	apis := signalPair(t)
	options := append(transport.DesktopOptions(), ice.WithIncludeLoopback(), ice.WithIPFilter(net.IP.IsLoopback), ice.WithSTUNGatherTimeout(300*time.Millisecond))
	legacy, desc, err := transport.Gather(ctx, nil, options...)
	if err != nil {
		t.Fatal(err)
	}
	defer legacy.Close()
	oldID, err := transport.NewIdentity()
	if err != nil {
		t.Fatal(err)
	}
	payload, err := json.Marshal(offer{Description: desc, Pin: oldID.Fingerprint()})
	if err != nil {
		t.Fatal(err)
	}
	if err = apis[1].signal(ctx, "answer", string(payload)); err != nil {
		t.Fatal(err)
	}
	silent, err := net.ListenPacket("udp4", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	defer silent.Close()
	uri, err := stun.ParseURI("stun:" + silent.LocalAddr().String())
	if err != nil {
		t.Fatal(err)
	}
	localID, err := transport.NewIdentity()
	if err != nil {
		t.Fatal(err)
	}
	ep, err := transport.StartGather([]*stun.URI{uri}, options...)
	if err != nil {
		t.Fatal(err)
	}
	defer ep.Close()
	done := make(chan error, 1)
	go func() {
		_, _, err := apis[0].exchange(ctx, ep, offer{Pin: localID.Fingerprint()}, true, func(string) {})
		done <- err
	}()
	for {
		// Pre-trickle clients ignore every message except offer/answer.
		var messages []struct{ Payload struct{ Type, Value string } }
		if err = apis[1].request(ctx, "signals", nil, &messages); err != nil {
			t.Fatal(err)
		}
		for _, m := range messages {
			if m.Payload.Type != "offer" {
				continue
			}
			var remote offer
			if err = json.Unmarshal([]byte(m.Payload.Value), &remote); err != nil {
				t.Fatal(err)
			}
			if remote.More || remote.Pin != localID.Fingerprint() {
				t.Fatal("invalid legacy offer")
			}
			select {
			case <-ep.Gathered():
			default:
				t.Fatal("sent partial offer to an old receiver")
			}
			if _, err = legacy.Connect(ctx, remote.Description, false); err != nil {
				t.Fatal(err)
			}
			if err = <-done; err != nil {
				t.Fatal(err)
			}
			return
		}
		time.Sleep(25 * time.Millisecond)
	}
}

func TestGatherWithSilentSTUN(t *testing.T) {
	silent, err := net.ListenPacket("udp4", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	defer silent.Close()
	server, err := stun.ParseURI("stun:" + silent.LocalAddr().String())
	if err != nil {
		t.Fatal(err)
	}
	options := append(transport.DesktopOptions(), ice.WithIncludeLoopback(), ice.WithIPFilter(net.IP.IsLoopback))
	started := time.Now()
	ep, err := transport.StartGather([]*stun.URI{server}, options...)
	if err != nil {
		t.Fatal(err)
	}
	defer ep.Close()
	cancelled, cancel := context.WithCancel(t.Context())
	cancel()
	if _, err := ep.Description(cancelled); err != context.Canceled {
		t.Fatalf("cancelled gather: %v", err)
	}
	ctx, stop := context.WithTimeout(t.Context(), 2500*time.Millisecond)
	defer stop()
	desc, err := ep.Description(ctx)
	if err != nil || len(desc.Candidates) == 0 {
		t.Fatalf("host candidate lost when STUN timed out: %v", err)
	}
	t.Logf("gathered %d candidate(s) with silent STUN in %v", len(desc.Candidates), time.Since(started))
}
