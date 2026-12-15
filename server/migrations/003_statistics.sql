CREATE TABLE connection_statistics (
    session_id uuid PRIMARY KEY REFERENCES connection_sessions ON DELETE CASCADE,
    local_type text NOT NULL,
    remote_type text NOT NULL,
    rtt_us bigint NOT NULL,
    sent bigint NOT NULL,
    received bigint NOT NULL,
    kbps bigint NOT NULL,
    lost bigint NOT NULL,
    packets bigint NOT NULL,
    measured_at timestamptz NOT NULL DEFAULT now()
);
