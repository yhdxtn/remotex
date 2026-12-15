package main

import (
	"context"
	"time"

	"github.com/quic-go/quic-go"
	"remotex.local/server/transport"
)

func (a api) report(ctx context.Context, q *quic.Conn, ep *transport.Endpoint) {
	tick := time.NewTicker(2 * time.Second)
	defer tick.Stop()
	prior := q.ConnectionStats().BytesSent
	then := time.Now()
	for {
		select {
		case <-ctx.Done():
			return
		case <-tick.C:
			path, err := ep.SelectedPath()
			if err != nil {
				continue
			}
			stats := q.ConnectionStats()
			now := time.Now()
			kbps := int64(float64(stats.BytesSent-prior) * 0.008 / now.Sub(then).Seconds())
			prior, then = stats.BytesSent, now
			_ = a.request(ctx, "statistics", map[string]any{"local": path.Local, "remote": path.Remote, "rtt": stats.SmoothedRTT.Microseconds(), "sent": stats.BytesSent, "received": stats.BytesReceived, "kbps": kbps, "lost": stats.PacketsLost, "packets": stats.PacketsSent}, nil)
		}
	}
}
