package main

import (
	"context"
	"encoding/json"
	"net/http"
	"net/url"
	"strconv"
	"strings"
	"unicode/utf8"

	"github.com/jackc/pgx/v5"
)

// Keep the original snapshot response for older consoles. New consoles request
// a single page. Only these server-defined fragments are interpolated in SQL.
type adminList struct {
	query, fields, order string
	legacyLimit          int
}

const endpointColumns = `src.name AS source_name, dst.name AS target_name,
	src.device_code AS source_code, dst.device_code AS target_code,
	coalesce(su.email,'免登录接收') AS source_account, coalesce(tu.email,'免登录接收') AS target_account`

const endpointJoins = ` JOIN devices src ON src.id=c.source_id JOIN devices dst ON dst.id=c.target_id
	LEFT JOIN users su ON su.id=src.owner_id LEFT JOIN users tu ON tu.id=dst.owner_id `

const endpointFields = "source_id,target_id,source_name,target_name,source_code,target_code,source_account,target_account"

var adminLists = map[string]adminList{
	"users": {
		query: `SELECT u.id,u.email,u.enabled,u.created_at,
			(SELECT count(*) FROM user_sessions WHERE user_id=u.id AND revoked_at IS NULL AND refresh_until>now()) AS sessions,
			(SELECT max(created_at) FROM user_sessions WHERE user_id=u.id) AS last_login,
			EXISTS(SELECT 1 FROM user_roles WHERE user_id=u.id AND role='admin') AS admin,
			(SELECT count(*) FROM devices WHERE owner_id=u.id) AS devices FROM users u`,
		fields: "id,email", order: "created_at DESC,id DESC", legacyLimit: 250,
	},
	"devices": {
		query: `SELECT d.id,d.device_code AS code,d.name,d.os,d.version,d.last_seen,d.created_at,
			coalesce(d.owner_id::text,'') AS owner_id,coalesce(u.email,'免登录接收') AS owner_name,
			d.enabled AS active,coalesce(u.enabled,true) AS owner_enabled,d.enabled AND coalesce(u.enabled,true) AS enabled,
			EXISTS(SELECT 1 FROM device_credentials WHERE device_id=d.id) AS registered,
			d.id IN (` + launchTargets + `) AS can_launch,d.id::text=ANY(@online::text[]) AS online
			FROM devices d LEFT JOIN users u ON u.id=d.owner_id`,
		fields: "id,code,name,owner_id,owner_name,os,version", order: "created_at DESC,id DESC", legacyLimit: 500,
	},
	"connections": {
		query: `SELECT c.*,to_jsonb(s) AS stats,` + endpointColumns + ` FROM (` + visibleSessions + `) c` + endpointJoins + `
			LEFT JOIN connection_statistics s ON s.session_id=c.id
			WHERE @state::text='' OR c.state=@state OR (@state='live' AND c.state IN ('pending','approved'))`,
		fields: "id,state," + endpointFields, order: "created_at DESC,id DESC", legacyLimit: 150,
	},
	"grants": {
		query: `SELECT c.target_id,c.source_id,c.created_at,c.trust_id IS NOT NULL AS trusted,` + endpointColumns +
			` FROM device_authorizations c` + endpointJoins,
		fields: endpointFields, order: "created_at DESC,target_id,source_id", legacyLimit: 1000,
	},
	"audit": {
		query: `SELECT l.id,l.user_id,l.event,l.subject,l.created_at,coalesce(u.email,'') AS actor
			FROM audit_logs l LEFT JOIN users u ON u.id=l.user_id`,
		fields: "id,user_id,event,subject,actor", order: "id DESC", legacyLimit: 250,
	},
}

type adminFilter struct {
	section, query, state string
	page, size            int
}

func parseAdminFilter(values url.Values) (adminFilter, bool) {
	f := adminFilter{section: values.Get("section"), query: strings.TrimSpace(values.Get("q")), state: values.Get("state"), page: 1, size: 10}
	if f.section == "" {
		return f, f.query == "" && f.state == "" && !values.Has("page") && !values.Has("page_size")
	}
	if _, ok := adminLists[f.section]; !ok || len(f.query) > 256 || strings.ContainsRune(f.query, '\x00') || !utf8.ValidString(f.query) {
		return f, false
	}
	if values.Has("page") {
		f.page, _ = strconv.Atoi(values.Get("page"))
	}
	if values.Has("page_size") {
		f.size, _ = strconv.Atoi(values.Get("page_size"))
	}
	if f.page < 1 || f.page > 10000000 || f.size < 1 || f.size > 100 {
		return f, false
	}
	switch f.state {
	case "":
	case "live", "pending", "approved", "denied", "ended", "expired":
		if f.section != "connections" {
			return f, false
		}
	default:
		return f, false
	}
	if code := strings.Join(strings.Fields(f.query), ""); deviceCode.MatchString(code) {
		f.query = code
	}
	return f, true
}

