/**
 * @file logger.c
 * @brief Ghi kết quả thao tác và thời điểm thực hiện trên server.
 *
 * Dùng mã hành động cố định. Nội dung chat và mật khẩu nằm ngoài nhật ký.
 */
#include "logger.h"
#include <stddef.h>
#include <stdio.h>

/**
 * @brief Ghi thời điểm, người thao tác, kết quả và mức log vào activity_logs.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in] actor_id ID tài khoản thực hiện, dùng 0 khi chưa xác định được.
 * @param[in] action Tên thao tác cần xử lý.
 * @param[in] success Khác 0 khi thành công, bằng 0 khi thất bại.
 * @return 0 khi ghi thành công, -1 nếu SQLite báo lỗi.
 * @note ID 0 chuyển thành NULL. Kết quả success ghi INFO, failure ghi WARN. Giao dịch do bên gọi quản lý.
 */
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

/**
 * @brief Ghi sự kiện kết nối hoặc lỗi giao thức bằng mã do server quy định.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in] actor_id ID tài khoản thực hiện, dùng 0 khi chưa xác định được.
 * @param[in] action Tên thao tác cần xử lý.
 * @param[in] success Khác 0 khi thành công, bằng 0 khi thất bại.
 * @note Ghi cảnh báo ra stderr khi sự kiện thất bại hoặc SQLite không ghi được log.
 */
void log_server_event(sqlite3 *db, sqlite3_int64 actor_id, const char *action, int success) {
    if (log_activity(db, actor_id, action, success) < 0)
        fprintf(stderr, "[WARN] Cannot record server event %s: %s\n", action, sqlite3_errmsg(db));
    else if (!success)
        fprintf(stderr, "[WARN] %s\n", action);
}
