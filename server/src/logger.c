/**
 * @file logger.c
 * @brief Lưu kết quả thao tác và thời điểm thực hiện trên server.
 */
#include "logger.h"
#include <stddef.h>
#include <stdio.h>

int log_activity(sqlite3 *db, sqlite3_int64 actor_id, const char *action, int success) {
    /* Dùng strftime để tương thích với SQLite 3.37 như trong auth.c. */
    const char *sql = "INSERT INTO activity_logs(actor_id, action, outcome, created_at, level) "
                      "VALUES (NULLIF(?1, 0), ?2, ?3, CAST(strftime('%s','now') AS INTEGER), "
                      "CASE WHEN ?3='success' THEN 'INFO' ELSE 'WARN' END)";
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

void log_server_event(sqlite3 *db, sqlite3_int64 actor_id, const char *action, int success) {
    if (log_activity(db, actor_id, action, success) < 0)
        fprintf(stderr, "[WARN] Cannot record server event %s: %s\n", action, sqlite3_errmsg(db));
    else if (!success)
        fprintf(stderr, "[WARN] %s\n", action);
}
