/**
 * @file friend.c
 * @brief Quản lý lời mời và quan hệ bạn bè trong SQLite.
 *
 * Lời mời có chiều gửi nhận. Quan hệ bạn bè lưu một cặp ID theo thứ tự tăng dần.
 */
#include "friend.h"
#include <stddef.h>

/**
 * @brief Tìm tài khoản theo đúng tên đăng nhập.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in] username Tên đăng nhập kết thúc bằng NUL.
 * @param[out] user_id Nhận ID tài khoản khi thao tác thành công.
 * @return FRIEND_OK khi tìm thấy, FRIEND_USER_NOT_FOUND khi không có kết quả, FRIEND_ERROR khi SQLite lỗi.
 */
enum friend_result friend_find(sqlite3 *db, const char *username,
                               sqlite3_int64 *user_id) {
    sqlite3_stmt *stmt = NULL;
    const char *sql = "SELECT id FROM users WHERE username = ?";
    int status = sqlite3_prepare_v2(db, sql, -1, &stmt, NULL);
    if (status == SQLITE_OK)
        status = sqlite3_bind_text(stmt, 1, username, -1, SQLITE_STATIC);
    if (status == SQLITE_OK)
        status = sqlite3_step(stmt);
    if (status == SQLITE_ROW)
        *user_id = sqlite3_column_int64(stmt, 0);
    sqlite3_finalize(stmt);
    if (status == SQLITE_ROW)
        return FRIEND_OK;
    return status == SQLITE_DONE ? FRIEND_USER_NOT_FOUND : FRIEND_ERROR;
}

/**
 * @brief Gắn hai ID vào câu lệnh và chạy một bước SQLite.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in] sql Câu SQL có tham số cần gắn.
 * @param[in] actor ID tài khoản thực hiện yêu cầu.
 * @param[in] peer ID tài khoản đối phương.
 * @return Mã SQLite của bước chuẩn bị, bind hoặc thực thi.
 * @note Hàm giải phóng statement trước khi trả về. Truy vấn kiểm tra quan hệ chỉ cần biết có hàng hay không.
 */
static int step_pair(sqlite3 *db, const char *sql, sqlite3_int64 actor, sqlite3_int64 peer) {
    sqlite3_stmt *stmt = NULL;
    int status = sqlite3_prepare_v2(db, sql, -1, &stmt, NULL);
    if (status == SQLITE_OK)
        status = sqlite3_bind_int64(stmt, 1, actor);
    if (status == SQLITE_OK)
        status = sqlite3_bind_int64(stmt, 2, peer);
    if (status == SQLITE_OK)
        status = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    return status;
}

/**
 * @brief Kiểm tra quan hệ bạn bè theo cặp ID đã sắp xếp trong friendships.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in] actor ID tài khoản thực hiện yêu cầu.
 * @param[in] peer ID tài khoản đối phương.
 * @return FRIEND_OK nếu đã kết bạn, FRIEND_NOT_ADDED nếu chưa, FRIEND_ERROR khi truy vấn lỗi.
 */
enum friend_result friend_check(sqlite3 *db, sqlite3_int64 actor, sqlite3_int64 peer) {
    const char *sql = "SELECT 1 FROM friendships WHERE user_low_id=min(?1,?2) "
                      "AND user_high_id=max(?1,?2)";
    int status = step_pair(db, sql, actor, peer);
    if (status == SQLITE_ROW)
        return FRIEND_OK;
    return status == SQLITE_DONE ? FRIEND_NOT_ADDED : FRIEND_ERROR;
}

/**
 * @brief Thực hiện lệnh ghi có hai ID tài khoản.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in] sql Câu SQL có tham số cần gắn.
 * @param[in] actor ID tài khoản thực hiện yêu cầu.
 * @param[in] peer ID tài khoản đối phương.
 * @return Số hàng thay đổi hoặc -1 nếu SQLite báo lỗi.
 */
static int change_pair(sqlite3 *db, const char *sql, sqlite3_int64 actor,
                       sqlite3_int64 peer) {
    return step_pair(db, sql, actor, peer) == SQLITE_DONE ? sqlite3_changes(db) : -1;
}

/**
 * @brief Ghi lời mời kết bạn khi hai tài khoản chưa là bạn.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in] actor ID tài khoản thực hiện yêu cầu.
 * @param[in] peer ID tài khoản đối phương.
 * @return FRIEND_OK khi lưu thành công hoặc mã lỗi đã kết bạn, lời mời chờ, tài khoản thiếu hay lỗi SQLite.
 * @note Chỉ mục duy nhất trên cặp ID chặn cả lời mời trùng và lời mời ngược chiều.
 */
