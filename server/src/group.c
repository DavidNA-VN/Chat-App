/**
 * @file group.c
 * @brief Quản lý thành viên, lời mời và tin nhắn nhóm trong SQLite.
 */
#include "group.h"
#include "logger.h"

#include <string.h>

/**
 * @brief Chạy một lệnh ghi, luôn giải phóng statement trước khi trả về.
 * @param[in] sql Dùng ?1 cho nhóm, ?2 cho người thao tác, ?3 cho ID liên quan
 * và ?4 cho chuỗi. SQLite đánh số đến tham số lớn nhất trong câu lệnh.
 * @return Số dòng thay đổi, hoặc -1 nếu SQLite báo lỗi.
 */
static int execute(sqlite3 *db, const char *sql, sqlite3_int64 group_id,
                   sqlite3_int64 user_id, sqlite3_int64 other_id, const char *text) {
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK)
        return -1;

    int count = sqlite3_bind_parameter_count(stmt);
    int status = sqlite3_bind_int64(stmt, 1, group_id);
    if (status == SQLITE_OK && count >= 2)
        status = sqlite3_bind_int64(stmt, 2, user_id);
    if (status == SQLITE_OK && count >= 3)
        status = sqlite3_bind_int64(stmt, 3, other_id);
    if (status == SQLITE_OK && count >= 4)
        status = sqlite3_bind_text(stmt, 4, text, -1, SQLITE_STATIC);
    if (status == SQLITE_OK)
        status = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    return status == SQLITE_DONE ? sqlite3_changes(db) : -1;
}

/** Khóa lượt ghi trước khi kiểm tra quyền để tránh thay đổi giữa các bước. */
static int begin_group(sqlite3 *db) {
    return sqlite3_exec(db, "BEGIN IMMEDIATE", NULL, NULL, NULL);
}

/** Ghi log thành công cùng dữ liệu nhóm. Khi lỗi, rollback trước khi ghi log lỗi. */
static enum group_result finish_group(sqlite3 *db, sqlite3_int64 user_id,
                                      const char *action, enum group_result result) {
    if (result == GROUP_OK) {
        if (log_activity(db, user_id, action, 1) == 0 &&
            sqlite3_exec(db, "COMMIT", NULL, NULL, NULL) == SQLITE_OK)
            return GROUP_OK;
        result = GROUP_ERROR;
    }
    sqlite3_exec(db, "ROLLBACK", NULL, NULL, NULL);
    log_activity(db, user_id, action, 0);
    return result;
}

/** Phân biệt tài khoản ngoài nhóm, thành viên và chủ nhóm khi kiểm tra quyền. */
enum role { ROLE_ERROR = -1, NO_USER, OUTSIDE, MEMBER, OWNER };

static enum role group_role(sqlite3 *db, sqlite3_int64 group_id, sqlite3_int64 user_id) {
    const char *sql = "SELECT m.user_id, g.owner_id FROM users u "
                      "LEFT JOIN group_members m ON m.user_id=u.id AND m.group_id=? "
                      "LEFT JOIN chat_groups g ON g.id=m.group_id AND g.closed_at IS NULL WHERE u.id=?";
    sqlite3_stmt *stmt = NULL;
    int status = sqlite3_prepare_v2(db, sql, -1, &stmt, NULL);
    if (status == SQLITE_OK)
        status = sqlite3_bind_int64(stmt, 1, group_id);
    if (status == SQLITE_OK)
        status = sqlite3_bind_int64(stmt, 2, user_id);
    if (status == SQLITE_OK)
        status = sqlite3_step(stmt);

    enum role role = ROLE_ERROR;
    if (status == SQLITE_DONE)
        role = NO_USER;
    if (status == SQLITE_ROW) {
        if (sqlite3_column_type(stmt, 1) == SQLITE_NULL)
            role = OUTSIDE;
        else
            role = sqlite3_column_int64(stmt, 1) == user_id ? OWNER : MEMBER;
    }
    sqlite3_finalize(stmt);
    return role;
}

/** Chỉ cho xem các tin có ID lớn hơn mốc tham gia lần này. */
static enum group_result add_member(sqlite3 *db, sqlite3_int64 group_id,
                                    sqlite3_int64 user_id) {
    const char *sql = "INSERT INTO group_members(group_id,user_id,joined_at,history_after_id) "
                      "SELECT ?1,?2,strftime('%s','now'),COALESCE(MAX(id),0) "
                      "FROM messages WHERE group_id=?1";
    return execute(db, sql, group_id, user_id, 0, NULL) == 1 ? GROUP_OK : GROUP_ERROR;
}

