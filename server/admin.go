package main

import "net/http"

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
	if !liveAdmin(w, r, tx, p) {
		return
	}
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
