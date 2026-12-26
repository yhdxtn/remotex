package main

import (
	"context"
	"net/http"
	"strings"
	"time"
)

const presenceTTL = 45 * time.Second

type devicePrincipal struct {
	ID, Owner string
	Hash      []byte
}
type deviceHandler func(http.ResponseWriter, *http.Request, devicePrincipal)

func deviceIdentity(ctx context.Context, q queryer, hash []byte) (devicePrincipal, error) {
	p := devicePrincipal{Hash: hash}
	err := q.QueryRow(ctx, "SELECT d.id::text,coalesce(d.owner_id::text,'') FROM devices d JOIN device_credentials c ON c.device_id=d.id LEFT JOIN users u ON u.id=d.owner_id WHERE c.secret_hash=$1 AND d.enabled AND coalesce(u.enabled,true)", hash).Scan(&p.ID, &p.Owner)
	return p, err
}
func (a *app) device(next deviceHandler) http.HandlerFunc {
	return func(w http.ResponseWriter, r *http.Request) {
		raw := bearer(r)
		if raw == "" {
			fail(w, 401, "device_authentication_required")
			return
		}
		p, err := deviceIdentity(r.Context(), a.db, digest(raw))
		if absent(err) {
			fail(w, 401, "device_authentication_required")
			return
		}
		if err != nil {
			internal(w, err)
			return
		}
		next(w, r, p)
	}
}

type deviceView struct {
	Code         string `json:"code"`
	Active       bool   `json:"active"`
	OwnerEnabled bool   `json:"owner_enabled"`
	Registered   bool   `json:"registered"`
	OwnerName    string `json:"owner_name,omitempty"`

	ID       string     `json:"id"`
	Owner    string     `json:"owner_id"`
	Name     string     `json:"name"`
	OS       string     `json:"os"`
	Version  string     `json:"version"`
	Enabled  bool       `json:"enabled"`
	Online   bool       `json:"online"`
	LastSeen *time.Time `json:"last_seen"`
}

func (a *app) listDevices(ctx context.Context, sql string, args ...any) ([]deviceView, error) {
	rows, err := a.db.Query(ctx, sql, args...)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	result := []deviceView{}
	keys := []string{}
	for rows.Next() {
		var d deviceView
		if err := rows.Scan(&d.ID, &d.Owner, &d.Name, &d.OS, &d.Version, &d.Enabled, &d.LastSeen, &d.Active, &d.OwnerEnabled, &d.Registered, &d.OwnerName, &d.Code); err != nil {
			return nil, err
		}
		result = append(result, d)
		keys = append(keys, "rx:online:"+d.ID)
	}
	if err := rows.Err(); err != nil {
		return nil, err
	}
	if len(keys) == 0 {
		return result, nil
	}
	alive, err := a.cache.MGet(ctx, keys...).Result()
	if err != nil {
		return nil, err
	}
	for i := range result {
		result[i].Online = result[i].Enabled && alive[i] != nil
	}
	return result, nil
}

func (a *app) devices(w http.ResponseWriter, r *http.Request, p userPrincipal) {
	source := r.URL.Query().Get("source")
	if source != "" && !uuidPattern.MatchString(source) {
		fail(w, 400, "invalid_device")
		return
	}
	devices, err := a.listDevices(r.Context(),
		deviceSelect+"''"+deviceFrom+"WHERE d.owner_id=$1 OR (d.enabled AND coalesce(u.enabled,true) AND EXISTS(SELECT 1 FROM device_authorizations g JOIN devices s ON s.id=g.source_id WHERE g.target_id=d.id AND s.id=NULLIF($2,'')::uuid AND s.owner_id=$1 AND s.enabled)) ORDER BY d.name,d.id LIMIT 500", p.ID, source)
	if err != nil {
		internal(w, err)
		return
	}
	reply(w, 200, devices)
}

const deviceSelect = `SELECT d.id::text,coalesce(d.owner_id::text,''),d.name,d.os,d.version,d.enabled AND coalesce(u.enabled,true),d.last_seen,d.enabled,coalesce(u.enabled,true),EXISTS(SELECT 1 FROM device_credentials WHERE device_id=d.id),`
const deviceFrom = ` AS owner_name,d.device_code FROM devices d LEFT JOIN users u ON u.id=d.owner_id `

