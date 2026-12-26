package main

import (
	"context"
	"crypto/rand"
	"crypto/sha256"
	"crypto/subtle"
	"encoding/base64"
	"encoding/hex"
	"errors"
	"net/http"
	"regexp"
	"strings"

	"github.com/jackc/pgx/v5"
	"github.com/jackc/pgx/v5/pgxpool"
	"github.com/redis/go-redis/v9"
	"golang.org/x/crypto/argon2"
)

var emailPattern = regexp.MustCompile("^[a-z0-9][a-z0-9.!_%+-]*@[a-z0-9][a-z0-9.-]*[.][a-z]{2,}$")
var namePattern = regexp.MustCompile("^[a-z0-9][a-z0-9_.-]{2,63}$")

func loginName(value string) bool {
	return len(value) <= 254 && (namePattern.MatchString(value) || emailPattern.MatchString(value))
}

var uuidPattern = regexp.MustCompile("^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$")
var errCredentials = errors.New("invalid email or password length")
var errExists = errors.New("account already exists")
var dummyHash = passwordHash("constant dummy password for timing")

func normalizeEmail(value string) string { return strings.ToLower(strings.TrimSpace(value)) }
func validPassword(password string) bool { return len(password) >= 12 && len(password) <= 128 }
func digest(s string) []byte             { sum := sha256.Sum256([]byte(s)); return sum[:] }
func randomBytes(size int) []byte {
	b := make([]byte, size)
	if _, err := rand.Read(b); err != nil {
		panic(err)
	}
	return b
}
func token() string { return base64.RawURLEncoding.EncodeToString(randomBytes(32)) }
func tokenValid(s string) bool {
	b, err := base64.RawURLEncoding.Strict().DecodeString(s)
	return err == nil && len(b) == 32 && len(s) == 43
}
func passwordHash(password string) string {
	salt := randomBytes(16)
	return hex.EncodeToString(salt) + ":" + hex.EncodeToString(argon2.IDKey([]byte(password), salt, 3, 64*1024, 1, 32))
}
func passwordMatches(encoded, password string) bool {
	saltHex, hashHex, ok := strings.Cut(encoded, ":")
	salt, e1 := hex.DecodeString(saltHex)
	hash, e2 := hex.DecodeString(hashHex)
	if !ok || e1 != nil || e2 != nil || len(salt) != 16 || len(hash) != 32 {
		return false
	}
	return subtle.ConstantTimeCompare(hash, argon2.IDKey([]byte(password), salt, 3, 64*1024, 1, 32)) == 1
}

func createUser(ctx context.Context, db *pgxpool.Pool, email, password, role string) error {
	if !loginName(email) || !validPassword(password) {
		return errCredentials
	}
	hash := passwordHash(password)
	tx, err := db.Begin(ctx)
	if err != nil {
		return err
	}
	defer tx.Rollback(ctx)
	if err = insertAccount(ctx, tx, email, hash, role, ""); err != nil {
		return err
	}
	return tx.Commit(ctx)
}

func insertAccount(ctx context.Context, tx pgx.Tx, email, hash, role, actor string) error {
	var id string
	err := tx.QueryRow(ctx, "INSERT INTO users(email,password_hash) VALUES($1,$2) ON CONFLICT DO NOTHING RETURNING id::text", email, hash).Scan(&id)
	if absent(err) {
		return errExists
	}
	if err != nil {
		return err
	}
	if _, err = tx.Exec(ctx, "INSERT INTO user_roles(user_id,role) VALUES($1,$2)", id, role); err != nil {
		return err
	}
	author, subject := id, role
	if actor != "" {
		author, subject = actor, id+"/"+role
	}
	return audit(ctx, tx, author, "account.created", subject)
}

type userPrincipal struct {
	ID, Session, Email string
	Admin              bool
}
type userHandler func(http.ResponseWriter, *http.Request, userPrincipal)

func bearer(r *http.Request) string {
	value, ok := strings.CutPrefix(r.Header.Get("Authorization"), "Bearer ")
	if !ok || !tokenValid(value) {
		return ""
	}
	return value
}
func (a *app) user(next userHandler) http.HandlerFunc {
	return func(w http.ResponseWriter, r *http.Request) {
		var p userPrincipal
		raw := bearer(r)
		if raw == "" {
			fail(w, 401, "authentication_required")
			return
		}
		err := a.db.QueryRow(r.Context(),
			"SELECT u.id::text,s.id::text,u.email,EXISTS(SELECT 1 FROM user_roles WHERE user_id=u.id AND role='admin') "+
				"FROM user_sessions s JOIN users u ON u.id=s.user_id "+
				"WHERE s.access_hash=$1 AND access_until>now() AND revoked_at IS NULL AND u.enabled", digest(raw)).Scan(&p.ID, &p.Session, &p.Email, &p.Admin)
		if absent(err) {
			fail(w, 401, "authentication_required")
			return
		}
		if err != nil {
			internal(w, err)
			return
		}
		next(w, r, p)
	}
}
func (a *app) admin(next userHandler) http.HandlerFunc {
	return a.user(func(w http.ResponseWriter, r *http.Request, p userPrincipal) {
		if !p.Admin {
			fail(w, 403, "admin_required")
			return
		}
		next(w, r, p)
	})
}

