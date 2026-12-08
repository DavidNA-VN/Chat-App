PRAGMA foreign_keys = ON;

BEGIN IMMEDIATE;

CREATE TABLE users (
    id INTEGER PRIMARY KEY,
    username TEXT NOT NULL UNIQUE CHECK (
        instr(username, char(0)) = 0
        AND username = trim(username)
        AND length(username) BETWEEN 1 AND 32
    ),
    password_hash TEXT NOT NULL CHECK (length(password_hash) > 0),
    created_at INTEGER NOT NULL DEFAULT (unixepoch())
) STRICT;

CREATE TABLE chat_groups (
    id INTEGER PRIMARY KEY,
    name TEXT NOT NULL CHECK (length(trim(name)) BETWEEN 1 AND 80),
    owner_id INTEGER NOT NULL REFERENCES users(id),
    created_at INTEGER NOT NULL DEFAULT (unixepoch()),
    FOREIGN KEY (id, owner_id) REFERENCES group_members(group_id, user_id)
        DEFERRABLE INITIALLY DEFERRED
) STRICT;

CREATE TABLE group_members (
    group_id INTEGER NOT NULL REFERENCES chat_groups(id),
    user_id INTEGER NOT NULL REFERENCES users(id),
    joined_at INTEGER NOT NULL DEFAULT (unixepoch()),
    history_after_id INTEGER NOT NULL DEFAULT 0 CHECK (history_after_id >= 0),
    PRIMARY KEY (group_id, user_id)
) STRICT;

CREATE INDEX group_members_by_user ON group_members (user_id, group_id);

CREATE TABLE group_invites (
    group_id INTEGER NOT NULL REFERENCES chat_groups(id),
    invitee_id INTEGER NOT NULL REFERENCES users(id),
    inviter_id INTEGER NOT NULL REFERENCES users(id),
    created_at INTEGER NOT NULL DEFAULT (unixepoch()),
    PRIMARY KEY (group_id, invitee_id),
    CHECK (inviter_id <> invitee_id)
) STRICT;

CREATE INDEX group_invites_by_invitee ON group_invites (invitee_id, group_id);

CREATE TABLE messages (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    sender_id INTEGER NOT NULL REFERENCES users(id),
    recipient_id INTEGER REFERENCES users(id),
    group_id INTEGER REFERENCES chat_groups(id),
    body TEXT NOT NULL CHECK (
        instr(body, char(0)) = 0
        AND length(trim(body)) > 0
        AND length(CAST(body AS BLOB)) <= 4096
    ),
    created_at INTEGER NOT NULL DEFAULT (unixepoch()),
    CHECK (recipient_id IS NULL OR recipient_id <> sender_id),
    CHECK (recipient_id IS NULL OR group_id IS NULL)
) STRICT;

CREATE TABLE pending_message_deliveries (
    user_id INTEGER NOT NULL REFERENCES users(id),
    message_id INTEGER NOT NULL REFERENCES messages(id) ON DELETE CASCADE,
    PRIMARY KEY (user_id, message_id)
) STRICT;

CREATE INDEX messages_public_history ON messages (id)
WHERE recipient_id IS NULL AND group_id IS NULL;

CREATE INDEX messages_private_history ON messages (sender_id, recipient_id, id)
WHERE recipient_id IS NOT NULL;

CREATE INDEX messages_group_history ON messages (group_id, id)
WHERE group_id IS NOT NULL;

CREATE INDEX pending_deliveries_by_message ON pending_message_deliveries (message_id);

PRAGMA user_version = 1;

COMMIT;
