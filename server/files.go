package main

import (
	"bytes"
	"context"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"io"
	"log"
	"net/http"
	"strconv"
	"strings"
	"time"

	"github.com/jackc/pgx/v5"
)

const chunkSize = 1 << 20
const maxFileSize = 512 << 20

type fileTask struct {
	ID     string `json:"id"`
	Name   string `json:"name"`
	Total  int64  `json:"total_bytes"`
	Stored int64  `json:"stored_bytes"`
	State  string `json:"state"`
	Sender string `json:"sender_id"`
}

func (a *app) createFile(w http.ResponseWriter, r *http.Request, p devicePrincipal) {
	var in struct {
		Name string
		Size int64
	}
	if !read(w, r, &in) {
		return
	}
	in.Name = strings.TrimSpace(in.Name)
	if len(in.Name) == 0 || len(in.Name) > 180 || in.Name == "." || in.Name == ".." || strings.ContainsAny(in.Name, ":/\\\x00\r\n") || in.Size < 0 || in.Size > maxFileSize {
		fail(w, 400, "invalid_file")
		return
	}
	tx, session := a.approvedSession(w, r, p)
	if tx == nil {
		return
	}
	ctx := r.Context()
	defer tx.Rollback(ctx)
	var id string
	err := tx.QueryRow(ctx, "INSERT INTO file_transfer_tasks(session_id,sender_id,name,total_bytes,state) SELECT $1,$2,$3,$4::bigint,CASE WHEN $4::bigint=0 THEN 'ready' ELSE 'uploading' END WHERE (SELECT count(*)<8 AND coalesce(sum(total_bytes),0)+$4::bigint<=1073741824 FROM file_transfer_tasks WHERE session_id=$1 AND state<>'cancelled') AND (SELECT count(*)<30 FROM file_transfer_tasks WHERE sender_id=$2 AND created_at>now()-interval '1 day') RETURNING id::text", session, p.ID, in.Name, in.Size).Scan(&id)
	if noRows(w, err, "file_quota_reached") {
		return
	}
	if err = audit(ctx, tx, p.Owner, "file.queued", id); err == nil {
		err = tx.Commit(ctx)
	}
	if err != nil {
		internal(w, err)
		return
	}
	reply(w, 201, map[string]any{"id": id, "chunk_size": chunkSize})
}

func (a *app) listFiles(w http.ResponseWriter, r *http.Request, p devicePrincipal) {
	tx, session := a.approvedSession(w, r, p)
	if tx == nil {
		return
	}
	ctx := r.Context()
	defer tx.Rollback(ctx)
	var tasks json.RawMessage
	err := tx.QueryRow(ctx, jsonList+"SELECT id,name,total_bytes,stored_bytes,state,sender_id FROM file_transfer_tasks WHERE session_id=$1 ORDER BY created_at DESC LIMIT 100) t", session).Scan(&tasks)
	if err != nil {
		internal(w, err)
		return
	}
	reply(w, 200, tasks)
}

func (a *app) fileStatus(w http.ResponseWriter, r *http.Request, p devicePrincipal) {
	tx, f := a.file(w, r, p)
	if tx == nil {
		return
	}
	ctx := r.Context()
	defer tx.Rollback(ctx)
	var indices json.RawMessage
	err := tx.QueryRow(ctx, "SELECT coalesce(jsonb_object_agg(chunk_index,encode(sha256,'hex')),'{}'::jsonb) FROM file_transfer_chunks WHERE task_id=$1", f.ID).Scan(&indices)
	if err != nil {
		internal(w, err)
		return
	}
	reply(w, 200, map[string]any{"file": f, "chunk_hashes": indices, "chunk_size": chunkSize})
}

func (a *app) file(w http.ResponseWriter, r *http.Request, p devicePrincipal) (pgx.Tx, fileTask) {
	var task fileTask
	id := r.PathValue("file")
	if !uuidPattern.MatchString(id) {
		fail(w, 400, "invalid_file")
		return nil, task
	}
	tx, session := a.approvedSession(w, r, p)
	if tx == nil {
		return nil, task
	}
	ctx := r.Context()
	err := tx.QueryRow(ctx, "SELECT id::text,name,total_bytes,stored_bytes,state,sender_id::text FROM file_transfer_tasks WHERE id=$1 AND session_id=$2", id, session).Scan(&task.ID, &task.Name, &task.Total, &task.Stored, &task.State, &task.Sender)
	if err == nil {
		return tx, task
	}
	_ = tx.Rollback(ctx)
	if absent(err) {
		fail(w, 404, "file_not_found")
	} else {
		internal(w, err)
	}
	return nil, task
}

