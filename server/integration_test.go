package main

import (
	"bytes"
	"context"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"io"
	"net/http"
	"net/http/httptest"
	"os"
	"strings"
	"testing"
	"time"

	"github.com/coder/websocket"
	"github.com/jackc/pgx/v5"
	"github.com/jackc/pgx/v5/pgxpool"
	"github.com/redis/go-redis/v9"
)

func TestPasswordAndToken(t *testing.T) {
	password := "correct horse battery staple"
	hash := passwordHash(password)
	if hash == passwordHash(password) || !passwordMatches(hash, password) || passwordMatches(hash, password+"!") || passwordMatches("broken", password) {
		t.Fatal("Argon2id validation failed")
	}
	if !tokenValid(token()) || tokenValid("invalid") {
		t.Fatal("credential validation failed")
	}
}

func TestControlPlane(t *testing.T) {
	database, cacheURL := os.Getenv("REMOTEX_TEST_DATABASE_URL"), os.Getenv("REMOTEX_TEST_REDIS_URL")
	if database == "" || cacheURL == "" {
		t.Skip("set REMOTEX_TEST_DATABASE_URL and REMOTEX_TEST_REDIS_URL")
	}
	ctx, cancel := context.WithTimeout(context.Background(), 45*time.Second)
	defer cancel()
	ctl, err := pgxpool.New(ctx, database)
	if err != nil {
		t.Fatal(err)
	}
	defer ctl.Close()
	schema := "rx_" + strings.ReplaceAll(time.Now().UTC().Format("150405.000000000"), ".", "")
	quoted := pgx.Identifier{schema}.Sanitize()
	if _, err = ctl.Exec(ctx, "CREATE SCHEMA "+quoted); err != nil {
		t.Fatal(err)
	}
	defer func() { _, _ = ctl.Exec(context.Background(), "DROP SCHEMA "+quoted+" CASCADE") }()
	config, err := pgxpool.ParseConfig(database)
	if err != nil {
		t.Fatal(err)
	}
	config.ConnConfig.RuntimeParams["search_path"] = schema
	db, err := pgxpool.NewWithConfig(ctx, config)
	if err != nil {
		t.Fatal(err)
	}
	defer db.Close()
	if err = migrate(ctx, db); err != nil {
		t.Fatal(err)
	}
	if err = migrate(ctx, db); err != nil {
		t.Fatal(err)
	}
	redisOptions, err := redis.ParseURL(cacheURL)
	if err != nil {
		t.Fatal(err)
	}
	cache := redis.NewClient(redisOptions)
	defer cache.Close()
	server := httptest.NewServer((&app{db: db, cache: cache, signup: true}).routes())
	defer server.Close()
	ip := "2001:db8::" + schema[len(schema)-4:]
	controllerAccess := ""
	call := func(method, path, key string, body any, status int) []byte {
		t.Helper()
		data, err := json.Marshal(body)
		if err != nil {
			t.Fatal(err)
		}
		req, err := http.NewRequestWithContext(ctx, method, server.URL+"/api"+path, bytes.NewReader(data))
		if err != nil {
			t.Fatal(err)
		}
		req.Header.Set("Authorization", "Bearer "+key)
		if path == "/connections" && controllerAccess != "" {
			req.Header.Set("X-RemoteX-Access", controllerAccess)
		}
		req.Header.Set("X-RemoteX-Client-IP", ip)
		res, err := server.Client().Do(req)
		if err != nil {
			t.Fatal(err)
		}
		defer res.Body.Close()
		result, err := io.ReadAll(res.Body)
		if err != nil {
			t.Fatal(err)
		}
		if res.StatusCode != status {
			t.Fatalf("%s %s: got %d want %d: %s", method, path, res.StatusCode, status, result)
		}
		return result
	}
	body := func(data []byte) map[string]any {
		t.Helper()
		var result map[string]any
		if err := json.Unmarshal(data, &result); err != nil {
			t.Fatal(err)
		}
		return result
	}
	call("GET", "/health", "", nil, 200)
	password := "a strong temporary test password"
	viewerEmail := schema + "-viewer@example.test"
	hostEmail := schema + "-host@example.test"
	adminEmail := schema + "-admin@example.test"
	if err = createUser(ctx, db, adminEmail, password, "admin"); err != nil {
		t.Fatal(err)
	}
	call("POST", "/auth/register", "", accountInput{Email: viewerEmail, Password: password}, 201)
	call("POST", "/auth/register", "", accountInput{Email: hostEmail, Password: password}, 201)
	call("POST", "/auth/login", "", accountInput{Email: viewerEmail, Password: "incorrect"}, 401)
	login := func(email string) map[string]any {
		return body(call("POST", "/auth/login", "", accountInput{Email: email, Password: password}, 200))
	}
	viewer, host, admin := login(viewerEmail), login(hostEmail), login(adminEmail)
	viewerAccess, hostAccess, adminAccess := viewer["access_token"].(string), host["access_token"].(string), admin["access_token"].(string)
	call("GET", "/admin/snapshot", viewerAccess, nil, 403)
	enroll := func(access, name string) (string, string) {
		d := body(call("POST", "/devices", access, map[string]string{"name": name, "os": "Windows", "version": "0.1.0"}, 201))
		return d["id"].(string), d["credential"].(string)
	}
	source, sourceKey := enroll(viewerAccess, "Viewer")
	target, targetKey := enroll(hostAccess, "Host")
	intruder, intruderKey := enroll(viewerAccess, "Untrusted device")
	defer cache.Del(context.Background(), "rx:online:"+source, "rx:online:"+target, "rx:online:"+intruder)
	call("POST", "/devices/self/heartbeat", viewerAccess, nil, 401)
	call("POST", "/devices/self/heartbeat", sourceKey, nil, 200)
	call("POST", "/devices/self/heartbeat", targetKey, nil, 200)
	before := call("GET", "/devices?source="+source, viewerAccess, nil, 200)
	if bytes.Contains(before, []byte(target)) {
		t.Fatal("other account's device leaked")
	}
	grantPath := "/devices/" + target + "/grants/" + source
	call("PUT", grantPath, viewerAccess, nil, 404)
	request := map[string]string{"target": target}
	call("POST", "/connections", sourceKey, request, 401)
	controllerAccess = hostAccess
	call("POST", "/connections", sourceKey, request, 401)
	controllerAccess = viewerAccess
	call("POST", "/connections", sourceKey, request, 403)
	call("PUT", grantPath, hostAccess, nil, 204)
	settingsPath := "/admin/settings"
	call("GET", settingsPath, viewerAccess, nil, 403)
	initial := body(call("GET", settingsPath, adminAccess, nil, 200))
	if initial["allow_registration"] != true || initial["registration"] != true || initial["connections"] != true {
		t.Fatalf("unexpected initial access policy: %v", initial)
	}
	delete(initial, "allow_registration")
	paused := map[string]any{"registration": false, "connections": false, "minutes": 5, "limit": 1, "revision": initial["revision"]}
	call("PUT", settingsPath, viewerAccess, paused, 403)
	call("PUT", settingsPath, adminAccess, paused, 204)
	if body(call("PUT", settingsPath, adminAccess, initial, 409))["error"] != "settings_changed" {
		t.Fatal("stale policy write was not rejected")
	}
	updated := body(call("GET", settingsPath, adminAccess, nil, 200))
	if updated["revision"] == initial["revision"] || updated["registration"] != false || updated["connections"] != false || updated["minutes"] != float64(5) || updated["limit"] != float64(1) {
		t.Fatalf("incorrect persisted access policy: %v", updated)
	}
	if body(call("POST", "/auth/register", "", accountInput{Email: schema + "-blocked@example.test", Password: password}, 403))["error"] != "registration_closed" {
		t.Fatal("closed registration did not enforce the access policy")
	}
	if body(call("POST", "/connections", sourceKey, request, 409))["error"] != "connections_paused" {
		t.Fatal("connection pause did not enforce the access policy")
	}
	initial["revision"] = updated["revision"]
	call("PUT", settingsPath, adminAccess, initial, 204)
	restored := body(call("GET", settingsPath, adminAccess, nil, 200))
	for _, key := range []string{"registration", "connections", "minutes", "limit"} {
		if restored[key] != initial[key] {
			t.Fatalf("policy %s was not restored: %v", key, restored)
		}
	}
	list := call("GET", "/devices?source="+source, viewerAccess, nil, 200)
	if !bytes.Contains(list, []byte(target)) || !bytes.Contains(list, []byte("\"online\":true")) {
		t.Fatalf("missing granted online device: %s", list)
	}
	headers := http.Header{"Authorization": []string{"Bearer " + targetKey}}
	ws, _, err := websocket.Dial(ctx, "ws"+strings.TrimPrefix(server.URL, "http")+"/api/devices/self/watch", &websocket.DialOptions{HTTPHeader: headers})
	if err != nil {
		t.Fatal(err)
	}
	defer ws.CloseNow()
	if _, _, err = ws.Read(ctx); err != nil {
		t.Fatal(err)
	}
	conn := body(call("POST", "/connections", sourceKey, request, 201))["id"].(string)
	if _, data, err := ws.Read(ctx); err != nil || !bytes.Contains(data, []byte(conn)) {
		t.Fatalf("missing WebSocket notification: %s %v", data, err)
	}
	path := "/connections/" + conn
	call("POST", path+"/signals", sourceKey, map[string]string{"type": "offer", "value": "test candidate data"}, 403)
	call("PATCH", path, sourceKey, map[string]string{"state": "approved"}, 409)
	call("PATCH", path, targetKey, map[string]string{"state": "approved"}, 204)
	stats := map[string]any{"local": "relay", "remote": "prflx", "packets": 20, "lost": 1, "kbps": 342, "sent": 2100, "received": 80}
	call("POST", path+"/statistics", sourceKey, stats, 403)
	call("POST", path+"/statistics", intruderKey, stats, 403)
	call("POST", path+"/statistics", targetKey, stats, 204)
	// Saving the current role must preserve both the login and its live session.
	call("POST", "/admin/users/"+viewer["user_id"].(string)+"/role", adminAccess, map[string]string{"role": "user"}, 204)
	call("GET", "/auth/sessions", viewerAccess, nil, 200)
	snapshot := func(query string) map[string]any {
		t.Helper()
		return body(call("GET", "/admin/snapshot?"+query, adminAccess, nil, 200))
	}
	call("GET", "/admin/snapshot?section=connections&state=live", viewerAccess, nil, 403)
	call("GET", "/admin/snapshot?section=users&page=0", adminAccess, nil, 400)
	result := snapshot("section=connections&state=live&q=" + viewerEmail)
	row := result["connections"].([]any)[0].(map[string]any)
	if result["total"] != float64(1) || row["id"] != conn || row["target_name"] != "Host" || row["source_account"] != viewerEmail {
		t.Fatalf("wrong connection metadata: %v", result)
	}
	totals := result["totals"].(map[string]any)
	for field, want := range map[string]int{"Users": 3, "Devices": 3, "Grants": 1, "OnlineDevices": 2, "OnlineUsers": 2, "TURN": 1, "P2P": 0, "Approved": 1, "Sent": 2100, "Received": 80} {
		if totals[field] != float64(want) {
			t.Fatalf("unexpected %s: %v", field, totals)
		}
	}
	stats["local"] = "host"
	call("POST", path+"/statistics", targetKey, stats, 204)
	result = snapshot("section=grants&q=host")
	totals = result["totals"].(map[string]any)
	if result["total"] != float64(1) || totals["P2P"] != float64(1) || totals["TURN"] != float64(0) || totals["Sent"] != float64(2100) {
		t.Fatalf("wrong grant or updated path totals: %v", result)
	}
	if _, err = db.Exec(ctx, "UPDATE connection_statistics SET measured_at=now()-interval '1 minute' WHERE session_id=$1", conn); err != nil {
		t.Fatal(err)
	}
	result = snapshot("section=audit&q=" + hostEmail)
	if result["total"] == float64(0) || result["totals"].(map[string]any)["P2P"] != float64(0) {
		t.Fatalf("stale report counted as live or audit actor missing: %v", result)
	}
	result = snapshot("section=users&page=2&page_size=2")
	if len(result["users"].([]any)) != 1 || result["page"] != float64(2) || result["total"] != float64(3) || result["devices"] != nil {
		t.Fatalf("wrong second page: %v", result)
	}
	result = snapshot("section=users&page=3&page_size=2")
	if len(result["users"].([]any)) != 0 || result["total"] != float64(3) {
		t.Fatalf("wrong empty page: %v", result)
	}
	if snapshot("section=users&q=%25")["total"] != float64(0) {
		t.Fatal("search treated a percent sign as a wildcard")
	}
	call("GET", path+"/link", targetKey, nil, 200)
	call("GET", path+"/link", intruderKey, nil, 403)
	call("POST", path+"/signals", sourceKey, map[string]string{"type": "offer", "value": "test candidate data"}, 204)
	incoming := call("GET", path+"/signals", targetKey, nil, 200)
	if !bytes.Contains(incoming, []byte("test candidate data")) {
		t.Fatal("approved signal was not delivered")
	}
	call("GET", path+"/signals", intruderKey, nil, 403)
	files := path + "/files"
	payload := bytes.Repeat([]byte("remotex"), 160000)
	call("POST", files, intruderKey, map[string]any{"name": "notes.bin", "size": len(payload)}, 403)
	task := body(call("POST", files, sourceKey, map[string]any{"name": "notes.bin", "size": len(payload)}, 201))["id"].(string)
	file := files + "/" + task
	raw := func(method, url, credential string, data []byte, expected int) []byte {
		t.Helper()
		req, err := http.NewRequestWithContext(ctx, method, server.URL+"/api"+url, bytes.NewReader(data))
		if err != nil {
			t.Fatal(err)
		}
		req.Header.Set("Authorization", "Bearer "+credential)
		hash := sha256.Sum256(data)
		req.Header.Set("X-Chunk-SHA256", hex.EncodeToString(hash[:]))
		res, err := server.Client().Do(req)
		if err != nil {
			t.Fatal(err)
		}
		defer res.Body.Close()
		result, err := io.ReadAll(res.Body)
		if err != nil || res.StatusCode != expected {
			t.Fatalf("%s %s: got %d want %d: %s %v", method, url, res.StatusCode, expected, result, err)
		}
		if method == "GET" && expected == 200 {
			remoteHash := sha256.Sum256(result)
			if res.Header.Get("X-Chunk-SHA256") != hex.EncodeToString(remoteHash[:]) {
				t.Fatal("download checksum differed")
			}
		}
		return result
	}
	chunk0, chunk1 := file+"/chunks/0", file+"/chunks/1"
	raw("PUT", chunk0, targetKey, payload[:chunkSize], 403)
	raw("PUT", chunk0, sourceKey, payload[:chunkSize], 204)
	raw("PUT", chunk0, sourceKey, payload[:chunkSize], 204)
	raw("PUT", chunk0, sourceKey, bytes.Repeat([]byte{1}, chunkSize), 409)
	progress := body(call("GET", file, sourceKey, nil, 200))
	if len(progress["chunk_hashes"].(map[string]any)) != 1 {
		t.Fatal("resume cursor lost")
	}
	raw("GET", chunk0, targetKey, nil, 409)
	raw("PUT", chunk1, sourceKey, payload[chunkSize:], 204)
	first := raw("GET", chunk0, targetKey, nil, 200)
	second := raw("GET", chunk1, targetKey, nil, 200)
	if !bytes.Equal(append(first, second...), payload) {
		t.Fatal("download bytes changed")
	}
	raw("GET", chunk0, intruderKey, nil, 403)
	call("DELETE", file, sourceKey, nil, 204)
	raw("GET", chunk0, targetKey, nil, 409)
	call("DELETE", grantPath, hostAccess, nil, 204)
	call("GET", path+"/signals", targetKey, nil, 403)
	if state := call("GET", "/devices/self/events", targetKey, nil, 200); !bytes.Contains(state, []byte("\"state\":\"ended\"")) {
		t.Fatalf("revocation did not end request: %s", state)
	}
	if snap := call("GET", "/admin/snapshot", adminAccess, nil, 200); !bytes.Contains(snap, []byte("device.authorization.revoked")) {
		t.Fatal("missing real audit event")
	}
	renewBody := map[string]string{"refresh_token": viewer["refresh_token"].(string)}
	renewal := body(call("POST", "/auth/refresh", "", renewBody, 200))
	next := renewal["access_token"].(string)
	call("GET", "/devices", viewerAccess, nil, 401)
	call("GET", "/devices", next, nil, 200)
	call("POST", "/auth/refresh", "", renewBody, 401)
	call("GET", "/devices", next, nil, 401)
	// The web UI is not an authority to create trust on someone else's PC.
	call("POST", "/devices/"+target+"/launch", viewerAccess, nil, 401)
	call("POST", "/devices/"+target+"/launch", adminAccess, nil, 403)
	call("PUT", "/devices/self/trust/"+source, adminAccess, nil, 401)
	trust := body(call("PUT", "/devices/self/trust/"+source, targetKey, nil, 200))["trust_id"].(string)
	currentViewer := login(viewerEmail)["access_token"].(string)
	controllerAccess = currentViewer
	ticket := body(call("POST", "/devices/"+target+"/launch", currentViewer, nil, 201))
	call("POST", "/devices/self/launch", intruderKey, ticket, 403)
	ticket = body(call("POST", "/devices/"+target+"/launch", currentViewer, nil, 201))
	call("POST", "/devices/self/launch", sourceKey, ticket, 200)
	call("POST", "/devices/self/launch", sourceKey, ticket, 410)
	session := body(call("POST", "/connections", sourceKey, request, 201))["id"].(string)
	if !bytes.Contains(call("GET", "/devices/self/events", targetKey, nil, 200), []byte(trust)) || bytes.Contains(call("GET", "/devices/self/events", sourceKey, nil, 200), []byte(trust)) {
		t.Fatal("trust marker visible to wrong party")
	}
	call("PATCH", "/connections/"+session, targetKey, map[string]string{"state": "approved", "trust_id": source}, 403)
	call("PATCH", "/connections/"+session, targetKey, map[string]string{"state": "approved", "trust_id": trust}, 204)
	if body(call("GET", "/connections/"+session+"/link", targetKey, nil, 200))["trusted_host"] != true ||
		body(call("GET", "/connections/"+session+"/link", sourceKey, nil, 200))["trusted_host"] != false {
		t.Fatal("secure desktop authority must belong to the trusted host only")
	}
	call("DELETE", grantPath, adminAccess, nil, 204)
	call("GET", "/connections/"+session+"/link", targetKey, nil, 403)
	call("PATCH", "/admin/devices/"+target, adminAccess, map[string]string{"name": "New host"}, 204)
	call("PATCH", "/admin/devices/"+target, adminAccess, map[string]bool{"enabled": false}, 204)
	call("POST", "/devices/self/heartbeat", targetKey, nil, 401)
	guest := body(call("POST", "/receivers", "", map[string]string{"name": "No login", "os": "Windows"}, 201))
	guestKey := guest["credential"].(string)
	guestID := guest["id"].(string)
	defer cache.Del(context.Background(), "rx:online:"+guestID)
	heartbeat := body(call("POST", "/devices/self/heartbeat", guestKey, nil, 200))
	code := heartbeat["code"].(string)
	if !deviceCode.MatchString(code) {
		t.Fatal("invalid code")
	}
	byCode := map[string]string{"code": code}
	call("POST", "/connections", guestKey, request, 401)
	call("GET", "/devices", guestKey, nil, 401)
	if bytes.Contains(call("GET", "/devices?source="+source, currentViewer, nil, 200), []byte(guestID)) {
		t.Fatal("guest leaked")
	}
	invite := func() string {
		return "/connections/" + body(call("POST", "/connections", sourceKey, byCode, 201))["id"].(string)
	}
	one := invite()
	call("GET", one+"/link", sourceKey, nil, 403)
	call("PATCH", one, sourceKey, map[string]string{"state": "approved"}, 409)
	call("PATCH", one, guestKey, map[string]string{"state": "denied"}, 204)
	one = invite()
	call("PATCH", one, guestKey, map[string]string{"state": "approved"}, 204)
	call("GET", one+"/link", guestKey, nil, 200)
	call("PATCH", one, guestKey, map[string]string{"state": "ended"}, 204)
	call("POST", "/connections", sourceKey, map[string]string{"target": guestID}, 403)
	call("PUT", "/devices/self/trust/"+source, guestKey, nil, 200)
	if !bytes.Contains(call("GET", "/devices?source="+source, currentViewer, nil, 200), []byte(guestID)) {
		t.Fatal("trusted guest missing")
	}
	one = invite()
	call("PATCH", one, guestKey, map[string]string{"state": "approved"}, 204)
	if body(call("GET", one+"/link", guestKey, nil, 200))["trusted_host"] != false {
		t.Fatal("manual approval must not enable secure desktop")
	}
	call("DELETE", "/devices/self/trust/"+source, guestKey, nil, 204)
	call("GET", one+"/link", guestKey, nil, 403)
	one = invite()
	call("POST", "/auth/logout", currentViewer, nil, 204)
	call("PATCH", one, guestKey, map[string]string{"state": "approved"}, 409)
	call("POST", "/connections", sourceKey, byCode, 401)
	currentViewer = login(viewerEmail)["access_token"].(string)
	claim := map[string]string{"name": "Host", "receiver": guestKey}
	for i := 0; i < 2; i++ {
		if body(call("POST", "/devices", hostAccess, claim, 201))["id"] != guestID {
			t.Fatal("identity changed")
		}
	}
	call("POST", "/devices", adminAccess, claim, 409)
	call("POST", "/devices/self/pause", guestKey, nil, 204)
	if cache.Exists(ctx, "rx:online:"+guestID).Val() != 0 {
		t.Fatal("pause ineffective")
	}
	call("PATCH", "/admin/devices/"+target, adminAccess, map[string]bool{"enabled": true}, 204)
	call("POST", "/devices/self/heartbeat", targetKey, nil, 200)
	name := "860123456"
	input := map[string]string{"email": name, "password": password, "role": "user"}
	call("POST", "/admin/users", currentViewer, input, 403)
	call("POST", "/admin/users", adminAccess, input, 201)
	call("POST", "/admin/users", adminAccess, input, 409)
	newUser := login(name)
	userPath := "/admin/users/" + newUser["user_id"].(string)
	call("POST", userPath+"/role", adminAccess, map[string]string{"role": "admin"}, 204)
	call("GET", "/admin/snapshot", newUser["access_token"].(string), nil, 401)
	other := login(name)["access_token"].(string)
	call("GET", "/admin/snapshot", other, nil, 200)
	call("PATCH", userPath, other, map[string]bool{"enabled": false}, 400)
	call("POST", userPath+"/role", adminAccess, map[string]string{"role": "user"}, 204)
	call("POST", userPath+"/password", adminAccess, map[string]string{"password": password + "more"}, 204)
	call("POST", "/auth/login", "", accountInput{Email: name, Password: password}, 401)
	newAccess := body(call("POST", "/auth/login", "", accountInput{Email: name, Password: password + "more"}, 200))["access_token"].(string)
	call("GET", "/auth/sessions", newAccess, nil, 200)
	call("POST", userPath+"/logout", adminAccess, nil, 204)
	call("GET", "/auth/sessions", newAccess, nil, 401)
	// Populate beyond the compatibility snapshot limit. The original live
	// receivers must still be searchable, counted and launchable by their grantee.
	adminSource, adminSourceKey := enroll(adminAccess, "Admin viewer")
	call("PUT", "/devices/"+target+"/grants/"+adminSource, hostAccess, nil, 204)
	_, err = db.Exec(ctx, `WITH created AS (
		INSERT INTO devices(name,os,version,last_seen)
		SELECT '分页设备-'||n,'Windows','test',now() FROM generate_series(1,520) n RETURNING id
	) INSERT INTO device_credentials(device_id,secret_hash) SELECT id,convert_to(id::text,'UTF8') FROM created`)
	if err != nil {
		t.Fatal(err)
	}
	result = snapshot("section=devices&q=" + target)
	row = result["devices"].([]any)[0].(map[string]any)
	totals = result["totals"].(map[string]any)
	if row["online"] != true || row["can_launch"] != true || totals["OnlineDevices"] != float64(2) || totals["Devices"] != float64(525) {
		t.Fatalf("incorrect device outside legacy page: %v", result)
	}
	result = snapshot("section=devices&q=分页设备&page=6&page_size=100")
	if result["total"] != float64(520) || len(result["devices"].([]any)) != 20 {
		t.Fatal("failed to search and page by device name")
	}
	legacy := body(call("GET", "/admin/snapshot", adminAccess, nil, 200))
	if len(legacy["devices"].([]any)) != 500 || legacy["users"] == nil || legacy["grants"] == nil || legacy["audit"] == nil || legacy["connections"] == nil {
		t.Fatal("legacy snapshot changed")
	}
	t.Run("retry interrupted pair", func(t *testing.T) {
		controllerAccess = adminAccess
		call("POST", "/devices/self/heartbeat", targetKey, nil, 200)
		trust := body(call("PUT", "/devices/self/trust/"+adminSource, targetKey, nil, 200))["trust_id"].(string)
		retry := func(status int) string {
			t.Helper()
			result := body(call("POST", "/connections", adminSourceKey, request, status))
			if status == 409 {
				if result["error"] != "request_already_open" {
					t.Fatalf("unexpected retry denial: %v", result)
				}
				return ""
			}
			if result["state"] != "pending" {
				t.Fatalf("reused approval: %v", result)
			}
			return result["id"].(string)
		}
		old := retry(201)
		retry(409)
		call("PATCH", "/connections/"+old, targetKey, map[string]string{"state": "approved", "trust_id": trust}, 204)
		// An old request timestamp alone cannot prove when the target approved it.
		if _, err := db.Exec(ctx, "UPDATE connection_sessions SET created_at=now()-interval '4 minutes' WHERE id=$1", old); err != nil {
			t.Fatal(err)
		}
		retry(409)
		if _, err := db.Exec(ctx, "UPDATE audit_logs SET created_at=now()-interval '3 minutes' WHERE subject=$1 AND event='connection.trusted'", old); err != nil {
			t.Fatal(err)
		}
		replacement := retry(201)
		if old == replacement {
			t.Fatal("retry reused old session ID")
		}
		call("GET", "/connections/"+old+"/link", targetKey, nil, 403)
		call("GET", "/connections/"+replacement+"/link", targetKey, nil, 403)
		call("PATCH", "/connections/"+replacement, targetKey, map[string]string{"state": "approved"}, 204)
		if body(call("GET", "/connections/"+replacement+"/link", targetKey, nil, 200))["trusted_host"] != false {
			t.Fatal("manual reapproval inherited secure desktop access")
		}
		// A fresh sample overrides an old approval. A stale sample permits
		// only one of two simultaneous requests to replace the old session.
		if _, err := db.Exec(ctx, "UPDATE audit_logs SET created_at=now()-interval '3 minutes' WHERE subject=$1 AND event='connection.approved'", replacement); err != nil {
			t.Fatal(err)
		}
		call("POST", "/connections/"+replacement+"/statistics", targetKey, stats, 204)
		retry(409)
		if _, err := db.Exec(ctx, "UPDATE connection_statistics SET measured_at=now()-interval '31 seconds' WHERE session_id=$1", replacement); err != nil {
			t.Fatal(err)
		}
		call("POST", "/connections", intruderKey, request, 401)
		call("GET", "/connections/"+replacement+"/link", targetKey, nil, 200)
		start := make(chan struct{})
		responses := make(chan *httptest.ResponseRecorder, 2)
		payload, err := json.Marshal(request)
		if err != nil {
			t.Fatal(err)
		}
		for range 2 {
			go func() {
				req := httptest.NewRequestWithContext(ctx, "POST", "/api/connections", bytes.NewReader(payload))
				req.Header.Set("Authorization", "Bearer "+adminSourceKey)
				req.Header.Set("X-RemoteX-Access", adminAccess)
				rec := httptest.NewRecorder()
				<-start
				server.Config.Handler.ServeHTTP(rec, req)
				responses <- rec
			}()
		}
		close(start)
		var pending string
		for range 2 {
			res := <-responses
			result := body(res.Body.Bytes())
			switch {
			case res.Code == 201 && result["state"] == "pending" && pending == "":
				pending = result["id"].(string)
			case res.Code == 409 && result["error"] == "request_already_open":
			default:
				t.Fatalf("unexpected concurrent retry response: %d %v", res.Code, result)
			}
		}
		if pending == "" || pending == replacement {
			t.Fatal("expected exactly one new invitation")
		}
		call("GET", "/connections/"+replacement+"/link", targetKey, nil, 403)
		call("GET", "/connections/"+pending+"/link", adminSourceKey, nil, 403)
		var ended int
		err = db.QueryRow(ctx, `SELECT count(*) FROM audit_logs l JOIN connection_sessions c ON c.id::text=l.subject
			WHERE c.id IN ($1,$2) AND c.state='ended' AND c.ended_at IS NOT NULL AND c.approved_trust_id IS NULL
			AND l.event='connection.stale_ended' AND l.user_id=$3`, old, replacement, admin["user_id"]).Scan(&ended)
		if err != nil || ended != 2 {
			t.Fatalf("expected two stale-session audits, got %d: %v", ended, err)
		}
	})
	call("DELETE", "/devices/"+target, hostAccess, nil, 204)
	call("POST", "/devices/self/heartbeat", targetKey, nil, 401)
}