func (a *app) pauseReceiver(w http.ResponseWriter, r *http.Request, p devicePrincipal) {
	ctx := r.Context()
	tx, err := a.tx(ctx)
	if err != nil {
		internal(w, err)
		return
	}
	defer tx.Rollback(ctx)
	if err = a.cache.Del(ctx, "rx:online:"+p.ID).Err(); err == nil {
		_, err = tx.Exec(ctx, `UPDATE connection_sessions SET state='ended',ended_at=now() WHERE target_id=$1 AND state IN ('pending','approved')`, p.ID)
	}
	finishChange(w, r, tx, userPrincipal{ID: p.Owner}, "receiver.paused", p.ID, err)
}

func (a *app) untrustSource(w http.ResponseWriter, r *http.Request, p devicePrincipal) {
	source := r.PathValue("source")
	if !uuidPattern.MatchString(source) {
		fail(w, 400, "invalid_device")
		return
	}
	ctx := r.Context()
	tx, err := a.tx(ctx)
	if err != nil {
		internal(w, err)
		return
	}
	defer tx.Rollback(ctx)
	if _, err = tx.Exec(ctx, "DELETE FROM device_authorizations WHERE target_id=$1 AND source_id=$2", p.ID, source); err == nil {
		_, err = tx.Exec(ctx, `UPDATE connection_sessions SET state='ended',ended_at=now() WHERE target_id=$1 AND source_id=$2 AND state IN ('pending','approved')`, p.ID, source)
	}
	finishChange(w, r, tx, userPrincipal{ID: p.Owner}, "device.authorization.revoked", p.ID+"/"+source, err)
}

func (a *app) enrollReceiver(w http.ResponseWriter, r *http.Request) {
	if a.limit(w, r, "receiver:"+remoteIP(r), 20, 3600) {
		a.enroll(w, r, userPrincipal{})
	}
}

func (a *app) enroll(w http.ResponseWriter, r *http.Request, p userPrincipal) {
	var in struct{ Name, OS, Version, Receiver string }
	if !read(w, r, &in) {
		return
	}
	in.Name = strings.TrimSpace(in.Name)
	if in.Name == "" || len(in.Name) > 100 || len(in.OS) > 80 || len(in.Version) > 40 || strings.ContainsAny(in.Name+in.OS+in.Version, "\x00\r\n") {
		fail(w, 400, "invalid_device")
		return
	}
	if p.ID != "" && !a.limit(w, r, "device-enroll:"+p.ID, 12, 3600) {
		return
	}
	ctx := r.Context()
	key := token()
	tx, err := a.tx(ctx)
	if err != nil {
		internal(w, err)
		return
	}
	defer tx.Rollback(ctx)
	var id string
	switch {
	case p.ID == "":
		err = tx.QueryRow(ctx, "INSERT INTO devices(name,os,version) VALUES($1,$2,$3) RETURNING id::text", in.Name, in.OS, in.Version).Scan(&id)
	case in.Receiver != "":
		// Retrying a successful claim must retain the device ID, code and grants.
		key = in.Receiver
		err = tx.QueryRow(ctx, `UPDATE devices d SET owner_id=$1,version=$3 FROM device_credentials c
		 WHERE c.device_id=d.id AND c.secret_hash=$2 AND d.enabled AND (d.owner_id IS NULL OR d.owner_id=$1)
		 AND EXISTS(SELECT 1 FROM users WHERE id=$1 AND enabled)
		 AND (d.owner_id=$1 OR (SELECT count(*) FROM devices WHERE owner_id=$1 AND enabled)<100) RETURNING d.id::text`, p.ID, digest(key), in.Version).Scan(&id)
	default:
		err = tx.QueryRow(ctx, "INSERT INTO devices(owner_id,name,os,version) SELECT id,$2,$3,$4 FROM users WHERE id=$1 AND enabled AND (SELECT count(*) FROM devices WHERE owner_id=$1 AND enabled)<100 RETURNING id::text", p.ID, in.Name, in.OS, in.Version).Scan(&id)
	}
	if absent(err) {
		fail(w, 409, "device_limit_or_account_disabled")
		return
	}
	if err == nil && (p.ID == "" || in.Receiver == "") {
		_, err = tx.Exec(ctx, "INSERT INTO device_credentials(device_id,secret_hash) VALUES($1,$2)", id, digest(key))
	}
	if err == nil {
		err = audit(ctx, tx, p.ID, "device.enrolled", id)
	}
	if err == nil {
		err = tx.Commit(ctx)
	}
	if err != nil {
		internal(w, err)
		return
	}
	reply(w, 201, map[string]string{"id": id, "credential": key})
}

