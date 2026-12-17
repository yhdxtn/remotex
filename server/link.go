package main

import (
	"net/http"
	"os"
	"time"

	"github.com/pion/turn/v5"
)

func (a *app) link(w http.ResponseWriter, r *http.Request, p devicePrincipal) {
	tx, id := a.approvedSession(w, r, p)
	if tx == nil {
		return
	}
	defer tx.Rollback(r.Context())
	var viewer, trustedHost bool
	var expires time.Time
	err := tx.QueryRow(r.Context(), `SELECT c.source_id=$2,c.expires_at,
		c.target_id=$2 AND EXISTS(SELECT 1 FROM device_authorizations g WHERE g.source_id=c.source_id
			AND g.target_id=c.target_id AND g.trust_id=c.approved_trust_id)
		FROM connection_sessions c WHERE c.id=$1`, id, p.ID).Scan(&viewer, &expires, &trustedHost)
	if err != nil {
		internal(w, err)
		return
	}
	info := map[string]any{"viewer": viewer, "trusted_host": trustedHost, "expires": expires, "stun": os.Getenv("STUN_URI")}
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
