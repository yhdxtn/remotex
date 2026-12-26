package main

import (
	"net/http"
	"sync"
	"time"
)

// An in-process wake-up hint only. The authenticated /events snapshot remains
// authoritative across reconnects, missed notifications and multiple replicas.
type changeKey struct {
	service *app
	device  string
}

var waitingDevices sync.Map // changeKey -> chan struct{}

func (a *app) changes(w http.ResponseWriter, r *http.Request, p devicePrincipal) {
	key := changeKey{a, p.ID}
	wake := make(chan struct{})
	if _, waiting := waitingDevices.LoadOrStore(key, wake); waiting {
		fail(w, http.StatusTooManyRequests, "already_waiting")
		return
	}
	// A newer wait may already have registered after notifyDevices detached us.
	defer waitingDevices.CompareAndDelete(key, wake)
	timer := time.NewTimer(6 * time.Second)
	defer timer.Stop()
	select {
	case <-r.Context().Done():
		return
	case <-timer.C:
		w.WriteHeader(http.StatusNoContent)
	case <-wake:
		reply(w, http.StatusOK, map[string]bool{"changed": true})
	}
}

// Call only after commit. No database connection is retained while waiting.
func (a *app) notifyDevices(ids ...string) {
	for _, id := range ids {
		if wake, ok := waitingDevices.LoadAndDelete(changeKey{a, id}); ok {
			close(wake.(chan struct{}))
		}
	}
}
