package main

import "net/http"

func (a *app) statistics(w http.ResponseWriter, r *http.Request, p devicePrincipal) {
	var s struct {
		Local, Remote                            string
		RTT, Sent, Received, Kbps, Lost, Packets int64
	}
	if !read(w, r, &s) {
		return
	}
	valid := map[string]bool{"host": true, "srflx": true, "prflx": true, "relay": true}
	if !valid[s.Local] || !valid[s.Remote] || min(s.RTT, s.Sent, s.Received, s.Kbps, s.Lost, s.Packets) < 0 || s.Lost > s.Packets {
		fail(w, 400, "invalid_stats")
		return
	}
	tx, id := a.approvedSession(w, r, p)
	if tx == nil {
		return
	}
	ctx := r.Context()
	defer tx.Rollback(ctx)
	tag, err := tx.Exec(ctx, `INSERT INTO connection_statistics(session_id,local_type,remote_type,rtt_us,sent,received,kbps,lost,packets)
 SELECT id,$3,$4,$5,$6,$7,$8,$9,$10 FROM connection_sessions WHERE id=$1 AND target_id=$2 AND state='approved' AND expires_at>now()
 ON CONFLICT(session_id) DO UPDATE SET local_type=excluded.local_type,remote_type=excluded.remote_type,rtt_us=excluded.rtt_us,sent=excluded.sent,received=excluded.received,kbps=excluded.kbps,lost=excluded.lost,packets=excluded.packets,measured_at=now()`, id, p.ID, s.Local, s.Remote, s.RTT, s.Sent, s.Received, s.Kbps, s.Lost, s.Packets)
	if err == nil && tag.RowsAffected() != 1 {
		fail(w, 403, "host_required")
		return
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