enum group_result group_create(sqlite3 *db, sqlite3_int64 user_id,
                               const char *name, sqlite3_int64 *group_id) {
    if (begin_group(db) != SQLITE_OK)
        return GROUP_ERROR;
    const char *sql = "INSERT INTO chat_groups(name,owner_id,created_at) "
                      "SELECT trim(?4),?2,strftime('%s','now') "
                      "WHERE length(trim(?4)) BETWEEN 1 AND 80";
    int rows = execute(db, sql, 0, user_id, 0, name);
    if (rows != 1)
        return finish_group(db, user_id, "create_group",
                            rows == 0 ? GROUP_INVALID_NAME : GROUP_ERROR);

    sqlite3_int64 id = sqlite3_last_insert_rowid(db);
    enum group_result result = add_member(db, id, user_id);
    result = finish_group(db, user_id, "create_group", result);
    if (result == GROUP_OK)
        *group_id = id;
    return result;
}

enum group_result group_invite(sqlite3 *db, sqlite3_int64 user_id,
                               sqlite3_int64 group_id, sqlite3_int64 invitee_id) {
    if (begin_group(db) != SQLITE_OK)
        return GROUP_ERROR;
    enum role sender = group_role(db, group_id, user_id);
    enum role recipient = group_role(db, group_id, invitee_id);
    enum group_result result = GROUP_ERROR;
    if (sender == ROLE_ERROR || recipient == ROLE_ERROR)
        result = GROUP_ERROR;
    else if (sender < MEMBER)
        result = GROUP_NOT_MEMBER;
    else if (recipient == NO_USER)
        result = GROUP_USER_NOT_FOUND;
    else if (recipient >= MEMBER)
        result = GROUP_ALREADY_MEMBER;
    else {
        const char *sql = "INSERT INTO group_invites(group_id,inviter_id,invitee_id,created_at) "
                          "VALUES (?1,?2,?3,strftime('%s','now')) "
                          "ON CONFLICT(group_id,invitee_id) DO NOTHING";
        int rows = execute(db, sql, group_id, user_id, invitee_id, NULL);
        if (rows >= 0)
            result = rows ? GROUP_OK : GROUP_ALREADY_INVITED;
    }
    return finish_group(db, user_id, "invite_member", result);
}

enum group_result group_reply_invite(sqlite3 *db, sqlite3_int64 user_id,
                                     sqlite3_int64 group_id, int accept) {
    if (begin_group(db) != SQLITE_OK)
        return GROUP_ERROR;
    const char *sql = "DELETE FROM group_invites WHERE group_id=?1 AND invitee_id=?2";
    int rows = execute(db, sql, group_id, user_id, 0, NULL);
    enum group_result result = GROUP_OK;
    if (rows != 1)
        result = rows == 0 ? GROUP_NO_INVITE : GROUP_ERROR;
    else if (accept)
        result = add_member(db, group_id, user_id);
    return finish_group(db, user_id, accept ? "join_group" : "decline_invite", result);
}

/** Dọn riêng tin chờ của nhóm này khi thành viên rời hoặc bị xóa. */
static enum group_result delete_member(sqlite3 *db, sqlite3_int64 group_id,
                                       sqlite3_int64 member_id) {
    const char *sql = "DELETE FROM group_members WHERE group_id=?1 AND user_id=?2";
    int rows = execute(db, sql, group_id, member_id, 0, NULL);
    if (rows != 1)
        return rows == 0 ? GROUP_NOT_MEMBER : GROUP_ERROR;
    sql = "DELETE FROM pending_message_deliveries WHERE user_id=?2 AND "
          "message_id IN (SELECT id FROM messages WHERE group_id=?1)";
    return execute(db, sql, group_id, member_id, 0, NULL) < 0 ? GROUP_ERROR : GROUP_OK;
}

enum group_result group_remove_member(sqlite3 *db, sqlite3_int64 user_id,
                                      sqlite3_int64 group_id, sqlite3_int64 member_id) {
    if (begin_group(db) != SQLITE_OK)
        return GROUP_ERROR;
    enum role role = group_role(db, group_id, user_id);
    enum group_result result;
    if (role == ROLE_ERROR)
        result = GROUP_ERROR;
    else if (role != OWNER)
        result = GROUP_NOT_OWNER;
    else if (user_id == member_id)
        result = GROUP_TRANSFER_REQUIRED;
    else
        result = delete_member(db, group_id, member_id);
    return finish_group(db, user_id, "remove_member", result);
}

