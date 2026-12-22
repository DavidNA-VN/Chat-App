#ifndef LOGGER_H
#define LOGGER_H

#include <sqlite3.h>

/**
 * @brief Ghi một hoạt động vào bảng activity_logs.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in] actor_id ID tài khoản, dùng 0 khi chưa xác định người thực hiện.
 * @param[in] action Tên thao tác do server quy định, ví dụ "register".
 * @param[in] success Khác 0 nếu thành công, bằng 0 nếu thất bại.
 * @return 0 khi ghi được log, -1 nếu có lỗi.
 */
int log_activity(sqlite3 *db, sqlite3_int64 actor_id, const char *action, int success);
void log_server_event(sqlite3 *db, sqlite3_int64 actor_id, const char *action, int success);

#endif
