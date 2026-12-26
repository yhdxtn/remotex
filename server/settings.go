package main

import (
	"encoding/json"
	"net/http"

	"github.com/jackc/pgx/v5"
)

type accessSettings struct {
	Registration      bool  `json:"registration"`
	Connections       bool  `json:"connections"`
	Minutes           int   `json:"minutes"`
	Limit             int   `json:"limit"`
	Revision          int64 `json:"revision"`
	AllowRegistration bool  `json:"allow_registration"`
}

func (a *app) settings(w http.ResponseWriter, r *http.Request, p userPrincipal) {
	ctx := r.Context()
	if r.Method == http.MethodGet {
		s := accessSettings{AllowRegistration: a.signup}
		err := a.db.QueryRow(ctx, "SELECT registration_enabled, connections_enabled, session_minutes, connection_limit, revision FROM system_settings WHERE singleton").Scan(&s.Registration, &s.Connections, &s.Minutes, &s.Limit, &s.Revision)
		if err != nil {
			internal(w, err)
			return
		}
		s.Registration = s.AllowRegistration && s.Registration
		reply(w, 200, s)
		return
	}
	var in struct {
		Registration *bool `json:"registration"`
		Connections  *bool `json:"connections"`
		Minutes      int   `json:"minutes"`
		Limit        *int  `json:"limit"`
		Revision     int64 `json:"revision"`
	}
	if !read(w, r, &in) {
		return
	}
	if in.Registration == nil || in.Connections == nil || in.Revision < 1 || in.Minutes < 1 || in.Minutes > 15 || in.Limit == nil || *in.Limit < 0 || *in.Limit > 10000 || (*in.Registration && !a.signup) {
		fail(w, 400, "invalid_settings")
		return
	}
	tx, err := a.tx(ctx)
	if err != nil {
		internal(w, err)
		return
	}
	defer tx.Rollback(ctx)
	if !liveAdmin(w, r, tx, p) {
		return
	}
	result, err := tx.Exec(ctx, `UPDATE system_settings SET registration_enabled=$1,connections_enabled=$2,
        session_minutes=$3,connection_limit=$4,revision=revision+1 WHERE singleton AND revision=$5`,
		*in.Registration, *in.Connections, in.Minutes, *in.Limit, in.Revision)
	if err != nil {
		internal(w, err)
		return
	}
	if result.RowsAffected() != 1 {
		fail(w, 409, "settings_changed")
		return
	}
	changes, _ := json.Marshal(in)
	if err = audit(ctx, tx, p.ID, "settings.updated", string(changes)); err == nil {
		err = tx.Commit(ctx)
	}
	if err != nil {
		internal(w, err)
		return
	}
	w.WriteHeader(http.StatusNoContent)
}

// Serialize the capacity check with other approvals and policy writes. End and
// deny operations never wait on this row and remain available during maintenance.
func approvalMinutes(w http.ResponseWriter, r *http.Request, tx pgx.Tx) (int, bool) {
	ctx := r.Context()
	var enabled bool
	var limit, minutes int
	err := tx.QueryRow(ctx, "SELECT connections_enabled,connection_limit,session_minutes FROM system_settings WHERE singleton FOR UPDATE").Scan(&enabled, &limit, &minutes)
	if err != nil {
		internal(w, err)
		return 0, false
	}
	if !enabled {
		fail(w, 409, "connections_paused")
		return 0, false
	}
	if limit > 0 {
		var full bool
		if err = tx.QueryRow(ctx, "SELECT count(*) >= $1 FROM connection_sessions WHERE state='approved' AND expires_at>now()", limit).Scan(&full); err != nil {
			internal(w, err)
			return 0, false
		}
		if full {
			fail(w, 409, "capacity_reached")
			return 0, false
		}
	}
	return minutes, true
}
