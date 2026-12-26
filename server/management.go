package main

import (
	"encoding/json"
	"errors"
	"github.com/jackc/pgx/v5"
	"net/http"
	"strings"
)

func liveAdmin(w http.ResponseWriter, r *http.Request, tx pgx.Tx, p userPrincipal) bool {
	var ok bool
	err := tx.QueryRow(r.Context(), `SELECT EXISTS(
		SELECT 1 FROM user_roles ur JOIN users u ON u.id=ur.user_id JOIN user_sessions s ON s.user_id=u.id
		WHERE ur.user_id=$1 AND u.enabled AND ur.role='admin' AND s.id=$2
		AND s.revoked_at IS NULL AND s.access_hash=$3 AND s.access_until>clock_timestamp()
		FOR SHARE OF ur,u,s)`, p.ID, p.Session, digest(bearer(r))).Scan(&ok)
	if err != nil {
		internal(w, err)
		return false
	}
	if !ok {
		fail(w, 403, "admin_required")
	}
	return ok
}
func finishChange(w http.ResponseWriter, r *http.Request, tx pgx.Tx, p userPrincipal, action, id string, err error) {
	ctx := r.Context()
	if err == nil {
		err = audit(ctx, tx, p.ID, action, id)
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
func (a *app) addAccount(w http.ResponseWriter, r *http.Request, p userPrincipal) {
	var in struct{ Email, Password, Role string }
	if !read(w, r, &in) {
		return
	}
	if in.Role != "user" && in.Role != "admin" {
		fail(w, 400, "invalid_role")
		return
	}
	if !a.limit(w, r, "admin-create:"+p.ID, 30, 60) {
		return
	}
	email := normalizeEmail(in.Email)
	if !loginName(email) || !validPassword(in.Password) {
		fail(w, 400, "invalid_email_or_password")
		return
	}
	hash := passwordHash(in.Password)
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
	err = insertAccount(ctx, tx, email, hash, in.Role, p.ID)
	if err == nil {
		err = tx.Commit(ctx)
	}
	switch {
	case errors.Is(err, errExists):
		fail(w, 409, "account_exists")
	case err != nil:
		internal(w, err)
	default:
		reply(w, 201, map[string]bool{"created": true})
	}
}
func (a *app) manageAccount(w http.ResponseWriter, r *http.Request, p userPrincipal) {
	id, action := r.PathValue("id"), r.PathValue("action")
	if id == p.ID || !uuidPattern.MatchString(id) {
		fail(w, 400, "invalid_user")
		return
	}
	var in struct{ Password, Role string }
	if !read(w, r, &in) {
		return
	}
	var hash string
	switch action {
	case "password":
		if !validPassword(in.Password) {
			fail(w, 400, "invalid_password")
			return
		}
		if !a.limit(w, r, "admin-reset:"+p.ID, 15, 60) {
			return
		}
		hash = passwordHash(in.Password)
	case "role":
		if in.Role != "admin" && in.Role != "user" {
			fail(w, 400, "invalid_role")
			return
		}
	case "logout":
	default:
		fail(w, 404, "unknown_action")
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
	var otherAdmin bool
	err = tx.QueryRow(ctx, "SELECT EXISTS(SELECT 1 FROM user_roles WHERE user_id=$1 AND role='admin') FROM users WHERE id=$1 FOR UPDATE", id).Scan(&otherAdmin)
	if noRows(w, err, "user_not_found") {
		return
	}
	event := "admin." + action
	switch action {
	case "password":
		if otherAdmin {
			fail(w, 403, "protected_admin")
			return
		}
		_, err = tx.Exec(ctx, "UPDATE users SET password_hash=$2 WHERE id=$1", id, hash)
	case "role":
		if otherAdmin == (in.Role == "admin") {
			w.WriteHeader(http.StatusNoContent)
			return
		}
		event += "." + in.Role
		_, err = tx.Exec(ctx, "DELETE FROM user_roles WHERE user_id=$1", id)
		if err == nil {
			_, err = tx.Exec(ctx, "INSERT INTO user_roles(user_id,role) VALUES($1,$2)", id, in.Role)
		}
	}
	if err == nil {
		_, err = tx.Exec(ctx, "UPDATE user_sessions SET revoked_at=now() WHERE user_id=$1 AND revoked_at IS NULL", id)
	}
	if err == nil {
		_, err = tx.Exec(ctx, "UPDATE connection_sessions SET state='ended',ended_at=now() WHERE state IN ('pending','approved') AND (source_id IN (SELECT id FROM devices WHERE owner_id=$1) OR target_id IN (SELECT id FROM devices WHERE owner_id=$1))", id)
	}
	finishChange(w, r, tx, p, event, id, err)
}

func (a *app) mySessions(w http.ResponseWriter, r *http.Request, p userPrincipal) {
	var data json.RawMessage
	err := a.db.QueryRow(r.Context(), jsonList+"SELECT id,created_at,access_until,refresh_until,id=$2 AS current_session FROM user_sessions WHERE user_id=$1 AND revoked_at IS NULL AND refresh_until>now() ORDER BY created_at DESC) t", p.ID, p.Session).Scan(&data)
	if err != nil {
		internal(w, err)
		return
	}
	reply(w, 200, data)
}
func (a *app) signOutSession(w http.ResponseWriter, r *http.Request, p userPrincipal) {
	id := r.PathValue("id")
	if !uuidPattern.MatchString(id) || id == p.Session {
		fail(w, 400, "invalid_session")
		return
	}
	ctx := r.Context()
	tx, err := a.tx(ctx)
	if err != nil {
		internal(w, err)
		return
	}
	defer tx.Rollback(ctx)
	tag, err := tx.Exec(ctx, "UPDATE user_sessions SET revoked_at=now() WHERE id=$1 AND user_id=$2 AND revoked_at IS NULL", id, p.ID)
	if err == nil && tag.RowsAffected() != 1 {
		fail(w, 404, "session_not_found")
		return
	}
	finishChange(w, r, tx, p, "session.revoked", id, err)
}
func (a *app) manageDevice(w http.ResponseWriter, r *http.Request, p userPrincipal) {
	var in struct {
		Name    *string
		Enabled *bool
	}
	id := r.PathValue("id")
	if !read(w, r, &in) {
		return
	}
	if !uuidPattern.MatchString(id) || (in.Name == nil) == (in.Enabled == nil) {
		fail(w, 400, "invalid_device")
		return
	}
	if in.Name != nil {
		name := strings.TrimSpace(*in.Name)
		if name == "" || len(name) > 100 || strings.ContainsAny(name, "\x00\r\n") {
			fail(w, 400, "invalid_device")
			return
		}
		in.Name = &name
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
	tag, err := tx.Exec(ctx, "UPDATE devices SET name=coalesce($2::text,name),enabled=coalesce($3::boolean,enabled) WHERE id=$1 AND EXISTS(SELECT 1 FROM device_credentials WHERE device_id=$1)", id, in.Name, in.Enabled)
	if err == nil && tag.RowsAffected() != 1 {
		fail(w, 404, "device_not_found")
		return
	}
	event := "device.renamed"
	if in.Enabled != nil {
		event = "device.enabled"
		if !*in.Enabled && err == nil {
			event = "device.suspended"
			_, err = tx.Exec(ctx, "UPDATE connection_sessions SET state='ended',ended_at=now() WHERE state IN ('approved','pending') AND (source_id=$1 OR target_id=$1)", id)
			if err == nil {
				err = a.cache.Del(ctx, "rx:online:"+id).Err()
			}
		}
	}
	finishChange(w, r, tx, p, event, id, err)
}
