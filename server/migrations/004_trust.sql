ALTER TABLE device_authorizations ADD COLUMN trust_id uuid;
CREATE INDEX device_authorizations_by_source ON device_authorizations(source_id,target_id);
CREATE INDEX user_sessions_active ON user_sessions(user_id,refresh_until) WHERE revoked_at IS NULL;