var rate = redis.NewScript("local n=redis.call('INCR',KEYS[1]); if n==1 then redis.call('EXPIRE',KEYS[1],ARGV[1]) end; return n")

func (a *app) limit(w http.ResponseWriter, r *http.Request, key string, limit int64, seconds int) bool {
	key = "rx:rate:" + hex.EncodeToString(digest(key))
	n, err := rate.Run(r.Context(), a.cache, []string{key}, seconds).Int64()
	if err != nil {
		fail(w, 503, "rate_limit_unavailable")
		return false
	}
	if n > limit {
		fail(w, 429, "try_again_later")
		return false
	}
	return true
}

type accountInput struct {
	Email    string `json:"email"`
	Password string `json:"password"`
}
type tokenPair struct {
	Access  string `json:"access_token"`
	Refresh string `json:"refresh_token"`
	Email   string `json:"email,omitempty"`
	ID      string `json:"user_id,omitempty"`
	Admin   bool   `json:"admin"`
}

func (a *app) register(w http.ResponseWriter, r *http.Request) {
	if !a.signup {
		fail(w, 403, "registration_closed")
		return
	}
	if !a.limit(w, r, "signup:"+remoteIP(r), 6, 600) {
		return
	}
	var in accountInput
	if !read(w, r, &in) {
		return
	}
	var enabled bool
	if err := a.db.QueryRow(r.Context(), "SELECT registration_enabled FROM system_settings WHERE singleton").Scan(&enabled); err != nil {
		internal(w, err)
		return
	}
	if !enabled {
		fail(w, 403, "registration_closed")
		return
	}
	err := createUser(r.Context(), a.db, normalizeEmail(in.Email), in.Password, "user")
	switch {
	case errors.Is(err, errCredentials):
		fail(w, 400, "invalid_email_or_password")
	case errors.Is(err, errExists):
		fail(w, 409, "account_exists")
	case err != nil:
		internal(w, err)
	default:
		reply(w, 201, map[string]bool{"registered": true})
	}
}

var passwordSlots = make(chan struct{}, 4)

func (a *app) login(w http.ResponseWriter, r *http.Request) {
	var in accountInput
	if !read(w, r, &in) {
		return
	}
	in.Email = normalizeEmail(in.Email)
	if !loginName(in.Email) || len(in.Password) > 128 {
		fail(w, 401, "invalid_credentials")
		return
	}
	if !a.limit(w, r, "login-ip:"+remoteIP(r), 30, 60) || !a.limit(w, r, "login-email:"+in.Email, 8, 300) {
		return
	}
	select {
	case passwordSlots <- struct{}{}:
		defer func() { <-passwordSlots }()
	default:
		fail(w, 429, "try_again_later")
		return
	}
	ctx := r.Context()
	var p tokenPair
	var hash string
	var enabled bool
	err := a.db.QueryRow(ctx, "SELECT id::text,password_hash,enabled,EXISTS(SELECT 1 FROM user_roles WHERE user_id=users.id AND role='admin') FROM users WHERE email=$1", in.Email).Scan(&p.ID, &hash, &enabled, &p.Admin)
	if absent(err) {
		hash = dummyHash
	} else if err != nil {
		internal(w, err)
		return
	}
	if !passwordMatches(hash, in.Password) || !enabled {
		if err = audit(ctx, a.db, p.ID, "login.failed", remoteIP(r)); err != nil {
			internal(w, err)
			return
		}
		fail(w, 401, "invalid_credentials")
		return
	}
	p.Email = in.Email
	p.Access, p.Refresh = token(), token()
	tx, err := a.tx(ctx)
	if err != nil {
		internal(w, err)
		return
	}
	defer tx.Rollback(ctx)
	tag, err := tx.Exec(ctx, "INSERT INTO user_sessions(user_id,access_hash,refresh_hash,access_until,refresh_until,family_until) SELECT id,$2,$3,now()+interval '10 minutes',now()+interval '7 days',now()+interval '30 days' FROM users WHERE id=$1 AND enabled AND password_hash=$4", p.ID, digest(p.Access), digest(p.Refresh), hash)
	if err != nil {
		internal(w, err)
		return
	}
	if tag.RowsAffected() == 0 {
		fail(w, 401, "invalid_credentials")
		return
	}
	if err = audit(ctx, tx, p.ID, "login.succeeded", remoteIP(r)); err == nil {
		err = tx.Commit(ctx)
	}
	if err != nil {
		internal(w, err)
		return
	}
	reply(w, 200, p)
}

