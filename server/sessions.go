package main

import (
	"context"
	"encoding/json"
	"net/http"
	"regexp"
	"strconv"
	"time"

	"github.com/coder/websocket"
	"github.com/jackc/pgx/v5"
)

func noRows(w http.ResponseWriter, err error, code string) bool {
	if absent(err) {
		fail(w, 409, code)
		return true
	}
	if err != nil {
		internal(w, err)
		return true
	}
	return false
}

var deviceCode = regexp.MustCompile(`^[1-9][0-9]{8}$`)

func (a *app) requestConnection(w http.ResponseWriter, r *http.Request, p devicePrincipal) {
	var in struct{ Target, Code string }
	if !read(w, r, &in) {
		return
	}
	byCode := in.Code != ""
	if (byCode && (!deviceCode.MatchString(in.Code) || in.Target != "")) || (!byCode && (!uuidPattern.MatchString(in.Target) || in.Target == p.ID)) {
		fail(w, 400, "invalid_target")
		return
	}
	if !a.limit(w, r, "session:"+p.ID, 20, 60) {
		return
	}
	ctx := r.Context()
	access := r.Header.Get("X-RemoteX-Access")
	if p.Owner == "" || !tokenValid(access) {
		fail(w, 401, "controller_login_required")
		return
	}
	if byCode && !a.limit(w, r, "invites:"+p.Owner, 12, 60) {
		return
	}
	tx, err := a.tx(ctx)
	if err != nil {
		internal(w, err)
		return
	}
	defer tx.Rollback(ctx)
	if _, err = deviceIdentity(ctx, tx, p.Hash); noRows(w, err, "device_disabled") {
		return
	}
	var login string
	err = tx.QueryRow(ctx, `SELECT id::text FROM user_sessions WHERE user_id=$1 AND access_hash=$2 AND access_until>now() AND revoked_at IS NULL FOR UPDATE`, p.Owner, digest(access)).Scan(&login)
	if absent(err) {
		fail(w, 401, "controller_login_required")
		return
	}
	if err != nil {
		internal(w, err)
		return
	}
	var enabled bool
	if err = tx.QueryRow(ctx, "SELECT connections_enabled FROM system_settings WHERE singleton FOR SHARE").Scan(&enabled); err != nil {
		internal(w, err)
		return
	}
	if !enabled {
		fail(w, 409, "connections_paused")
		return
	}
	if byCode {
		err = tx.QueryRow(ctx, `SELECT d.id::text FROM devices d LEFT JOIN users u ON d.owner_id=u.id WHERE device_code=$1 AND d.id<>$2 AND d.enabled AND coalesce(u.enabled,true)`, in.Code, p.ID).Scan(&in.Target)
		if absent(err) {
			fail(w, 409, "target_offline")
			return
		}
		if err != nil {
			internal(w, err)
			return
		}
	}
	var allowed bool
	err = tx.QueryRow(ctx, `SELECT EXISTS(SELECT 1 FROM device_authorizations g JOIN devices d ON d.id=g.target_id LEFT JOIN users u ON u.id=d.owner_id WHERE g.source_id=$1 AND g.target_id=$2 AND d.enabled AND coalesce(u.enabled,true))`, p.ID, in.Target).Scan(&allowed)
	if err != nil {
		internal(w, err)
		return
	}
	if !allowed && !byCode {
		fail(w, 403, "device_grant_required")
		return
	}
	n, err := a.cache.Exists(ctx, "rx:online:"+in.Target).Result()
	if err != nil {
		internal(w, err)
		return
	}
	if n == 0 {
		fail(w, 409, "target_offline")
		return
	}
	if !allowed && !a.limit(w, r, "incoming:"+in.Target, 6, 60) {
		return
	}
	// This transaction shares the advisory lock used by approvals and stats.
	// The unique live pair index allows at most one row to be retired. When
	// no sample exists, only the approval audit establishes the start time.
	var previous string
	var stale bool
	err = tx.QueryRow(ctx, `UPDATE connection_sessions c
		SET state='ended', ended_at=least(expires_at,now()), approved_trust_id=NULL
		WHERE source_id=$1 AND target_id=$2 AND state IN ('pending','approved')
		  AND (expires_at<=now() OR (state='approved' AND coalesce(
		    (SELECT measured_at < now()-interval '30 seconds' FROM connection_statistics WHERE session_id=c.id),
		    (SELECT max(created_at) < now()-interval '2 minutes' FROM audit_logs
		      WHERE subject=c.id::text AND event IN ('connection.approved','connection.trusted'))
		  )))
		RETURNING id::text, expires_at>now()`, p.ID, in.Target).Scan(&previous, &stale)
	if err != nil && !absent(err) {
		internal(w, err)
		return
	}
	if stale {
		if err = audit(ctx, tx, p.Owner, "connection.stale_ended", previous); err != nil {
			internal(w, err)
			return
		}
	}
	var id string
	err = tx.QueryRow(ctx, "INSERT INTO connection_sessions(source_id,target_id,state,expires_at,controller_session,invitation) VALUES($1,$2,'pending',now()+interval '90 seconds',$3,$4) ON CONFLICT DO NOTHING RETURNING id::text", p.ID, in.Target, login, !allowed).Scan(&id)
	if noRows(w, err, "request_already_open") {
		return
	}
	if err = audit(ctx, tx, p.Owner, "connection.requested", id); err == nil {
		err = tx.Commit(ctx)
	}
	if err != nil {
		internal(w, err)
		return
	}
	a.notifyDevices(p.ID, in.Target)
	reply(w, 201, map[string]string{"id": id, "state": "pending"})
}

