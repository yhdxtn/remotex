package main

import (
	"context"
	"embed"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"log"
	"net"
	"net/http"
	"os"
	"strings"
	"time"

	"github.com/jackc/pgx/v5"
	"github.com/jackc/pgx/v5/pgconn"
	"github.com/jackc/pgx/v5/pgxpool"
	"github.com/redis/go-redis/v9"
)

//go:embed migrations/*.sql
var migrations embed.FS

type app struct {
	db     *pgxpool.Pool
	cache  *redis.Client
	signup bool
}

func main() {
	ctx, cancel := context.WithTimeout(context.Background(), 20*time.Second)
	defer cancel()
	config, err := pgxpool.ParseConfig(os.Getenv("DATABASE_URL"))
	if err != nil {
		log.Fatal(err)
	}
	config.ConnConfig.RuntimeParams["timezone"] = "UTC"
	db, err := pgxpool.NewWithConfig(ctx, config)
	if err != nil {
		log.Fatal(err)
	}
	defer db.Close()
	if err := migrate(ctx, db); err != nil {
		log.Fatal(err)
	}
	if len(os.Args) > 1 {
		switch {
		case len(os.Args) == 2 && os.Args[1] == "migrate":
			return
		case len(os.Args) == 3 && (os.Args[1] == "create-admin" || os.Args[1] == "create-user"):
			password, err := io.ReadAll(io.LimitReader(os.Stdin, 4097))
			if err != nil {
				log.Fatal(err)
			}
			if err := createUser(ctx, db, normalizeEmail(os.Args[2]), strings.TrimRight(string(password), "\r\n"), strings.TrimPrefix(os.Args[1], "create-")); err != nil {
				log.Fatal(err)
			}
			log.Print("account created")
			return
		default:
			log.Fatal("usage: remotex [migrate | create-admin email | create-user email]")
		}
	}
	redisConfig, err := redis.ParseURL(os.Getenv("REDIS_URL"))
	if err != nil {
		log.Fatal(err)
	}
	cache := redis.NewClient(redisConfig)
	defer cache.Close()
	a := &app{db: db, cache: cache, signup: os.Getenv("OPEN_REGISTRATION") == "true"}
	addr := os.Getenv("LISTEN_ADDR")
	if addr == "" {
		addr = "127.0.0.1:8080"
	}
	go a.expireFiles()
	srv := &http.Server{Addr: addr, Handler: a.routes(), ReadHeaderTimeout: 5 * time.Second, ReadTimeout: 15 * time.Second, WriteTimeout: 15 * time.Second, IdleTimeout: 60 * time.Second}
	log.Printf("listening at %s", addr)
	log.Fatal(srv.ListenAndServe())
}

func migrate(ctx context.Context, db *pgxpool.Pool) error {
	tx, err := db.Begin(ctx)
	if err != nil {
		return err
	}
	defer tx.Rollback(ctx)
	if _, err = tx.Exec(ctx, "SELECT pg_advisory_xact_lock(835400); CREATE TABLE IF NOT EXISTS schema_migrations (name text PRIMARY KEY, applied_at timestamptz NOT NULL DEFAULT now())", pgx.QueryExecModeSimpleProtocol); err != nil {
		return err
	}
	files, err := migrations.ReadDir("migrations")
	if err != nil {
		return err
	}
	for _, f := range files {
		var applied bool
		if err = tx.QueryRow(ctx, "SELECT EXISTS(SELECT 1 FROM schema_migrations WHERE name=$1)", f.Name()).Scan(&applied); err != nil {
			return err
		}
		if applied {
			continue
		}
		sql, err := migrations.ReadFile("migrations/" + f.Name())
		if err != nil {
			return err
		}
		if _, err = tx.Exec(ctx, string(sql), pgx.QueryExecModeSimpleProtocol); err != nil {
			return fmt.Errorf("%s: %w", f.Name(), err)
		}
		if _, err = tx.Exec(ctx, "INSERT INTO schema_migrations(name) VALUES($1)", f.Name()); err != nil {
			return err
		}
	}
	return tx.Commit(ctx)
}

