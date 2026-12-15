package main

import (
	"github.com/pion/turn/v5"
	"net/http"
	"os"
	"time"
)

func (a *app) link(w http.ResponseWriter, r *http.Request, p devicePrincipal) {
	tx, id := a.approvedSession(w, r, p)
	if tx == nil {
		return
	}
	defer tx.Rollback(r.Context())
	var viewer bool
	var expires time.Time
	err := tx.QueryRow(r.Context(), "SELECT source_id=$2,expires_at FROM connection_sessions WHERE id=$1", id, p.ID).Scan(&viewer, &expires)
	if err != nil {
		internal(w, err)
		return
	}
	info := map[string]any{"viewer": viewer, "expires": expires, "stun": os.Getenv("STUN_URI")}
	if uri, secret := os.Getenv("TURN_URI"), os.Getenv("TURN_SECRET"); uri != "" && len(secret) >= 32 {
		user, pass, err := turn.GenerateLongTermCredentials(secret, time.Until(expires)+time.Minute)
		if err != nil {
			internal(w, err)
			return
		}
		info["turn"], info["username"], info["password"] = uri, user, pass
	}
	reply(w, 200, info)
}