func (a *app) putChunk(w http.ResponseWriter, r *http.Request, p devicePrincipal) {
	// Validate and buffer one chunk before taking a transaction lock.
	digest, err := hex.DecodeString(r.Header.Get("X-Chunk-SHA256"))
	if err != nil || len(digest) != sha256.Size {
		fail(w, 400, "invalid_chunk_hash")
		return
	}
	data, err := io.ReadAll(http.MaxBytesReader(w, r.Body, chunkSize))
	if err != nil {
		fail(w, 413, "chunk_too_large")
		return
	}
	sum := sha256.Sum256(data)
	if !bytes.Equal(digest, sum[:]) {
		fail(w, 422, "chunk_hash_mismatch")
		return
	}
	tx, f := a.file(w, r, p)
	if tx == nil {
		return
	}
	ctx := r.Context()
	defer tx.Rollback(ctx)
	if f.Sender != p.ID || f.State == "cancelled" {
		fail(w, 403, "file_upload_forbidden")
		return
	}
	index, err := strconv.ParseInt(r.PathValue("index"), 10, 32)
	if err != nil || index < 0 || index*chunkSize >= f.Total || int64(len(data)) != min(chunkSize, f.Total-index*chunkSize) {
		fail(w, 400, "invalid_chunk")
		return
	}
	var prior []byte
	err = tx.QueryRow(ctx, "SELECT sha256 FROM file_transfer_chunks WHERE task_id=$1 AND chunk_index=$2", f.ID, index).Scan(&prior)
	if err == nil {
		if !bytes.Equal(prior, digest) {
			fail(w, 409, "chunk_conflict")
			return
		}
		w.WriteHeader(204)
		return
	}
	if !absent(err) {
		internal(w, err)
		return
	}
	_, err = tx.Exec(ctx, "INSERT INTO file_transfer_chunks(task_id,chunk_index,data,sha256) VALUES($1,$2,$3,$4)", f.ID, index, data, digest)
	if err == nil {
		_, err = tx.Exec(ctx, "UPDATE file_transfer_tasks SET stored_bytes=stored_bytes+$2::bigint,state=CASE WHEN stored_bytes+$2::bigint=total_bytes THEN 'ready' ELSE state END WHERE id=$1", f.ID, len(data))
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

func (a *app) getChunk(w http.ResponseWriter, r *http.Request, p devicePrincipal) {
	index, err := strconv.ParseInt(r.PathValue("index"), 10, 32)
	if err != nil || index < 0 {
		fail(w, 400, "invalid_chunk")
		return
	}
	tx, f := a.file(w, r, p)
	if tx == nil {
		return
	}
	ctx := r.Context()
	defer tx.Rollback(ctx)
	if f.State != "ready" {
		fail(w, 409, "file_not_ready")
		return
	}
	var data, hash []byte
	err = tx.QueryRow(ctx, "SELECT data,sha256 FROM file_transfer_chunks WHERE task_id=$1 AND chunk_index=$2", f.ID, index).Scan(&data, &hash)
	if absent(err) {
		fail(w, 404, "chunk_not_found")
		return
	}
	if err != nil {
		internal(w, err)
		return
	}
	if err = tx.Commit(ctx); err != nil {
		internal(w, err)
		return
	}
	w.Header().Set("Content-Type", "application/octet-stream")
	w.Header().Set("X-Chunk-SHA256", hex.EncodeToString(hash))
	_, _ = w.Write(data)
}

func (a *app) cancelFile(w http.ResponseWriter, r *http.Request, p devicePrincipal) {
	tx, f := a.file(w, r, p)
	if tx == nil {
		return
	}
	ctx := r.Context()
	defer tx.Rollback(ctx)
	_, err := tx.Exec(ctx, "UPDATE file_transfer_tasks SET state='cancelled',stored_bytes=0 WHERE id=$1", f.ID)
	if err == nil {
		_, err = tx.Exec(ctx, "DELETE FROM file_transfer_chunks WHERE task_id=$1", f.ID)
	}
	if err == nil {
		err = audit(ctx, tx, p.Owner, "file.cancelled", f.ID)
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

func (a *app) expireFiles() {
	for {
		ctx, cancel := context.WithTimeout(context.Background(), 30*time.Second)
		_, err := a.db.Exec(ctx, "DELETE FROM file_transfer_tasks WHERE id IN(SELECT id FROM file_transfer_tasks WHERE created_at<now()-interval '1 day' ORDER BY created_at LIMIT 100)")
		cancel()
		if err != nil {
			log.Printf("file retention cleanup: %v", err)
		}
		time.Sleep(time.Hour)
	}
}