func (a *app) refresh(w http.ResponseWriter, r *http.Request) {
	var in struct {
		Refresh string `json:"refresh_token"`
	}
	if !read(w, r, &in) {
		return
	}
	if !tokenValid(in.Refresh) {
		fail(w, 401, "invalid_refresh")
		return
	}
	if !a.limit(w, r, "refresh:"+remoteIP(r), 120, 60) {
		return
	}
	ctx := r.Context()
	tx, err := a.tx(ctx)
	if err != nil {
		internal(w, err)
		return
	}
	defer tx.Rollback(ctx)
	old := digest(in.Refresh)
	var reused string
	err = tx.QueryRow(ctx, "SELECT session_id::text FROM used_refresh_tokens WHERE token_hash=$1", old).Scan(&reused)
	if err == nil {
		_, err = tx.Exec(ctx, "UPDATE user_sessions SET revoked_at=now() WHERE id=$1 AND revoked_at IS NULL", reused)
		if err == nil {
			err = audit(ctx, tx, "", "session.refresh_replay", reused)
		}
		if err == nil {
			err = tx.Commit(ctx)
		}
		if err != nil {
			internal(w, err)
			return
		}
		fail(w, 401, "invalid_refresh")
		return
	}
	if !absent(err) {
		internal(w, err)
		return
	}
	p := tokenPair{Access: token(), Refresh: token()}
	var sid string
	err = tx.QueryRow(ctx, "UPDATE user_sessions s SET access_hash=$2, refresh_hash=$3,access_until=least(family_until,now()+interval '10 minutes'),refresh_until=least(family_until,now()+interval '7 days') FROM users u WHERE s.user_id=u.id AND s.refresh_hash=$1 AND u.enabled AND revoked_at IS NULL AND refresh_until>now() RETURNING s.id::text,u.id::text,u.email,EXISTS(SELECT 1 FROM user_roles WHERE user_id=u.id AND role='admin')", old, digest(p.Access), digest(p.Refresh)).Scan(&sid, &p.ID, &p.Email, &p.Admin)
	if absent(err) {
		fail(w, 401, "invalid_refresh")
		return
	}
	if err != nil {
		internal(w, err)
		return
	}
	if _, err = tx.Exec(ctx, "INSERT INTO used_refresh_tokens(token_hash,session_id) VALUES($1,$2)", old, sid); err == nil {
		err = tx.Commit(ctx)
	}
	if err != nil {
		internal(w, err)
		return
	}
	reply(w, 200, p)
}

func (a *app) logout(w http.ResponseWriter, r *http.Request, p userPrincipal) {
	if _, err := a.db.Exec(r.Context(), "UPDATE user_sessions SET revoked_at=now() WHERE id=$1 AND revoked_at IS NULL", p.Session); err != nil {
		internal(w, err)
		return
	}
	w.WriteHeader(204)
}

func (a *app) changePassword(w http.ResponseWriter, r *http.Request, p userPrincipal) {
	var in struct {
		Current string
		New     string
	}
	if !read(w, r, &in) {
		return
	}
	if !validPassword(in.New) || len(in.Current) > 128 {
		fail(w, 400, "invalid_password")
		return
	}
	if !a.limit(w, r, "password:"+p.ID, 6, 300) {
		return
	}
	ctx := r.Context()
	var hash string
	if err := a.db.QueryRow(ctx, "SELECT password_hash FROM users WHERE id=$1", p.ID).Scan(&hash); err != nil {
		internal(w, err)
		return
	}
	if !passwordMatches(hash, in.Current) {
		fail(w, 401, "invalid_credentials")
		return
	}
	next := passwordHash(in.New)
	tx, err := a.tx(ctx)
	if err != nil {
		internal(w, err)
		return
	}
	defer tx.Rollback(ctx)
	tag, err := tx.Exec(ctx, "UPDATE users SET password_hash=$2 WHERE id=$1 AND password_hash=$3 AND enabled", p.ID, next, hash)
	if err != nil {
		internal(w, err)
		return
	}
	if tag.RowsAffected() != 1 {
		fail(w, 409, "credentials_changed")
		return
	}
	_, err = tx.Exec(ctx, "UPDATE user_sessions SET revoked_at=now() WHERE user_id=$1 AND revoked_at IS NULL", p.ID)
	if err == nil {
		err = audit(ctx, tx, p.ID, "password.changed", "")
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
