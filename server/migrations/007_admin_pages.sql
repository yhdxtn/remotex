CREATE INDEX users_by_created ON users(created_at DESC, id DESC);
CREATE INDEX user_sessions_by_login ON user_sessions(user_id, created_at DESC);
CREATE INDEX devices_by_created ON devices(created_at DESC, id DESC);
CREATE INDEX grants_by_created ON device_authorizations(created_at DESC, target_id, source_id);
CREATE INDEX connections_by_created ON connection_sessions(created_at DESC, id DESC);
CREATE INDEX connections_by_expiry ON connection_sessions(expires_at)
    WHERE state IN ('pending','approved');
