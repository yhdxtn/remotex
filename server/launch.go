package main

import (
	"encoding/hex"
	"encoding/json"
	"github.com/jackc/pgx/v5"
	"github.com/redis/go-redis/v9"
	"net/http"
	"time"
)

func (a *app) inboundGrants(w http.ResponseWriter, r *http.Request, p devicePrincipal) {
	var result json.RawMessage
	err := a.db.QueryRow(r.Context(), jsonList+"SELECT g.source_id,d.name,g.trust_id,g.created_at FROM device_authorizations g JOIN devices d ON d.id=g.source_id WHERE g.target_id=$1 ORDER BY g.created_at DESC) t", p.ID).Scan(&result)
	if err != nil {
		internal(w, err)
		return
	}
	reply(w, 200, result)
}

// Only the host can mint the local trust marker. Grant removal destroys it.
func (a *app) trustSource(w http.ResponseWriter, r *http.Request, p devicePrincipal) {
	source := r.PathValue("source")
	if !uuidPattern.MatchString(source) || source == p.ID {
		fail(w, 400, "invalid_device")
		return
	}
	if !a.limit(w, r, "trust:"+p.ID, 20, 60) {
		return
	}
	ctx := r.Context()
	tx, err := a.tx(ctx)
	if err != nil {
		internal(w, err)
		return
	}
	defer tx.Rollback(ctx)
	if _, err = deviceIdentity(ctx, tx, p.Hash); noRows(w, err, "device_disabled") {
		return
	}
	var marker string
	err = tx.QueryRow(ctx, "INSERT INTO device_authorizations(target_id,source_id,trust_id) SELECT $1,d.id,gen_random_uuid() FROM devices d JOIN users u ON u.id=d.owner_id WHERE d.id=$2 AND d.enabled AND u.enabled ON CONFLICT(target_id,source_id) DO UPDATE SET trust_id=excluded.trust_id RETURNING trust_id::text", p.ID, source).Scan(&marker)
	if noRows(w, err, "device_not_found") {
		return
	}
	if err = audit(ctx, tx, p.Owner, "device.trusted", p.ID+"/"+source); err == nil {
		err = tx.Commit(ctx)
	}
	if err != nil {
		internal(w, err)
		return
	}
	reply(w, 200, map[string]string{"trust_id": marker})
}

func ticketKey(raw string) string { return "rx:launch:" + hex.EncodeToString(digest(raw)) }

const launchTargets = `SELECT g.target_id FROM device_authorizations g
	JOIN devices s ON s.id=g.source_id JOIN devices d ON d.id=g.target_id
	LEFT JOIN users u ON u.id=d.owner_id
	WHERE s.owner_id=@owner AND s.enabled AND d.enabled AND coalesce(u.enabled,true)`

// The browser can request a handoff, but cannot choose a controller on a
// different computer. A local logged-in client must redeem the ticket.
func (a *app) issueLaunch(w http.ResponseWriter, r *http.Request, p userPrincipal) {
	target := r.PathValue("id")
	if !uuidPattern.MatchString(target) {
		fail(w, 400, "invalid_device")
		return
	}
	if !a.limit(w, r, "launch:"+p.ID, 20, 60) {
		return
	}
	ctx := r.Context()
	var ok bool
	err := a.db.QueryRow(ctx, "SELECT EXISTS("+launchTargets+" AND g.target_id=@target)", pgx.NamedArgs{"target": target, "owner": p.ID}).Scan(&ok)
	if err != nil {
		internal(w, err)
		return
	}
	if !ok {
		fail(w, 403, "device_grant_required")
		return
	}
	raw := token()
	if err = a.cache.Set(ctx, ticketKey(raw), p.Session+target, 45*time.Second).Err(); err != nil {
		internal(w, err)
		return
	}
	reply(w, 201, map[string]string{"ticket": raw})
}

func (a *app) consumeLaunch(w http.ResponseWriter, r *http.Request, p devicePrincipal) {
	if p.Owner == "" {
		fail(w, 403, "controller_login_required")
		return
	}
	var in struct{ Ticket string }
	if !read(w, r, &in) {
		return
	}
	if !tokenValid(in.Ticket) {
		fail(w, 400, "invalid_ticket")
		return
	}
	ctx := r.Context()
	data, err := a.cache.GetDel(ctx, ticketKey(in.Ticket)).Result()
	if err == redis.Nil {
		fail(w, 410, "ticket_expired")
		return
	}
	if err != nil {
		internal(w, err)
		return
	}
	if len(data) != 72 {
		fail(w, 400, "invalid_ticket")
		return
	}
	var ok bool
	err = a.db.QueryRow(ctx, "SELECT EXISTS(SELECT 1 FROM user_sessions s JOIN device_authorizations g ON g.target_id=$3 AND g.source_id=$4 WHERE s.id=$1 AND s.user_id=$2 AND s.revoked_at IS NULL AND s.refresh_until>now())", data[:36], p.Owner, data[36:], p.ID).Scan(&ok)
	if err != nil {
		internal(w, err)
		return
	}
	if !ok {
		fail(w, 403, "device_grant_required")
		return
	}
	reply(w, 200, map[string]string{"target": data[36:]})
}
