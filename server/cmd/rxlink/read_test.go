package main

import (
	"context"
	"fmt"
	"io"
	"net/http"
	"net/http/httptest"
	"sync/atomic"
	"testing"
	"time"
)

func TestPlatformReadDeadline(t *testing.T) {
	for _, test := range []struct {
		name     string
		method   string
		status   int
		attempts int32
		ok       bool
	}{
		{"recover", "GET", 200, 2, true},
		{"denied", "GET", 403, 1, false},
		{"revoked-after-stall", "GET", 403, 2, false},
		{"cancelled", "GET", 200, 1, false},
		{"signals-not-replayed", "POST", 200, 1, false},
		{"deadline", "GET", 200, 2, false},
	} {
		t.Run(test.name, func(t *testing.T) {
			var calls atomic.Int32
			ctx, cancel := context.WithCancel(t.Context())
			defer cancel()
			server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
				if r.Method != test.method || r.Header.Get("Authorization") != "Bearer test" {
					t.Error("incorrect method or authorization")
				}
				n := calls.Add(1)
				if test.name == "cancelled" {
					cancel()
				}
				if r.Method == "POST" {
					_, _ = io.Copy(io.Discard, r.Body)
				}
				if (n == 1 && test.name != "denied") || test.name == "deadline" {
					<-r.Context().Done()
					return
				}
				w.WriteHeader(test.status)
				_, _ = fmt.Fprint(w, "{\"Viewer\":true}")
			}))
			defer server.Close()
			client := server.Client()
			client.Timeout = 500 * time.Millisecond
			a := api{client, server.URL + "/", "test"}
			var info linkInfo
			var err error
			started := time.Now()
			if test.method == "POST" {
				err = a.signal(ctx, "candidate", "hello")
			} else {
				err = a.request(ctx, "link", nil, &info)
			}
			if (err == nil) != test.ok || info.Viewer != test.ok || calls.Load() != test.attempts || time.Since(started) > client.Timeout+200*time.Millisecond {
				t.Fatalf("err=%v, viewer=%v, calls=%d, elapsed=%v", err, info.Viewer, calls.Load(), time.Since(started))
			}
		})
	}
}
