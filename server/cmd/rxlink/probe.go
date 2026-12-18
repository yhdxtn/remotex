package main

import (
	"context"
	"io"
	"time"

	"github.com/quic-go/quic-go"
)

const (
	probeWindow = 900 * time.Millisecond
	probeBytes  = 1536 << 10
	probeWarmup = 32 << 10
)

// Run once after peer authentication, in parallel with Sunshine startup and
// the ready handshake. Only the host opens a bidirectional stream in this
// direction. A late or reset probe cannot consume the unidirectional ready
// stream or any of the viewer-initiated GameStream and auxiliary streams.
func startDownlinkProbe(ctx context.Context, q *quic.Conn, viewer, negotiated bool) <-chan int {
	if !negotiated {
		return nil
	}
	ctx, cancel := context.WithTimeout(ctx, probeWindow)
	if !viewer {
		go func() {
			defer cancel()
			sendProbe(ctx, q)
		}()
		return nil
	}
	result := make(chan int, 1)
	go func() {
		defer cancel()
		result <- receiveProbe(ctx, q)
	}()
	return result
}

func sendProbe(ctx context.Context, q *quic.Conn) {
	stream, err := q.OpenStreamSync(ctx)
	if err != nil {
		return
	}
	defer stream.CancelRead(0)
	stop := context.AfterFunc(ctx, func() { _ = stream.SetWriteDeadline(time.Now()) })
	defer stop()
	var block [32 << 10]byte
	for sent := 0; sent < probeBytes; sent += len(block) {
		if _, err := stream.Write(block[:]); err != nil {
			stream.CancelWrite(0)
			return
		}
	}
	_ = stream.Close()
}

func receiveProbe(ctx context.Context, q *quic.Conn) int {
	stream, err := q.AcceptStream(ctx)
	if err != nil {
		return 0
	}
	_ = stream.Close() // The reverse direction carries no data.
	defer stream.CancelRead(0)
	stop := context.AfterFunc(ctx, func() { stream.CancelRead(0) })
	defer stop()
	// Exclude handshake skew and the initial burst. On a constrained link the
	// deadline normally fires before EOF. Count only delivered application
	// bytes, including any stalls in the elapsed time. No peer clocks needed.
	if _, err := io.CopyN(io.Discard, stream, probeWarmup); err != nil {
		return 0
	}
	started := time.Now()
	n, err := io.CopyN(io.Discard, stream, probeBytes-probeWarmup)
	elapsed := time.Since(started)
	if n < 4096 || (err != nil && elapsed < 100*time.Millisecond) {
		return 0
	}
	return int(n * 8000 / max(1, elapsed.Microseconds()))
}
