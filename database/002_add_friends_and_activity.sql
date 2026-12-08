PRAGMA foreign_keys = ON;

BEGIN IMMEDIATE;

CREATE TABLE friend_requests (
    requester_id INTEGER NOT NULL REFERENCES users(id),
    recipient_id INTEGER NOT NULL REFERENCES users(id),
    created_at INTEGER NOT NULL DEFAULT (unixepoch()),
    PRIMARY KEY (requester_id, recipient_id),
    CHECK (requester_id <> recipient_id)
) STRICT;

CREATE UNIQUE INDEX friend_requests_one_per_pair ON friend_requests (
    min(requester_id, recipient_id),
    max(requester_id, recipient_id)
);

CREATE INDEX friend_requests_by_recipient ON friend_requests (recipient_id, created_at);

CREATE TABLE friendships (
    user_low_id INTEGER NOT NULL REFERENCES users(id),
    user_high_id INTEGER NOT NULL REFERENCES users(id),
    created_at INTEGER NOT NULL DEFAULT (unixepoch()),
    PRIMARY KEY (user_low_id, user_high_id),
    CHECK (user_low_id < user_high_id)
) STRICT;

CREATE INDEX friendships_by_high_user ON friendships (user_high_id, user_low_id);

CREATE TABLE activity_logs (
    id INTEGER PRIMARY KEY,
    actor_id INTEGER REFERENCES users(id) ON DELETE SET NULL,
    action TEXT NOT NULL CHECK (length(trim(action)) BETWEEN 1 AND 64),
    outcome TEXT NOT NULL CHECK (outcome IN ('success', 'failure')),
    created_at INTEGER NOT NULL DEFAULT (unixepoch())
) STRICT;

CREATE INDEX activity_logs_by_actor ON activity_logs (actor_id, id);

PRAGMA user_version = 2;

COMMIT;
