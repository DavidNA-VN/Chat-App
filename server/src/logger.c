/**
 * @file logger.c
 * @brief Lưu kết quả thao tác và thời điểm thực hiện trên server.
 */
#include "logger.h"
#include <stddef.h>

int log_activity(sqlite3 *db, sqlite3_int64 actor_id, const char *action, int success) {
    /* Dùng strftime để tương thích với SQLite 3.37 như trong auth.c. */
    const char *sql = "INSERT INTO activity_logs(actor_id, action, outcome, created_at) "
                      "VALUES (NULLIF(?, 0), ?, ?, CAST(strftime('%s','now') AS INTEGER))";
    sqlite3_stmt *stmt = NULL;
    int status = sqlite3_prepare_v2(db, sql, -1, &stmt, NULL);
    if (status == SQLITE_OK)
        status = sqlite3_bind_int64(stmt, 1, actor_id);
    if (status == SQLITE_OK)
        status = sqlite3_bind_text(stmt, 2, action, -1, SQLITE_STATIC);
    if (status == SQLITE_OK)
        status = sqlite3_bind_text(stmt, 3, success ? "success" : "failure",
                                   -1, SQLITE_STATIC);
    if (status == SQLITE_OK)
        status = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    return status == SQLITE_DONE ? 0 : -1;
}