static enum friend_result send_request(sqlite3 *db, sqlite3_int64 actor,
                                       sqlite3_int64 peer) {
    const char *sql =
        "INSERT INTO friend_requests(requester_id, recipient_id, created_at) "
        "SELECT ?1, ?2, CAST(strftime('%s','now') AS INTEGER) "
        "WHERE NOT EXISTS (SELECT 1 FROM friendships "
        "WHERE user_low_id=min(?1,?2) AND user_high_id=max(?1,?2))";
    int rows = change_pair(db, sql, actor, peer);
    if (rows >= 0)
        return rows ? FRIEND_OK : FRIEND_ALREADY_ADDED;
    switch (sqlite3_extended_errcode(db)) {
    case SQLITE_CONSTRAINT_FOREIGNKEY:
        return FRIEND_USER_NOT_FOUND;
    case SQLITE_CONSTRAINT_PRIMARYKEY:
    case SQLITE_CONSTRAINT_UNIQUE:
        return FRIEND_PENDING;
    default:
        return FRIEND_ERROR;
    }
}

/**
 * @brief Xử lý lời mời theo đúng chiều từ người gửi tới người đang trả lời.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in] actor ID tài khoản thực hiện yêu cầu.
 * @param[in] peer ID tài khoản đối phương.
 * @param[in] accept Khác 0 để chấp nhận, bằng 0 để từ chối.
 * @return FRIEND_OK khi xử lý thành công, FRIEND_NO_REQUEST khi không có lời mời, FRIEND_ERROR khi ghi lỗi.
 * @note Nếu đồng ý, thêm cặp ID theo thứ tự nhỏ trước. Giao dịch do friend_update() quản lý.
 */
static enum friend_result reply_request(sqlite3 *db, sqlite3_int64 actor,
                                        sqlite3_int64 peer, int accept) {
    int rows = change_pair(db, "DELETE FROM friend_requests "
                          "WHERE requester_id=?2 AND recipient_id=?1", actor, peer);
    if (rows != 1)
        return rows == 0 ? FRIEND_NO_REQUEST : FRIEND_ERROR;
    if (!accept)
        return FRIEND_OK;

    const char *sql = "INSERT INTO friendships(user_low_id,user_high_id,created_at) "
                      "VALUES(min(?1,?2),max(?1,?2),CAST(strftime('%s','now') AS INTEGER))";
    return change_pair(db, sql, actor, peer) == 1 ? FRIEND_OK : FRIEND_ERROR;
}

/**
 * @brief Gửi, trả lời lời mời hoặc hủy kết bạn trong một giao dịch.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in] action Thao tác gửi, chấp nhận, từ chối hoặc hủy kết bạn.
 * @param[in] actor ID tài khoản thực hiện yêu cầu.
 * @param[in] peer ID tài khoản đối phương.
 * @return FRIEND_OK sau commit hoặc mã lỗi của thao tác tương ứng.
 * @note Khi thêm quan hệ thất bại, rollback khôi phục lời mời vừa xóa.
 */
enum friend_result friend_update(sqlite3 *db, enum friend_action action,
                                 sqlite3_int64 actor, sqlite3_int64 peer) {
    if (actor == peer)
        return FRIEND_SELF;
    if (sqlite3_exec(db, "BEGIN IMMEDIATE", NULL, NULL, NULL) != SQLITE_OK)
        return FRIEND_ERROR;

    enum friend_result result = FRIEND_ERROR;
    switch (action) {
    case FRIEND_SEND:
        result = send_request(db, actor, peer);
        break;
    case FRIEND_ACCEPT:
    case FRIEND_DECLINE:
        result = reply_request(db, actor, peer, action == FRIEND_ACCEPT);
        break;
    case FRIEND_REMOVE: {
        int rows = change_pair(db, "DELETE FROM friendships WHERE "
                              "user_low_id=min(?1,?2) AND user_high_id=max(?1,?2)",
                              actor, peer);
        if (rows >= 0)
            result = rows ? FRIEND_OK : FRIEND_NOT_ADDED;
        break;
    }
    }

    /* Chỉ chốt thay đổi khi mọi bước của thao tác đã thành công. */
    if (result == FRIEND_OK) {
        if (sqlite3_exec(db, "COMMIT", NULL, NULL, NULL) == SQLITE_OK)
            return FRIEND_OK;
        result = FRIEND_ERROR;
    }
    sqlite3_exec(db, "ROLLBACK", NULL, NULL, NULL);
    return result;
}
