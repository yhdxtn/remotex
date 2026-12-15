CREATE TABLE users (
    id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
    email text NOT NULL UNIQUE,
    password_hash text NOT NULL,
    enabled boolean NOT NULL DEFAULT true,
    created_at timestamptz NOT NULL DEFAULT now()
);
CREATE TABLE user_roles (
    user_id uuid NOT NULL REFERENCES users ON DELETE CASCADE,
    role text NOT NULL CHECK (role IN ('admin', 'user')),
    PRIMARY KEY (user_id, role)
);
CREATE TABLE user_sessions (
    id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
    user_id uuid NOT NULL REFERENCES users ON DELETE CASCADE,
    access_hash bytea NOT NULL UNIQUE,
    refresh_hash bytea NOT NULL UNIQUE,
    access_until timestamptz NOT NULL,
    refresh_until timestamptz NOT NULL,
    family_until timestamptz NOT NULL,
    revoked_at timestamptz,
    created_at timestamptz NOT NULL DEFAULT now()
);
CREATE INDEX user_sessions_owner ON user_sessions(user_id) WHERE revoked_at IS NULL;
CREATE TABLE used_refresh_tokens (
    token_hash bytea PRIMARY KEY,
    session_id uuid NOT NULL REFERENCES user_sessions ON DELETE CASCADE
);
CREATE TABLE devices (
    id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
    owner_id uuid NOT NULL REFERENCES users,
    name text NOT NULL CHECK (length(name) BETWEEN 1 AND 100),
    os text NOT NULL,
    version text NOT NULL,
    enabled boolean NOT NULL DEFAULT true,
    last_seen timestamptz,
    created_at timestamptz NOT NULL DEFAULT now()
);
CREATE INDEX devices_owner ON devices(owner_id, created_at);
CREATE TABLE device_credentials (
    device_id uuid PRIMARY KEY REFERENCES devices ON DELETE CASCADE,
    secret_hash bytea NOT NULL UNIQUE
);
CREATE TABLE device_authorizations (
    target_id uuid NOT NULL REFERENCES devices ON DELETE CASCADE,
    source_id uuid NOT NULL REFERENCES devices ON DELETE CASCADE,
    created_at timestamptz NOT NULL DEFAULT now(),
    PRIMARY KEY (target_id, source_id),
    CHECK (target_id <> source_id)
);
CREATE INDEX device_authorizations_source ON device_authorizations(source_id, target_id);
CREATE TABLE connection_sessions (
    id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
    source_id uuid NOT NULL REFERENCES devices,
    target_id uuid NOT NULL REFERENCES devices,
    state text NOT NULL CHECK (state IN ('pending','approved','denied','ended')),
    created_at timestamptz NOT NULL DEFAULT now(),
    expires_at timestamptz NOT NULL,
    ended_at timestamptz,
    CHECK (source_id <> target_id)
);
CREATE UNIQUE INDEX one_live_request ON connection_sessions(source_id,target_id)
    WHERE state IN ('pending','approved');
CREATE INDEX connection_sessions_target ON connection_sessions(target_id, created_at DESC);
CREATE TABLE signaling_messages (
    id bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    session_id uuid NOT NULL REFERENCES connection_sessions ON DELETE CASCADE,
    sender_id uuid NOT NULL REFERENCES devices,
    payload jsonb NOT NULL,
    created_at timestamptz NOT NULL DEFAULT now()
);
CREATE INDEX signaling_session_id ON signaling_messages(session_id,id);
CREATE TABLE audit_logs (
    id bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    user_id uuid REFERENCES users,
    event text NOT NULL,
    subject text NOT NULL DEFAULT '',
    created_at timestamptz NOT NULL DEFAULT now()
);

