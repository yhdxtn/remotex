package main

import (
	"context"
	"net"
	"testing"
	"time"

	"github.com/pion/ice/v4"
	"github.com/pion/stun/v4"
	"remotex.local/server/transport"
)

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
