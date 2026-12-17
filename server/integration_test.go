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
	stats := map[string]any{"local": "relay", "remote": "prflx", "packets": 20, "lost": 1, "kbps": 342}
	call("POST", path+"/statistics", sourceKey, stats, 403)
	call("POST", path+"/statistics", intruderKey, stats, 403)
	call("POST", path+"/statistics", targetKey, stats, 204)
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
	call("DELETE", "/devices/"+target, hostAccess, nil, 204)
	call("POST", "/devices/self/heartbeat", targetKey, nil, 401)
}
