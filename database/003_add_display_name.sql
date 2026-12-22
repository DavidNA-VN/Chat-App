BEGIN IMMEDIATE;

ALTER TABLE users ADD COLUMN display_name TEXT CHECK (
    display_name IS NULL OR (
        instr(display_name, char(0)) = 0
        AND display_name = trim(display_name)
        AND length(display_name) BETWEEN 1 AND 64
    )
);

PRAGMA user_version = 3;

COMMIT;
