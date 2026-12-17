ALTER TABLE devices ALTER COLUMN owner_id DROP NOT NULL;

-- A public code only routes an invitation. Approval still needs the host key.
ALTER TABLE devices ADD COLUMN device_code text UNIQUE;
CREATE FUNCTION assign_device_code() RETURNS trigger LANGUAGE plpgsql AS $$
BEGIN
    LOOP
        NEW.device_code := (100000000 + (('x' || left(replace(gen_random_uuid()::text,'-',''),15))::bit(60)::bigint % 900000000))::text;
        EXIT WHEN NOT EXISTS (SELECT 1 FROM devices WHERE device_code=NEW.device_code);
    END LOOP;
    RETURN NEW;
END;
$$;
CREATE TRIGGER device_code_insert BEFORE INSERT OR UPDATE OF device_code ON devices
    FOR EACH ROW WHEN (NEW.device_code IS NULL) EXECUTE FUNCTION assign_device_code();
UPDATE devices SET device_code=NULL;
ALTER TABLE devices ALTER COLUMN device_code SET NOT NULL;

ALTER TABLE connection_sessions ADD COLUMN invitation boolean NOT NULL DEFAULT false;
ALTER TABLE connection_sessions ADD COLUMN controller_session uuid REFERENCES user_sessions(id);
CREATE INDEX connections_by_login ON connection_sessions(controller_session) WHERE state IN ('pending','approved');
CREATE FUNCTION end_logged_out_connections() RETURNS trigger LANGUAGE plpgsql AS $$
BEGIN
    UPDATE connection_sessions SET state='ended',ended_at=now()
        WHERE controller_session=NEW.id AND state IN ('pending','approved');
    RETURN NEW;
END;
$$;
CREATE TRIGGER end_on_logout AFTER UPDATE OF revoked_at ON user_sessions
    FOR EACH ROW WHEN (OLD.revoked_at IS NULL AND NEW.revoked_at IS NOT NULL)
    EXECUTE FUNCTION end_logged_out_connections();