type adminTotals struct {
	Users, Devices, OnlineUsers, OnlineDevices, Grants int
	Pending, Approved, P2P, TURN                       int
	Sent, Received                                     json.Number
}

// Paused receivers may still send heartbeats. Check the same Redis keys as the
// connection endpoint, independently of pagination and of the search term.
func (a *app) adminPresence(ctx context.Context) ([]string, int, error) {
	rows, err := a.db.Query(ctx, `SELECT d.id::text,coalesce(d.owner_id::text,'')
		FROM devices d JOIN device_credentials c ON c.device_id=d.id
		LEFT JOIN users u ON u.id=d.owner_id
		WHERE d.enabled AND coalesce(u.enabled,true) AND d.last_seen IS NOT NULL`)
	if err != nil {
		return nil, 0, err
	}
	defer rows.Close()
	const batch = 512
	online := []string{}
	accounts := map[string]bool{}
	for {
		keys, owners := make([]string, 0, batch), make([]string, 0, batch)
		for len(keys) < batch && rows.Next() {
			var id, owner string
			if err = rows.Scan(&id, &owner); err != nil {
				return nil, 0, err
			}
			keys = append(keys, "rx:online:"+id)
			owners = append(owners, owner)
		}
		if rows.Err() != nil {
			return nil, 0, rows.Err()
		}
		if len(keys) == 0 {
			break
		}
		values, err := a.cache.MGet(ctx, keys...).Result()
		if err != nil {
			return nil, 0, err
		}
		for i, value := range values {
			if value != nil {
				online = append(online, strings.TrimPrefix(keys[i], "rx:online:"))
				if owners[i] != "" {
					accounts[owners[i]] = true
				}
			}
		}
		if len(keys) < batch {
			break
		}
	}
	return online, len(accounts), nil
}

// rxlink reports every two seconds. A stale sample remains useful in history,
// but an approval alone cannot establish whether a direct or relay path is live.
const totalsSQL = `WITH active AS (
	SELECT c.state,s.measured_at>now()-interval '10 seconds' AS fresh,
	       s.local_type='relay' OR s.remote_type='relay' AS relay
	FROM connection_sessions c LEFT JOIN connection_statistics s ON s.session_id=c.id
	WHERE c.state IN ('pending','approved') AND c.expires_at>now()
) SELECT (SELECT count(*) FROM users),(SELECT count(*) FROM devices),(SELECT count(*) FROM device_authorizations),
	count(*) FILTER (WHERE state='pending'),count(*) FILTER (WHERE state='approved'),
	count(*) FILTER (WHERE state='approved' AND fresh AND NOT relay),
	count(*) FILTER (WHERE state='approved' AND fresh AND relay),
	(SELECT coalesce(sum(sent),0)::text FROM connection_statistics),
	(SELECT coalesce(sum(received),0)::text FROM connection_statistics)
	FROM active`

func (a *app) adminSnapshot(w http.ResponseWriter, r *http.Request, p userPrincipal) {
	f, ok := parseAdminFilter(r.URL.Query())
	if !ok {
		fail(w, 400, "invalid_filter")
		return
	}
	ctx := r.Context()
	online, users, err := a.adminPresence(ctx)
	if err != nil {
		internal(w, err)
		return
	}
	t := adminTotals{OnlineUsers: users, OnlineDevices: len(online)}
	var sent, received string
	err = a.db.QueryRow(ctx, totalsSQL).Scan(&t.Users, &t.Devices, &t.Grants, &t.Pending, &t.Approved, &t.P2P, &t.TURN, &sent, &received)
	if err != nil {
		internal(w, err)
		return
	}
	t.Sent, t.Received = json.Number(sent), json.Number(received)
	result := map[string]any{"totals": t}
	for name, list := range adminLists {
		if f.section != "" && name != f.section {
			continue
		}
		size := f.size
		if f.section == "" {
			size = list.legacyLimit
		}
		// Count and fetch against a single database snapshot, even past the last page.
		sql := `WITH entries AS NOT MATERIALIZED (` + list.query + `),
			matched AS NOT MATERIALIZED (SELECT * FROM entries WHERE @term::text=''
				OR strpos(lower(concat_ws(' ',` + list.fields + `)),lower(@term))>0),
			page AS (SELECT * FROM matched ORDER BY ` + list.order + ` LIMIT @size OFFSET @offset)
			SELECT coalesce(jsonb_agg(to_jsonb(page)), '[]'::jsonb),(SELECT count(*) FROM matched) FROM page`
		args := pgx.NamedArgs{"term": f.query, "state": f.state, "owner": p.ID, "online": online, "size": size, "offset": (f.page - 1) * size}
		var data json.RawMessage
		var total int
		if err = a.db.QueryRow(ctx, sql, args).Scan(&data, &total); err != nil {
			internal(w, err)
			return
		}
		result[name] = data
		if f.section != "" {
			result["total"], result["page"], result["page_size"] = total, f.page, size
		}
	}
	reply(w, 200, result)
}
