package main

import (
	"encoding/json"
	"net/http"
)

func (a *app) adminSnapshot(w http.ResponseWriter, r *http.Request, p userPrincipal) {
	ctx := r.Context()
	devices, err := a.listDevices(ctx, "SELECT d.id::text,d.owner_id::text,d.name,d.os,d.version,d.enabled AND u.enabled,d.last_seen,d.enabled,u.enabled,EXISTS(SELECT 1 FROM device_credentials WHERE device_id=d.id),u.email FROM devices d JOIN users u ON u.id=d.owner_id ORDER BY d.created_at DESC LIMIT 500")
	if err != nil {
		internal(w, err)
		return
	}
	var totals struct{ Users, Devices, Pending, Approved int }
	err = a.db.QueryRow(ctx, "SELECT (SELECT count(*) FROM users),(SELECT count(*) FROM devices),(SELECT count(*) FROM connection_sessions WHERE state='pending' AND expires_at>now()),(SELECT count(*) FROM connection_sessions WHERE state='approved' AND expires_at>now())").Scan(&totals.Users, &totals.Devices, &totals.Pending, &totals.Approved)
	if err != nil {
		internal(w, err)
		return
	}
	var users, sessions, logs, grants json.RawMessage
	err = a.db.QueryRow(ctx, "SELECT ("+jsonList+
		"SELECT u.id,u.email,u.enabled,u.created_at,(SELECT count(*) FROM user_sessions us WHERE us.user_id=u.id AND us.revoked_at IS NULL AND us.refresh_until>now()) AS sessions,(SELECT max(created_at) FROM user_sessions us WHERE us.user_id=u.id) AS last_login,EXISTS(SELECT 1 FROM user_roles ur WHERE ur.user_id=u.id AND role='admin') AS admin,(SELECT count(*) FROM devices WHERE owner_id=u.id) AS devices FROM users u ORDER BY u.created_at DESC LIMIT 250) t),("+
		jsonList+"SELECT c.*,to_jsonb(s) AS stats FROM ("+visibleSessions+") c LEFT JOIN connection_statistics s ON s.session_id=c.id ORDER BY c.created_at DESC LIMIT 150) t),("+
		jsonList+"SELECT id,user_id,event,subject,created_at FROM audit_logs ORDER BY id DESC LIMIT 250) t),("+jsonList+"SELECT target_id, source_id, created_at, trust_id IS NOT NULL AS trusted FROM device_authorizations ORDER BY created_at DESC LIMIT 1000) t)").Scan(&users, &sessions, &logs, &grants)
	if err != nil {
		internal(w, err)
		return
	}
	reply(w, 200, map[string]any{"grants": grants, "totals": totals, "users": users, "devices": devices, "connections": sessions, "audit": logs})
}

func (a *app) adminUser(w http.ResponseWriter, r *http.Request, p userPrincipal) {
	id := r.PathValue("id")
	if !uuidPattern.MatchString(id) || p.ID == id {
		fail(w, 400, "invalid_user")
		return
	}
	var in struct{ Enabled *bool }
	if !read(w, r, &in) {
		return
	}
	if in.Enabled == nil {
		fail(w, 400, "enabled_required")
		return
	}
	ctx := r.Context()
	tx, err := a.tx(ctx)
	if err != nil {
		internal(w, err)
		return
	}
	defer tx.Rollback(ctx)
	if !liveAdmin(w, r, tx, p) {
		return
	}
	tag, err := tx.Exec(ctx, "UPDATE users SET enabled=$2 WHERE id=$1 AND id<>$3", id, *in.Enabled, p.ID)
	if err != nil {
		internal(w, err)
		return
	}
	if tag.RowsAffected() == 0 {
		fail(w, 404, "user_not_found")
		return
	}
	if !*in.Enabled {
		_, err = tx.Exec(ctx, "UPDATE user_sessions SET revoked_at=now() WHERE user_id=$1 AND revoked_at IS NULL", id)
		if err == nil {
			_, err = tx.Exec(ctx, "UPDATE connection_sessions SET state='ended',ended_at=now() WHERE state IN ('pending','approved') AND (source_id IN (SELECT id FROM devices WHERE owner_id=$1) OR target_id IN (SELECT id FROM devices WHERE owner_id=$1))", id)
		}
	}
	event := "account.disabled"
	if *in.Enabled {
		event = "account.enabled"
	}
	if err == nil {
		err = audit(ctx, tx, p.ID, event, id)
	}
	if err == nil {
		err = tx.Commit(ctx)
	}
	if err != nil {
		internal(w, err)
		return
	}
	w.WriteHeader(204)
}

func (a *app) adminEnd(w http.ResponseWriter, r *http.Request, p userPrincipal) {
	id := r.PathValue("id")
	if !uuidPattern.MatchString(id) {
		fail(w, 400, "invalid_connection")
		return
	}
	ctx := r.Context()
	tx, err := a.tx(ctx)
	if err != nil {
		internal(w, err)
		return
	}
	defer tx.Rollback(ctx)
	tag, err := tx.Exec(ctx, "UPDATE connection_sessions SET state='ended',ended_at=now() WHERE id=$1 AND expires_at>now() AND state IN ('pending','approved')", id)
	if err != nil {
		internal(w, err)
		return
	}
	if tag.RowsAffected() == 0 {
		fail(w, 404, "connection_not_found")
		return
	}
	if err = audit(ctx, tx, p.ID, "connection.admin_ended", id); err == nil {
		err = tx.Commit(ctx)
	}
	if err != nil {
		internal(w, err)
		return
	}
	w.WriteHeader(204)
}
