package main

import (
	"context"
	"encoding/json"
	"fmt"
	"io"
	"net"
	"sync"
	"testing"
	"time"

	"github.com/quic-go/quic-go"
	"remotex.local/server/transport"
)

// Pace actual encrypted UDP packets in just the host-to-viewer direction.
// The estimator sees neither the configured rate nor any artificial counters.
type pacedHost struct {
	*net.UDPConn
	viewer *net.UDPAddr
	kbps   int
	mu     sync.Mutex
	next   time.Time
}

func (p *pacedHost) RemoteAddr() net.Addr { return p.viewer }

func (p *pacedHost) Write(b []byte) (int, error) {
	if p.kbps > 0 {
		p.mu.Lock()
		defer p.mu.Unlock()
		now := time.Now()
		if p.next.Before(now.Add(-10 * time.Millisecond)) {
			p.next = now
		}
		p.next = p.next.Add(time.Duration(8*len(b)) * time.Millisecond / time.Duration(p.kbps))
		time.Sleep(time.Until(p.next))
	}
	return p.WriteToUDP(b, p.viewer)
}

func probePair(t *testing.T, kbps int) (viewer, host *quic.Conn) {
	t.Helper()
	hostUDP, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)})
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { hostUDP.Close() })
	viewerUDP, err := net.DialUDP("udp4", nil, hostUDP.LocalAddr().(*net.UDPAddr))
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { viewerUDP.Close() })
	hostSocket := &pacedHost{UDPConn: hostUDP, viewer: viewerUDP.LocalAddr().(*net.UDPAddr), kbps: kbps}
	viewerID, err := transport.NewIdentity()
	if err != nil {
		t.Fatal(err)
	}
	hostID, err := transport.NewIdentity()
	if err != nil {
		t.Fatal(err)
	}
	ctx, cancel := context.WithTimeout(t.Context(), 5*time.Second)
	defer cancel()
	var server *transport.SecureChannel
	var serverErr error
	done := make(chan struct{})
	go func() {
		defer close(done)
		server, serverErr = transport.OpenSecure(ctx, hostSocket, hostID, viewerID.Fingerprint(), false)
	}()
	client, err := transport.OpenSecure(ctx, viewerUDP, viewerID, hostID.Fingerprint(), true)
	<-done
	if serverErr != nil || err != nil {
		t.Fatalf("QUIC handshake failed: host %v, viewer %v", serverErr, err)
	}
	t.Cleanup(func() { client.Close(); server.Close() })
	return client.Conn, server.Conn
}

func checkProbeReady(t *testing.T, viewer, host *quic.Conn) {
	t.Helper()
	ctx, cancel := context.WithTimeout(t.Context(), 2*time.Second)
	defer cancel()
	out, err := host.OpenUniStreamSync(ctx)
	if err != nil {
		t.Fatal(err)
	}
	defer out.Close()
	if _, err := out.Write([]byte{hostReadyAck, desktopUnlocked}); err != nil {
		t.Fatal(err)
	}
	in, err := viewer.AcceptUniStream(ctx)
	if err != nil {
		t.Fatal(err)
	}
	_ = in.SetReadDeadline(time.Now().Add(time.Second))
	var ready [2]byte
	if _, err := io.ReadFull(in, ready[:]); err != nil || ready != [2]byte{hostReadyAck, desktopUnlocked} {
		t.Fatalf("ready stream disrupted: %v %v", ready, err)
	}
}

func TestDownlinkProbe(t *testing.T) {
	for _, limit := range []int{2000, 3000, 5000, 0} {
		t.Run(fmt.Sprintf("limit_%d_kbps", limit), func(t *testing.T) {
			viewer, host := probePair(t, limit)
			started := time.Now()
			result := startDownlinkProbe(t.Context(), viewer, true, true)
			startDownlinkProbe(t.Context(), host, false, true)
			checkProbeReady(t, viewer, host)
			select {
			case kbps := <-result:
				t.Logf("measured %d kbps in %v", kbps, time.Since(started))
				if kbps <= 0 || limit > 0 && (kbps < limit*7/10 || kbps > limit*11/10) {
					t.Fatalf("unexpected %d kbps on %d kbps link", kbps, limit)
				}
			case <-time.After(probeWindow + time.Second):
				t.Fatal("probe did not finish")
			}
			checkProbeReady(t, viewer, host)
		})
	}
}

func TestProbeOldPeer(t *testing.T) {
	var peer offer
	if err := json.Unmarshal([]byte(`{"aux":true}`), &peer); err != nil || peer.Probe {
		t.Fatal("old peer advertised a probe")
	}
	viewer, host := probePair(t, 0)
	if startDownlinkProbe(t.Context(), viewer, true, peer.Probe) != nil {
		t.Fatal("waiting for a probe from an old host")
	}
	startDownlinkProbe(t.Context(), host, false, peer.Probe)
	checkProbeReady(t, viewer, host)
	ctx, cancel := context.WithTimeout(t.Context(), 100*time.Millisecond)
	defer cancel()
	if _, err := viewer.AcceptStream(ctx); err == nil {
		t.Fatal("sent a probe to an old viewer")
	}
}

func TestProbeTimeout(t *testing.T) {
	viewer, host := probePair(t, 0)
	for _, stalled := range []bool{false, true} {
		if stalled {
			stream, err := host.OpenStreamSync(t.Context())
			if err != nil {
				t.Fatal(err)
			}
			defer stream.Close()
			if _, err = stream.Write([]byte{0}); err != nil {
				t.Fatal(err)
			}
		}
		ctx, cancel := context.WithTimeout(t.Context(), 100*time.Millisecond)
		result := startDownlinkProbe(ctx, viewer, true, true)
		select {
		case kbps := <-result:
			if kbps != 0 {
				t.Fatalf("reported %d kbps with no valid sample", kbps)
			}
		case <-time.After(time.Second):
			t.Fatal("stalled probe did not stop")
		}
		cancel()
		checkProbeReady(t, viewer, host)
	}
}
