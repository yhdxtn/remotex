CREATE TABLE system_settings (
    singleton boolean PRIMARY KEY DEFAULT true CHECK (singleton),
    registration_enabled boolean NOT NULL DEFAULT true,
    connections_enabled boolean NOT NULL DEFAULT true,
    session_minutes integer NOT NULL DEFAULT 15 CHECK (session_minutes BETWEEN 1 AND 15),
    connection_limit integer NOT NULL DEFAULT 0 CHECK (connection_limit BETWEEN 0 AND 10000),
    revision bigint NOT NULL DEFAULT 1
);
INSERT INTO system_settings DEFAULT VALUES;
