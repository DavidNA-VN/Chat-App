#ifndef PRIVATE_MESSAGE_H
#define PRIVATE_MESSAGE_H

#include <sqlite3.h>

enum private_result {
    PRIVATE_OK,
    PRIVATE_INVALID_MESSAGE,
    PRIVATE_NOT_FRIENDS,
    PRIVATE_ERROR
};

/**
 * Lưu tin riêng và mục chờ giao trong cùng một giao dịch.
 * @param sender ID lấy từ phiên TCP đã đăng nhập.
 * @param recipient ID người nhận, phải là bạn của người gửi.
 * @param body Nội dung UTF-8 kết thúc bằng NUL, tối đa 4096 byte.
 * @param[out] message_id Chỉ gán sau khi SQLite commit thành công.
 * @param[out] created_at Thời điểm lưu tin theo giây Unix.
 */
enum private_result private_send(sqlite3 *db, sqlite3_int64 sender,
                                 sqlite3_int64 recipient, const char *body,
                                 sqlite3_int64 *message_id, sqlite3_int64 *created_at);

#endif
