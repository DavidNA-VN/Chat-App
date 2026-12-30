/**
 * @file private_message.c
 * @brief Lưu tin nhắn riêng và lượt chờ giao trong SQLite.
 *
 * Mỗi tin được lưu một lần, kể cả khi người nhận đang offline.
 */
#include "private_message.h"
#include <string.h>

/**
 * @brief Tạo một lượt chờ giao tin riêng cho người nhận.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in] recipient ID người nhận.
 * @param[in] message_id ID tin nhắn.
 * @return 1 khi thêm đúng một hàng, 0 nếu thất bại.
 * @note Cả người online và offline đều có lượt chờ cho đến khi ACK.
 */
static int enqueue_delivery(sqlite3 *db, sqlite3_int64 recipient, sqlite3_int64 message_id) {
    const char *sql = "INSERT INTO pending_message_deliveries(user_id,message_id) VALUES(?1,?2)";
    sqlite3_stmt *stmt = NULL;
    int status = sqlite3_prepare_v2(db, sql, -1, &stmt, NULL);
    if (status == SQLITE_OK)
        status = sqlite3_bind_int64(stmt, 1, recipient);
    if (status == SQLITE_OK)
        status = sqlite3_bind_int64(stmt, 2, message_id);
    if (status == SQLITE_OK)
        status = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    return status == SQLITE_DONE && sqlite3_changes(db) == 1;
}

/**
 * @brief Lưu tin riêng và lượt chờ giao trong cùng giao dịch.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in] sender ID người gửi.
 * @param[in] recipient ID người nhận.
 * @param[in] body Nội dung tin nhắn UTF-8, tối đa 4096 byte.
 * @param[out] message_id Nhận ID tin sau khi lưu thành công.
 * @param[out] created_at Nhận thời điểm lưu tin theo giây Unix.
 * @return PRIVATE_OK sau commit, PRIVATE_INVALID_MESSAGE nếu nội dung sai, PRIVATE_NOT_FRIENDS nếu chưa kết bạn, PRIVATE_ERROR khi ghi lỗi.
 * @note Kiểm tra quan hệ ngay trong INSERT SELECT. Tin riêng có thể gửi khi người nhận offline hoặc chưa mở phiên chat.
 */
enum private_result private_send(sqlite3 *db, sqlite3_int64 sender,
                                 sqlite3_int64 recipient, const char *body,
                                 sqlite3_int64 *message_id, sqlite3_int64 *created_at) {
    if (!body || !body[strspn(body, " \t\r\n\v\f")] || strlen(body) > 4096)
        return PRIVATE_INVALID_MESSAGE;

    const char *sql =
        "INSERT INTO messages(sender_id,recipient_id,body,created_at) "
        "SELECT ?1,?2,?3,CAST(strftime('%s','now') AS INTEGER) FROM friendships "
        "WHERE user_low_id=min(?1,?2) AND user_high_id=max(?1,?2) "
        "RETURNING id,created_at";
    if (sqlite3_exec(db, "BEGIN IMMEDIATE", NULL, NULL, NULL) != SQLITE_OK)
        return PRIVATE_ERROR;

    sqlite3_stmt *stmt = NULL;
    int status = sqlite3_prepare_v2(db, sql, -1, &stmt, NULL);
    if (status == SQLITE_OK)
        status = sqlite3_bind_int64(stmt, 1, sender);
    if (status == SQLITE_OK)
        status = sqlite3_bind_int64(stmt, 2, recipient);
    if (status == SQLITE_OK)
        status = sqlite3_bind_text(stmt, 3, body, -1, SQLITE_STATIC);
    if (status == SQLITE_OK)
        status = sqlite3_step(stmt);
    if (status != SQLITE_ROW) {
        sqlite3_finalize(stmt);
        sqlite3_exec(db, "ROLLBACK", NULL, NULL, NULL);
        return status == SQLITE_DONE ? PRIVATE_NOT_FRIENDS : PRIVATE_ERROR;
    }

    /* Đọc kết quả RETURNING trước khi bước tiếp tới SQLITE_DONE và giải phóng statement. */
    sqlite3_int64 id = sqlite3_column_int64(stmt, 0);
    sqlite3_int64 timestamp = sqlite3_column_int64(stmt, 1);
    status = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    if (status != SQLITE_DONE || !enqueue_delivery(db, recipient, id) ||
        sqlite3_exec(db, "COMMIT", NULL, NULL, NULL) != SQLITE_OK) {
        sqlite3_exec(db, "ROLLBACK", NULL, NULL, NULL);
        return PRIVATE_ERROR;
    }
    *message_id = id;
    *created_at = timestamp;
    return PRIVATE_OK;
}