func (a *app) routes() http.Handler {
	m := http.NewServeMux()
	m.HandleFunc("GET /api/health", a.health)
	m.HandleFunc("POST /api/auth/register", a.register)
	m.HandleFunc("POST /api/auth/login", a.login)
	m.HandleFunc("POST /api/auth/refresh", a.refresh)
	m.HandleFunc("POST /api/auth/logout", a.user(a.logout))
	m.HandleFunc("POST /api/auth/password", a.user(a.changePassword))
	m.HandleFunc("GET /api/devices", a.user(a.devices))
	m.HandleFunc("POST /api/devices", a.user(a.enroll))
	m.HandleFunc("POST /api/receivers", a.enrollReceiver)
	m.HandleFunc("DELETE /api/devices/self/trust/{source}", a.device(a.untrustSource))
	m.HandleFunc("POST /api/devices/self/pause", a.device(a.pauseReceiver))
	m.HandleFunc("POST /api/devices/self/heartbeat", a.device(a.heartbeat))
	m.HandleFunc("GET /api/devices/self/events", a.device(a.events))
	m.HandleFunc("GET /api/devices/self/changes", a.device(a.changes))
	m.HandleFunc("GET /api/devices/self/watch", a.device(a.watch))
	m.HandleFunc("PUT /api/devices/{target}/grants/{source}", a.user(a.grant))
	m.HandleFunc("DELETE /api/devices/{target}/grants/{source}", a.user(a.grant))
	m.HandleFunc("DELETE /api/devices/{id}", a.user(a.disableDevice))
	m.HandleFunc("GET /api/connections/{id}/link", a.device(a.link))
	m.HandleFunc("POST /api/connections/{id}/statistics", a.device(a.statistics))
	m.HandleFunc("POST /api/connections", a.device(a.requestConnection))
	m.HandleFunc("PATCH /api/connections/{id}", a.device(a.decideConnection))
	m.HandleFunc("POST /api/connections/{id}/signals", a.device(a.postSignal))
	m.HandleFunc("GET /api/connections/{id}/signals", a.device(a.getSignals))
	m.HandleFunc("POST /api/connections/{id}/files", a.device(a.createFile))
	m.HandleFunc("GET /api/connections/{id}/files", a.device(a.listFiles))
	m.HandleFunc("GET /api/connections/{id}/files/{file}", a.device(a.fileStatus))
	m.HandleFunc("DELETE /api/connections/{id}/files/{file}", a.device(a.cancelFile))
	m.HandleFunc("PUT /api/connections/{id}/files/{file}/chunks/{index}", a.device(a.putChunk))
	m.HandleFunc("GET /api/connections/{id}/files/{file}/chunks/{index}", a.device(a.getChunk))
	m.HandleFunc("GET /api/auth/sessions", a.user(a.mySessions))
	m.HandleFunc("DELETE /api/auth/sessions/{id}", a.user(a.signOutSession))
	m.HandleFunc("POST /api/admin/users", a.admin(a.addAccount))
	m.HandleFunc("POST /api/admin/users/{id}/{action}", a.admin(a.manageAccount))
	m.HandleFunc("PATCH /api/admin/devices/{id}", a.admin(a.manageDevice))
	m.HandleFunc("PUT /api/devices/self/trust/{source}", a.device(a.trustSource))
	m.HandleFunc("GET /api/devices/self/grants", a.device(a.inboundGrants))
	m.HandleFunc("POST /api/devices/{id}/launch", a.user(a.issueLaunch))
	m.HandleFunc("POST /api/devices/self/launch", a.device(a.consumeLaunch))
	m.HandleFunc("GET /api/admin/settings", a.admin(a.settings))
	m.HandleFunc("PUT /api/admin/settings", a.admin(a.settings))
	m.HandleFunc("GET /api/admin/snapshot", a.admin(a.adminSnapshot))
	m.HandleFunc("PATCH /api/admin/users/{id}", a.admin(a.adminUser))
	m.HandleFunc("DELETE /api/admin/connections/{id}", a.admin(a.adminEnd))
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Cache-Control", "no-store")
		w.Header().Set("X-Content-Type-Options", "nosniff")
		m.ServeHTTP(w, r)
	})
}

func (a *app) health(w http.ResponseWriter, r *http.Request) {
	ctx, cancel := context.WithTimeout(r.Context(), 2*time.Second)
	defer cancel()
	if a.db.Ping(ctx) != nil || a.cache.Ping(ctx).Err() != nil {
		fail(w, 503, "dependency_unavailable")
		return
	}
	reply(w, 200, map[string]string{"status": "ok"})
}

func reply(w http.ResponseWriter, status int, body any) {
	w.Header().Set("Content-Type", "application/json")
	w.WriteHeader(status)
	_ = json.NewEncoder(w).Encode(body)
}

func fail(w http.ResponseWriter, status int, code string) {
	reply(w, status, map[string]string{"error": code})
}
func internal(w http.ResponseWriter, err error) {
	log.Printf("request failed: %v", err)
	fail(w, 500, "internal_error")
}

func read(w http.ResponseWriter, r *http.Request, dest any) bool {
	r.Body = http.MaxBytesReader(w, r.Body, 16<<10)
	dec := json.NewDecoder(r.Body)
	dec.DisallowUnknownFields()
	if err := dec.Decode(dest); err != nil {
		fail(w, 400, "invalid_json")
		return false
	}
	if err := dec.Decode(new(any)); err != io.EOF {
		fail(w, 400, "invalid_json")
		return false
	}
	return true
}

func remoteIP(r *http.Request) string {
	host, _, err := net.SplitHostPort(r.RemoteAddr)
	if err != nil {
		return r.RemoteAddr
	}
	// Only the reverse proxy on the same loopback interface can set this header.
	if net.ParseIP(host).IsLoopback() || (host != "" && host == os.Getenv("TRUSTED_PROXY_IP")) {
		if addr := net.ParseIP(r.Header.Get("X-RemoteX-Client-IP")); addr != nil {
			return addr.String()
		}
	}
	return host
}

type queryer interface {
	QueryRow(context.Context, string, ...any) pgx.Row
}
type execer interface {
	Exec(context.Context, string, ...any) (pgconnTag, error)
}
type pgconnTag = pgconn.CommandTag

func audit(ctx context.Context, q execer, userID, event, subject string) error {
	_, err := q.Exec(ctx, "INSERT INTO audit_logs(user_id,event,subject) VALUES(NULLIF($1,'')::uuid,$2,$3)", userID, event, subject)
	return err
}

func (a *app) tx(ctx context.Context) (pgx.Tx, error) {
	tx, err := a.db.Begin(ctx)
	if err != nil {
		return nil, err
	}
	if _, err = tx.Exec(ctx, "SELECT pg_advisory_xact_lock(835401)"); err != nil {
		_ = tx.Rollback(ctx)
		return nil, err
	}
	return tx, nil
}

func absent(err error) bool { return errors.Is(err, pgx.ErrNoRows) }
