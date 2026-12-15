CREATE TABLE file_transfer_tasks (
    id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
    session_id uuid NOT NULL REFERENCES connection_sessions ON DELETE CASCADE,
    sender_id uuid NOT NULL REFERENCES devices,
    name text NOT NULL CHECK (length(name) BETWEEN 1 AND 180),
    total_bytes bigint NOT NULL CHECK (total_bytes BETWEEN 0 AND 536870912),
    stored_bytes bigint NOT NULL DEFAULT 0 CHECK (stored_bytes >= 0 AND stored_bytes <= total_bytes),
    state text NOT NULL CHECK (state IN ('uploading','ready','cancelled')),
    created_at timestamptz NOT NULL DEFAULT now()
);
CREATE INDEX file_transfer_session ON file_transfer_tasks(session_id,created_at);
CREATE INDEX file_transfer_expiry ON file_transfer_tasks(created_at);
CREATE TABLE file_transfer_chunks (
    task_id uuid NOT NULL REFERENCES file_transfer_tasks ON DELETE CASCADE,
    chunk_index integer NOT NULL CHECK (chunk_index >= 0),
    data bytea NOT NULL CHECK (length(data) BETWEEN 1 AND 1048576),
    sha256 bytea NOT NULL CHECK (length(sha256) = 32),
    PRIMARY KEY(task_id,chunk_index)
);

