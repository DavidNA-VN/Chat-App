BEGIN IMMEDIATE;
ALTER TABLE chat_groups ADD COLUMN closed_at INTEGER;
ALTER TABLE activity_logs ADD COLUMN level TEXT NOT NULL DEFAULT 'INFO'
    CHECK (level IN ('INFO', 'WARN'));
UPDATE activity_logs SET level='WARN' WHERE outcome='failure';
PRAGMA user_version = 4;
COMMIT;