func (a *app) decideConnection(w http.ResponseWriter, r *http.Request, p devicePrincipal) {
	id := r.PathValue("id")
	if !uuidPattern.MatchString(id) {
		fail(w, 400, "invalid_connection")
		return
	}
	var in struct {
		State   string
		TrustID string `json:"trust_id"`
	}
	if !read(w, r, &in) {
		return
	}
	if in.State != "approved" && in.State != "denied" && in.State != "ended" {
		fail(w, 400, "invalid_state")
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
	if in.TrustID != "" {
		var ok bool
		if in.State != "approved" || !uuidPattern.MatchString(in.TrustID) {
			fail(w, 400, "invalid_trust")
			return
		}
		err = tx.QueryRow(ctx, "SELECT EXISTS(SELECT 1 FROM connection_sessions c JOIN device_authorizations g USING(target_id,source_id) WHERE c.id=$1 AND c.target_id=$2 AND g.trust_id=$3)", id, p.ID, in.TrustID).Scan(&ok)
		if err != nil {
			internal(w, err)
			return
		}
		if !ok {
			fail(w, 403, "invalid_trust")
			return
		}
	}
	var minutes int
	if in.State == "approved" {
		var ok bool
		if minutes, ok = approvalMinutes(w, r, tx); !ok {
			return
		}
	}
	var source, target string
	err = tx.QueryRow(ctx, "UPDATE connection_sessions SET state=$3, expires_at=CASE WHEN $3='approved' THEN now()+make_interval(mins => $5) ELSE expires_at END, ended_at=CASE WHEN $3='approved' THEN NULL ELSE now() END, approved_trust_id=CASE WHEN $3='approved' THEN NULLIF($4,'')::uuid ELSE NULL END "+
		"WHERE id=$1 AND expires_at>now() AND (($3='ended' AND state IN ('pending','approved') AND (source_id=$2 OR target_id=$2)) OR ($3 IN ('approved','denied') AND state='pending' AND target_id=$2 AND (invitation OR EXISTS(SELECT 1 FROM device_authorizations g WHERE g.source_id=connection_sessions.source_id AND g.target_id=connection_sessions.target_id)))) "+
		"RETURNING source_id::text,target_id::text", id, p.ID, in.State, in.TrustID, minutes).Scan(&source, &target)
	if noRows(w, err, "transition_unavailable") {
		return
	}
	event := "connection." + in.State
	if in.TrustID != "" {
		event = "connection.trusted"
	}
	if err = audit(ctx, tx, p.Owner, event, id); err == nil {
		err = tx.Commit(ctx)
	}
	if err != nil {
		internal(w, err)
		return
	}
	a.notifyDevices(source, target)
	w.WriteHeader(204)
}

const visibleSessions = "SELECT id,source_id,target_id,CASE WHEN expires_at<=now() AND state IN ('pending','approved') THEN 'expired' ELSE state END AS state,created_at,expires_at,coalesce(ended_at,CASE WHEN expires_at<=now() THEN expires_at END) AS ended_at FROM connection_sessions"
const jsonList = "SELECT coalesce(jsonb_agg(to_jsonb(t)), '[]'::jsonb) FROM ("

func (a *app) sessionSnapshot(ctx context.Context, p devicePrincipal) (json.RawMessage, error) {
	var result json.RawMessage
	err := a.db.QueryRow(ctx, jsonList+`SELECT c.*,CASE WHEN c.target_id=$1 AND c.state='pending' THEN g.trust_id END AS trust_id,
	 CASE WHEN c.target_id=$1 THEN d.name END AS source_name, CASE WHEN c.target_id=$1 THEN d.device_code END AS source_code,
	 CASE WHEN c.target_id=$1 AND c.state='pending' THEN u.email END AS source_account FROM (`+visibleSessions+`) c
	 LEFT JOIN device_authorizations g USING (target_id,source_id) JOIN devices d ON d.id=c.source_id LEFT JOIN users u ON u.id=d.owner_id
	 WHERE c.source_id=$1 OR c.target_id=$1 ORDER BY c.created_at DESC LIMIT 80) t`, p.ID).Scan(&result)
	return result, err
}

// HTTP is useful for initial state and clients reconnecting after sleep.
func (a *app) events(w http.ResponseWriter, r *http.Request, p devicePrincipal) {
	data, err := a.sessionSnapshot(r.Context(), p)
	if err != nil {
		internal(w, err)
		return
	}
	reply(w, 200, data)
}
func (a *app) watch(w http.ResponseWriter, r *http.Request, p devicePrincipal) {
	if !a.limit(w, r, "watch:"+p.ID, 12, 60) {
		return
	}
	ws, err := websocket.Accept(w, r, nil)
	if err != nil {
		return
	}
	defer ws.CloseNow()
	ctx, cancel := context.WithTimeout(r.Context(), 2*time.Minute)
	defer cancel()
	ctx = ws.CloseRead(ctx)
	tick := time.NewTicker(2 * time.Second)
	defer tick.Stop()
	var previous string
	for {
		if _, err = deviceIdentity(ctx, a.db, p.Hash); err != nil {
			_ = ws.Close(websocket.StatusPolicyViolation, "device unavailable")
			return
		}
		data, err := a.sessionSnapshot(ctx, p)
		if err != nil {
			return
		}
		current := string(data)
		if current != previous {
			if err := ws.Write(ctx, websocket.MessageText, data); err != nil {
				return
			}
			previous = current
		}
		select {
		case <-tick.C:
		case <-ctx.Done():
			return
		}
	}
}

func (a *app) approvedSession(w http.ResponseWriter, r *http.Request, p devicePrincipal) (pgx.Tx, string) {
	id := r.PathValue("id")
	if !uuidPattern.MatchString(id) {
		fail(w, 400, "invalid_connection")
		return nil, ""
	}
	ctx := r.Context()
	tx, err := a.tx(ctx)
	if err != nil {
		internal(w, err)
		return nil, ""
	}
	if _, err = deviceIdentity(ctx, tx, p.Hash); noRows(w, err, "device_disabled") {
		_ = tx.Rollback(ctx)
		return nil, ""
	}
	var allowed bool
	err = tx.QueryRow(ctx, "SELECT EXISTS(SELECT 1 FROM connection_sessions WHERE id=$1 AND (source_id=$2 OR target_id=$2) AND state='approved' AND expires_at>now())", id, p.ID).Scan(&allowed)
	if err != nil || !allowed {
		_ = tx.Rollback(ctx)
		if err != nil {
			internal(w, err)
		} else {
			fail(w, 403, "session_not_approved")
		}
		return nil, ""
	}
	return tx, id
}

func (a *app) postSignal(w http.ResponseWriter, r *http.Request, p devicePrincipal) {
	var in struct{ Type, Value string }
	if !read(w, r, &in) {
		return
	}
	if (in.Type != "offer" && in.Type != "answer" && in.Type != "candidate") || len(in.Value) < 1 || len(in.Value) > 4096 {
		fail(w, 400, "invalid_signal")
		return
	}
	tx, id := a.approvedSession(w, r, p)
	if tx == nil {
		return
	}
	ctx := r.Context()
	defer tx.Rollback(ctx)
	tag, err := tx.Exec(ctx, "INSERT INTO signaling_messages(session_id,sender_id,payload) SELECT $1,$2,jsonb_build_object('type',$3::text,'value',$4::text) WHERE (SELECT count(*) FROM signaling_messages WHERE session_id=$1 AND sender_id=$2)<128", id, p.ID, in.Type, in.Value)
	if err != nil {
		internal(w, err)
		return
	}
	if tag.RowsAffected() == 0 {
		fail(w, 429, "signal_limit")
		return
	}
	if err = tx.Commit(ctx); err != nil {
		internal(w, err)
		return
	}
	w.WriteHeader(204)
}
func (a *app) getSignals(w http.ResponseWriter, r *http.Request, p devicePrincipal) {
	var after int64
	if raw := r.URL.Query().Get("after"); raw != "" {
		parsed, err := strconv.ParseInt(raw, 10, 64)
		if err != nil || parsed < 0 {
			fail(w, 400, "invalid_cursor")
			return
		}
		after = parsed
	}
	tx, id := a.approvedSession(w, r, p)
	if tx == nil {
		return
	}
	ctx := r.Context()
	defer tx.Rollback(ctx)
	var messages json.RawMessage
	err := tx.QueryRow(ctx, jsonList+"SELECT id,sender_id,payload FROM signaling_messages WHERE session_id=$1 AND sender_id<>$2 AND id>$3 ORDER BY id LIMIT 128) t", id, p.ID, after).Scan(&messages)
	if err != nil {
		internal(w, err)
		return
	}
	reply(w, 200, messages)
}