func (a *app) heartbeat(w http.ResponseWriter, r *http.Request, p devicePrincipal) {
	ctx := r.Context()
	var in struct {
		Version string
		Paused  bool
	}
	if r.ContentLength > 0 && !read(w, r, &in) {
		return
	}
	if len(in.Version) > 40 || strings.ContainsAny(in.Version, "\x00\r\n") {
		fail(w, 400, "invalid_version")
		return
	}
	var code string
	if err := a.db.QueryRow(ctx, "UPDATE devices SET last_seen=now(),version=coalesce(nullif($2,''),version) WHERE id=$1 AND enabled RETURNING device_code", p.ID, in.Version).Scan(&code); err != nil {
		internal(w, err)
		return
	}
	var err error
	if in.Paused {
		err = a.cache.Del(ctx, "rx:online:"+p.ID).Err()
	} else {
		err = a.cache.Set(ctx, "rx:online:"+p.ID, "1", presenceTTL).Err()
	}
	if err != nil {
		internal(w, err)
		return
	}
	reply(w, 200, map[string]string{"id": p.ID, "code": code})
}

func (a *app) grant(w http.ResponseWriter, r *http.Request, p userPrincipal) {
	target, source := r.PathValue("target"), r.PathValue("source")
	if target == source || !uuidPattern.MatchString(target) || !uuidPattern.MatchString(source) {
		fail(w, 400, "invalid_device")
		return
	}
	ctx := r.Context()
	tx, err := a.tx(ctx)
	if err != nil {
		internal(w, err)
		return
	}
	defer tx.Rollback(ctx)
	if p.Admin && r.Method == http.MethodDelete && !liveAdmin(w, r, tx, p) {
		return
	}
	var allowed bool
	err = tx.QueryRow(ctx, "SELECT EXISTS(SELECT 1 FROM devices d LEFT JOIN users u ON u.id=d.owner_id WHERE d.id=$1 AND ((d.owner_id=$2 AND d.enabled AND u.enabled) OR $3::boolean))", target, p.ID, p.Admin && r.Method == "DELETE").Scan(&allowed)
	if err != nil {
		internal(w, err)
		return
	}
	if !allowed {
		fail(w, 404, "device_not_found")
		return
	}
	event := "device.authorization.granted"
	if r.Method == "PUT" {
		var exists bool
		err = tx.QueryRow(ctx, "SELECT EXISTS(SELECT 1 FROM devices d JOIN users u ON u.id=d.owner_id WHERE d.id=$1 AND d.enabled AND u.enabled)", source).Scan(&exists)
		if err != nil {
			internal(w, err)
			return
		}
		if !exists {
			fail(w, 404, "device_not_found")
			return
		}
		_, err = tx.Exec(ctx, "INSERT INTO device_authorizations(target_id,source_id) VALUES($1,$2) ON CONFLICT DO NOTHING", target, source)
	} else {
		event = "device.authorization.revoked"
		_, err = tx.Exec(ctx, "DELETE FROM device_authorizations WHERE target_id=$1 AND source_id=$2", target, source)
		if err == nil {
			_, err = tx.Exec(ctx, "UPDATE connection_sessions SET state='ended',ended_at=now() WHERE target_id=$1 AND source_id=$2 AND state IN ('pending','approved')", target, source)
		}
	}
	if err == nil {
		err = audit(ctx, tx, p.ID, event, target+"/"+source)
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

func (a *app) disableDevice(w http.ResponseWriter, r *http.Request, p userPrincipal) {
	id := r.PathValue("id")
	if !uuidPattern.MatchString(id) {
		fail(w, 400, "invalid_device")
		return
	}
	ctx := r.Context()
	tx, err := a.tx(ctx)
	if err != nil {
		internal(w, err)
		return
	}
	defer tx.Rollback(ctx)
	if p.Admin && !liveAdmin(w, r, tx, p) {
		return
	}
	tag, err := tx.Exec(ctx, "UPDATE devices SET enabled=false WHERE id=$1 AND (owner_id=$2 OR $3::boolean) AND EXISTS(SELECT 1 FROM device_credentials WHERE device_id=devices.id)", id, p.ID, p.Admin)
	if err != nil {
		internal(w, err)
		return
	}
	if tag.RowsAffected() == 0 {
		fail(w, 404, "device_not_found")
		return
	}
	if _, err = tx.Exec(ctx, "DELETE FROM device_credentials WHERE device_id=$1", id); err == nil {
		_, err = tx.Exec(ctx, "DELETE FROM device_authorizations WHERE source_id=$1 OR target_id=$1", id)
	}
	if err == nil {
		_, err = tx.Exec(ctx, "UPDATE connection_sessions SET state='ended',ended_at=now() WHERE (source_id=$1 OR target_id=$1) AND state IN ('pending','approved')", id)
	}
	if err == nil {
		err = audit(ctx, tx, p.ID, "device.disabled", id)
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
