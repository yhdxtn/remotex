package main

import (
	"context"
	"net/http"
	"net/http/httptest"
	"testing"
	"testing/synctest"
	"time"
)

func TestDeviceChanges(t *testing.T) {
	const path = "/api/devices/self/changes"
	service := &app{}
	unauthorized := httptest.NewRecorder()
	service.routes().ServeHTTP(unauthorized, httptest.NewRequest(http.MethodGet, path, nil))
	if unauthorized.Code != http.StatusUnauthorized {
		t.Fatalf("missing device credential returned %d", unauthorized.Code)
	}

	synctest.Test(t, func(t *testing.T) {
		wait := func(ctx context.Context, device string) *httptest.ResponseRecorder {
			rec := httptest.NewRecorder()
			req := httptest.NewRequestWithContext(ctx, http.MethodGet, path, nil)
			go service.changes(rec, req, devicePrincipal{ID: device})
			synctest.Wait()
			return rec
		}
		ctx := context.Background()
		start := time.Now()
		source := wait(ctx, "source")
		target := wait(ctx, "target")
		other := wait(ctx, "other")
		if duplicate := wait(ctx, "target"); duplicate.Code != http.StatusTooManyRequests {
			t.Fatal("second concurrent wait was accepted")
		}
		service.notifyDevices("source", "target")
		synctest.Wait()
		for _, rec := range []*httptest.ResponseRecorder{source, target} {
			if rec.Code != http.StatusOK || rec.Body.String() != "{\"changed\":true}\n" {
				t.Fatalf("unexpected notification %d %q", rec.Code, rec.Body.String())
			}
		}
		if time.Since(start) != 0 || other.Body.Len() != 0 {
			t.Fatal("notification arrived late or reached an unrelated device")
		}
		cancelled, cancel := context.WithCancel(ctx)
		wait(cancelled, "source")
		cancel()
		synctest.Wait()
		replacement := wait(ctx, "source")
		time.Sleep(6 * time.Second)
		synctest.Wait()
		for _, rec := range []*httptest.ResponseRecorder{other, replacement} {
			if rec.Code != http.StatusNoContent || rec.Body.Len() != 0 {
				t.Fatalf("wait timeout returned %d %q", rec.Code, rec.Body.String())
			}
		}
	})
}
