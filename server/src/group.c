/**
 * @file group.c
 * @brief Quản lý thành viên, lời mời và tin nhắn nhóm trong SQLite.
 *
 * Mỗi thao tác ghi kiểm tra quyền và cập nhật dữ liệu trong cùng giao dịch.
 */
#include "group.h"
#include "logger.h"

#include <string.h>

/**
 * @brief Chuẩn bị, gắn tham số và thực thi một lệnh ghi của nhóm.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in] sql Câu SQL có tham số cần gắn.
 * @param[in] group_id ID dùng ở vị trí ?1 nếu cần.
 * @param[in] user_id ID dùng ở vị trí ?2 nếu cần.
 * @param[in] other_id ID liên quan dùng ở vị trí ?3.
 * @param[in] text Chuỗi dùng ở vị trí ?4 nếu câu lệnh cần.
 * @return Số dòng thay đổi hoặc -1 khi SQLite báo lỗi.
 * @note Quy ước ?1 là nhóm, ?2 là người thao tác, ?3 là ID liên quan và ?4 là chuỗi. SQLite tính số vị trí đến chỉ số lớn nhất.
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

/**
 * @brief Mở giao dịch ghi trước khi kiểm tra quyền và thay đổi nhóm.
 * @param[in] db Kết nối SQLite đang mở.
 * @return SQLITE_OK khi mở được giao dịch hoặc mã lỗi SQLite.
 * @note BEGIN IMMEDIATE giữ quyền ghi trong suốt quá trình kiểm tra và cập nhật.
 */
static int begin_group(sqlite3 *db) {
    return sqlite3_exec(db, "BEGIN IMMEDIATE", NULL, NULL, NULL);
}

/**
 * @brief Ghi log thành công và commit thao tác nhóm, hoặc rollback khi gặp lỗi.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in] user_id ID tài khoản đang thao tác.
 * @param[in] action Tên thao tác cần xử lý.
 * @param[in] result Kết quả nghiệp vụ nhóm.
 * @return GROUP_OK sau commit, mã lỗi nghiệp vụ ban đầu hoặc GROUP_ERROR khi ghi log hay commit thất bại.
 * @note Log thất bại được ghi sau rollback để tách khỏi giao dịch vừa hủy.
 */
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

/**
 * @brief Tra vai trò của tài khoản trong nhóm đang mở.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in] group_id ID nhóm cần xử lý.
 * @param[in] user_id ID tài khoản đang thao tác.
 * @return NO_USER, OUTSIDE, MEMBER, OWNER hoặc ROLE_ERROR khi truy vấn lỗi.
 * @note LEFT JOIN giữ tài khoản ngoài nhóm. Với nhóm đã đóng, cột owner_id trong kết quả là NULL.
 */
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

/**
 * @brief Thêm thành viên và đặt mốc lịch sử tại lần tham gia này.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in] group_id ID nhóm cần xử lý.
 * @param[in] user_id ID người mới tham gia nhóm.
 * @return GROUP_OK nếu thêm đúng một hàng, GROUP_ERROR nếu thất bại.
 * @note Chỉ các tin có ID lớn hơn history_after_id được phép xem. Nhóm chưa có tin dùng mốc 0.
 */
static enum group_result add_member(sqlite3 *db, sqlite3_int64 group_id,
                                    sqlite3_int64 user_id) {
    const char *sql = "INSERT INTO group_members(group_id,user_id,joined_at,history_after_id) "
                      "SELECT ?1,?2,strftime('%s','now'),COALESCE(MAX(id),0) "
                      "FROM messages WHERE group_id=?1";
    return execute(db, sql, group_id, user_id, 0, NULL) == 1 ? GROUP_OK : GROUP_ERROR;
}

/**
 * @brief Tạo nhóm và thêm người tạo làm thành viên đầu tiên.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in] user_id ID tài khoản đang thao tác.
 * @param[in] name Tên nhóm dài 1 đến 80 ký tự sau khi bỏ dấu cách hai đầu.
 * @param[out] group_id Nhận ID nhóm sau khi commit thành công.
 * @return GROUP_OK sau commit, GROUP_INVALID_NAME nếu tên sai, GROUP_ERROR khi lưu thất bại.
 * @note Khóa ngoại của chủ nhóm được kiểm tra lúc commit, sau khi đã có dòng thành viên.
 */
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

    /* Lấy ID ngay sau INSERT để các lệnh ghi tiếp theo không thay đổi giá trị này. */
    sqlite3_int64 id = sqlite3_last_insert_rowid(db);
    enum group_result result = add_member(db, id, user_id);
    result = finish_group(db, user_id, "create_group", result);
    if (result == GROUP_OK)
        *group_id = id;
    return result;
}

/**
 * @brief Kiểm tra tư cách người mời và lưu lời mời cho tài khoản ngoài nhóm.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in] user_id ID tài khoản đang thao tác.
 * @param[in] group_id ID nhóm cần xử lý.
 * @param[in] invitee_id ID người được mời.
 * @return GROUP_OK khi lưu thành công hoặc mã lỗi quyền, tài khoản, lời mời trùng hay lỗi lưu trữ.
 * @note Mỗi cặp nhóm và người nhận chỉ có một lời mời đang chờ.
 */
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

