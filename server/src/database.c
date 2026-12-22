#include "database.h"
#include <stdio.h>

sqlite3 *database_open(const char *path) {
    sqlite3 *db = NULL;
    /* Tránh tạo nhầm database rỗng khi chạy server từ thư mục khác. */
    int status = sqlite3_open_v2(path, &db, SQLITE_OPEN_READWRITE, NULL);
    if (status == SQLITE_OK)
        status = sqlite3_exec(db, "PRAGMA foreign_keys = ON", NULL, NULL, NULL);
    if (status == SQLITE_OK)
        status = sqlite3_exec(db, "SELECT id, username, password_hash, display_name, created_at FROM users LIMIT 0",
                              NULL, NULL, NULL);
    if (status != SQLITE_OK) {
        fprintf(stderr, "Database %s: %s\n", path, sqlite3_errmsg(db));
        sqlite3_close(db);
        return NULL;
    }
    return db;
}