enum group_result group_leave(sqlite3 *db, sqlite3_int64 user_id,
                              sqlite3_int64 group_id, sqlite3_int64 successor_id, int *closed) {
    *closed = 0;
    if (begin_group(db) != SQLITE_OK)
        return GROUP_ERROR;
    enum role role = group_role(db, group_id, user_id);
    enum group_result result = GROUP_OK;
    if (role == ROLE_ERROR)
        result = GROUP_ERROR;
    else if (role == OWNER) {
        /* Giữ hàng chủ cuối để bảo toàn khóa ngoại và lịch sử của nhóm đã đóng. */
        const char *archive = "UPDATE chat_groups SET closed_at=CAST(strftime('%s','now') AS INTEGER) "
                              "WHERE id=?1 AND NOT EXISTS (SELECT 1 FROM group_members "
                              "WHERE group_id=?1 AND user_id<>?2)";
        int archived = execute(db, archive, group_id, user_id, 0, NULL);
        if (archived < 0)
            return finish_group(db, user_id, "leave_group", GROUP_ERROR);
        if (archived == 1) {
            const char *invites = "DELETE FROM group_invites WHERE group_id=?1";
            const char *pending = "DELETE FROM pending_message_deliveries WHERE message_id IN "
                                  "(SELECT id FROM messages WHERE group_id=?1)";
            if (execute(db, invites, group_id, 0, 0, NULL) < 0 ||
                execute(db, pending, group_id, 0, 0, NULL) < 0)
                result = GROUP_ERROR;
            result = finish_group(db, user_id, "leave_group", result);
            *closed = result == GROUP_OK;
            return result;
        }
        const char *sql = "UPDATE chat_groups SET owner_id=?3 WHERE id=?1 AND ?3<>?2 "
                          "AND EXISTS (SELECT 1 FROM group_members "
                          "WHERE group_id=?1 AND user_id=?3)";
        int rows = execute(db, sql, group_id, user_id, successor_id, NULL);
        if (rows != 1)
            result = rows == 0 ? GROUP_TRANSFER_REQUIRED : GROUP_ERROR;
    }
    if (result == GROUP_OK)
        result = delete_member(db, group_id, user_id);
    return finish_group(db, user_id, "leave_group", result);
}

/** Tạo hàng chờ cho cả người đang online để giữ tin đến khi nhận ACK. */
static enum group_result queue_deliveries(sqlite3 *db, sqlite3_int64 group_id,
                                          sqlite3_int64 user_id, sqlite3_int64 id) {
    const char *sql = "INSERT INTO pending_message_deliveries(user_id,message_id) "
                      "SELECT user_id,?3 FROM group_members WHERE group_id=?1 AND user_id<>?2";
    return execute(db, sql, group_id, user_id, id, NULL) < 0 ? GROUP_ERROR : GROUP_OK;
}

enum group_result group_send_message(sqlite3 *db, sqlite3_int64 user_id,
                                     sqlite3_int64 group_id, const char *body,
                                     sqlite3_int64 *message_id) {
    if (begin_group(db) != SQLITE_OK)
        return GROUP_ERROR;
    if (!body || !body[strspn(body, " ")] || strlen(body) > 4096)
        return finish_group(db, user_id, "group_message", GROUP_INVALID_MESSAGE);

    const char *sql = "INSERT INTO messages(group_id,sender_id,body,created_at) "
                      "SELECT ?1,?2,?4,strftime('%s','now') FROM group_members "
                      "WHERE group_id=?1 AND user_id=?2 AND EXISTS "
                      "(SELECT 1 FROM chat_groups WHERE id=?1 AND closed_at IS NULL)";
    int rows = execute(db, sql, group_id, user_id, 0, body);
    if (rows != 1)
        return finish_group(db, user_id, "group_message",
                            rows == 0 ? GROUP_NOT_MEMBER : GROUP_ERROR);

    sqlite3_int64 id = sqlite3_last_insert_rowid(db);
    enum group_result result = queue_deliveries(db, group_id, user_id, id);
    result = finish_group(db, user_id, "group_message", result);
    if (result == GROUP_OK)
        *message_id = id;
    return result;
}
