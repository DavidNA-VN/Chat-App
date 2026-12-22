#include "friend.h"
#include <stddef.h>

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

/** Gắn hai ID vào câu lệnh và trả kết quả bước đọc hoặc ghi đầu tiên của SQLite. */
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

/** Tra một cặp bạn bè theo cùng thứ tự ID mà bảng friendships sử dụng. */
enum friend_result friend_check(sqlite3 *db, sqlite3_int64 actor, sqlite3_int64 peer) {
    const char *sql = "SELECT 1 FROM friendships WHERE user_low_id=min(?1,?2) "
                      "AND user_high_id=max(?1,?2)";
    int status = step_pair(db, sql, actor, peer);
    if (status == SQLITE_ROW)
        return FRIEND_OK;
    return status == SQLITE_DONE ? FRIEND_NOT_ADDED : FRIEND_ERROR;
}

/** Trả số dòng thay đổi hoặc -1 nếu SQLite báo lỗi. */
static int change_pair(sqlite3 *db, const char *sql, sqlite3_int64 actor,
                       sqlite3_int64 peer) {
    return step_pair(db, sql, actor, peer) == SQLITE_DONE ? sqlite3_changes(db) : -1;
}

/** Chỉ mục duy nhất trên cặp ID chặn cả lời mời trùng và lời mời ngược chiều. */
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

/** Chỉ người nhận mới xóa được lời mời theo đúng chiều requester → recipient. */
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

    if (result == FRIEND_OK) {
        if (sqlite3_exec(db, "COMMIT", NULL, NULL, NULL) == SQLITE_OK)
            return FRIEND_OK;
        result = FRIEND_ERROR;
    }
    sqlite3_exec(db, "ROLLBACK", NULL, NULL, NULL);
    return result;
}