/**
 * @brief Xóa lời mời của người nhận và thêm thành viên nếu được chấp nhận.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in] user_id ID tài khoản đang thao tác.
 * @param[in] group_id ID nhóm cần xử lý.
 * @param[in] accept Khác 0 để chấp nhận, bằng 0 để từ chối.
 * @return GROUP_OK khi hoàn tất, GROUP_NO_INVITE nếu thiếu lời mời, GROUP_ERROR khi ghi lỗi.
 * @note Nếu thêm thành viên thất bại, rollback khôi phục lời mời vừa xóa.
 */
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

/**
 * @brief Xóa tư cách thành viên và dọn lượt giao tin của người đó trong nhóm.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in] group_id ID nhóm cần xử lý.
 * @param[in] member_id ID thành viên cần xóa.
 * @return GROUP_OK khi hoàn tất, GROUP_NOT_MEMBER nếu không có thành viên, GROUP_ERROR nếu SQLite lỗi.
 * @note Bên gọi quản lý giao dịch. Điều kiện xóa hàng chờ giới hạn cả người nhận và nhóm.
 */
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

/**
 * @brief Kiểm tra quyền chủ nhóm trước khi xóa một thành viên khác.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in] user_id ID tài khoản đang thao tác.
 * @param[in] group_id ID nhóm cần xử lý.
 * @param[in] member_id ID thành viên cần xóa.
 * @return GROUP_OK khi thành công hoặc mã lỗi quyền, thành viên, chuyển quyền hay lưu trữ.
 * @note Chủ nhóm muốn tự rời phải dùng group_leave().
 */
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

/**
 * @brief Rời nhóm, chuyển quyền cho thành viên khác hoặc đóng nhóm khi chủ là người cuối.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in] user_id ID tài khoản đang thao tác.
 * @param[in] group_id ID nhóm cần xử lý.
 * @param[in] successor_id ID người kế nhiệm, dùng 0 khi không có người kế nhiệm.
 * @param[out] closed Nhận 1 nếu nhóm được đóng thành công, 0 trong các trường hợp còn lại.
 * @return GROUP_OK sau commit, GROUP_TRANSFER_REQUIRED nếu cần người kế nhiệm hợp lệ hoặc mã lỗi thành viên, lưu trữ.
 * @note Khi đóng nhóm, giữ lịch sử và dòng chủ cuối để thỏa khóa ngoại. Dọn lời mời và lượt giao chờ trong cùng giao dịch.
 */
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
        /* Nếu còn thành viên khác, UPDATE tác động 0 dòng và chuyển sang bước chọn người kế nhiệm. */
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
        /* Chuyển quyền trước khi xóa dòng thành viên của chủ cũ. */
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

/**
 * @brief Tạo lượt chờ giao tin cho từng thành viên ngoài người gửi.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in] group_id ID nhóm cần xử lý.
 * @param[in] user_id ID người gửi cần loại khỏi danh sách nhận.
 * @param[in] id ID tin vừa chèn vào messages.
 * @return GROUP_OK nếu câu lệnh chạy xong, GROUP_ERROR nếu gặp lỗi.
 * @note Nhóm chỉ có người gửi vẫn hợp lệ dù không phát sinh lượt giao.
 */
static enum group_result queue_deliveries(sqlite3 *db, sqlite3_int64 group_id,
                                          sqlite3_int64 user_id, sqlite3_int64 id) {
    const char *sql = "INSERT INTO pending_message_deliveries(user_id,message_id) "
                      "SELECT user_id,?3 FROM group_members WHERE group_id=?1 AND user_id<>?2";
    return execute(db, sql, group_id, user_id, id, NULL) < 0 ? GROUP_ERROR : GROUP_OK;
}

/**
 * @brief Kiểm tra tư cách thành viên, lưu tin nhóm và tạo lượt giao trong cùng giao dịch.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in] user_id ID tài khoản đang thao tác.
 * @param[in] group_id ID nhóm cần xử lý.
 * @param[in] body Nội dung tin nhắn UTF-8, tối đa 4096 byte.
 * @param[out] message_id Nhận ID tin sau khi lưu thành công.
 * @return GROUP_OK sau commit, GROUP_INVALID_MESSAGE khi nội dung sai, GROUP_NOT_MEMBER khi thiếu quyền, GROUP_ERROR khi ghi lỗi.
 * @note INSERT SELECT chỉ chèn khi nhóm đang mở và người gửi thuộc nhóm. ID tin được trả sau khi commit.
 */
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

    /* Lấy ID ngay sau INSERT để các lệnh ghi tiếp theo không thay đổi giá trị này. */
    sqlite3_int64 id = sqlite3_last_insert_rowid(db);
    enum group_result result = queue_deliveries(db, group_id, user_id, id);
    result = finish_group(db, user_id, "group_message", result);
    if (result == GROUP_OK)
        *message_id = id;
    return result;
}
