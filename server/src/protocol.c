/**
 * @file protocol.c
 * @brief Xử lý yêu cầu JSON và tạo phản hồi cho client.
 *
 * Lấy danh tính từ phiên của socket, kiểm tra dữ liệu rồi gọi hàm nghiệp vụ.
 * Các hàm trả json_t * chuyển quyền sở hữu phản hồi cho bên gọi.
 */
#include "protocol.h"
#include "auth.h"
#include "group.h"
#include "private_message.h"
#include "friend.h"
#include "logger.h"
#include <jansson.h>
#include <stdio.h>
#include <string.h>

/**
 * @brief Tạo phản hồi lỗi để client ghép với yêu cầu tương ứng.
 * @param[in] id ID yêu cầu hoặc JSON null khi không xác định được ID.
 * @param[in] code Mã lỗi để client xử lý.
 * @param[in] message Thông báo lỗi gửi cho client.
 * @return Đối tượng JSON có ok bằng false hoặc NULL nếu tạo thất bại.
 * @note Giữ tham chiếu riêng tới id. Khi chưa xác định được ID yêu cầu, dùng JSON null.
 */
static json_t *error_response(json_t *id, const char *code, const char *message) {
    return json_pack("{s:s,s:O,s:b,s:{s:s,s:s}}",
                     "type", "response", "id", id, "ok", 0,
                     "error", "code", code, "message", message);
}

/**
 * @brief Đóng gói dữ liệu trả về cho yêu cầu thành công.
 * @param[in] id ID yêu cầu để ghép phản hồi.
 * @param[in] data Dữ liệu JSON chuyển quyền sở hữu cho phản hồi.
 * @return Đối tượng JSON có ok bằng true hoặc NULL nếu tạo thất bại.
 * @note json_pack() nhận quyền sở hữu data theo định dạng o.
 */
static json_t *success_response(json_t *id, json_t *data) {
    return json_pack("{s:s,s:O,s:b,s:o}", "type", "response",
                     "id", id, "ok", 1, "data", data);
}

/**
 * @brief Đọc tên đăng nhập và mật khẩu, gọi auth_register() rồi ghi log.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in] id ID yêu cầu để ghép phản hồi.
 * @param[in] data Chứa username và password.
 * @return Phản hồi chứa ID và username hoặc lỗi đăng ký.
 * @note Mật khẩu chỉ được dùng để xác thực đầu vào và tạo chuỗi băm.
 */
static json_t *register_user(sqlite3 *db, json_t *id, json_t *data) {
    const char *username = json_string_value(json_object_get(data, "username"));
    const char *password = json_string_value(json_object_get(data, "password"));
    sqlite3_int64 user_id = 0;
    enum register_result result = auth_register(db, username, password, &user_id);
    /* Lỗi ghi log không làm thay đổi kết quả đăng ký đã lưu. */
    if (log_activity(db, user_id, "register", result == REGISTER_OK) < 0)
        fprintf(stderr, "Cannot log register: %s\n", sqlite3_errmsg(db));

    switch (result) {
    case REGISTER_OK:
        return success_response(id, json_pack("{s:I,s:s}", "user_id",
                                (json_int_t)user_id, "username", username));
    case REGISTER_INVALID_USERNAME:
        return error_response(id, "INVALID_USERNAME", "Tên đăng nhập không hợp lệ.");
    case REGISTER_INVALID_PASSWORD:
        return error_response(id, "INVALID_PASSWORD", "Mật khẩu cần từ 8 đến 128 byte.");
    case REGISTER_USERNAME_TAKEN:
        return error_response(id, "USERNAME_TAKEN", "Tên đăng nhập đã được sử dụng.");
    default:
        return error_response(id, "INTERNAL_ERROR", "Không thể tạo tài khoản lúc này.");
    }
}

/**
 * @brief Tìm slot đang giữ phiên đăng nhập của tài khoản.
 * @param[in] sessions Bảng phiên theo slot socket.
 * @param[in] user_id ID tài khoản cần tra trạng thái.
 * @return Chỉ số slot từ 1 đến MAX_CLIENTS hoặc 0 khi không có phiên.
 */
int session_find(const struct sessions *sessions, sqlite3_int64 user_id) {
    if (user_id != 0) {
        for (int i = 1; i <= MAX_CLIENTS; i++)
            if (sessions->user_id[i] == user_id)
                return i;
    }
    return 0;
}

/**
 * @brief Tháo liên kết trò chuyện ở cả hai slot.
 * @param[in,out] sessions Bảng phiên theo slot socket.
 * @param[in] slot Chỉ số kết nối trong bảng phiên, từ 1 đến MAX_CLIENTS.
 * @return Slot đối phương trước khi tháo liên kết hoặc 0 nếu chưa có phiên chat.
 * @note Bên gọi dùng slot trả về để thông báo kết thúc phiên. Phiên đăng nhập vẫn còn.
 */
int session_end_chat(struct sessions *sessions, int slot) {
    int peer = sessions->chat_peer[slot];
    sessions->chat_peer[slot] = 0;
    if (peer)
        sessions->chat_peer[peer] = 0;
    return peer;
}

/**
 * @brief Xác minh tài khoản rồi gắn ID người dùng vào socket.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in,out] sessions Bảng phiên theo slot socket.
 * @param[in] slot Chỉ số kết nối trong bảng phiên, từ 1 đến MAX_CLIENTS.
 * @param[in] id ID yêu cầu để ghép phản hồi.
 * @param[in] data Chứa username và password.
 * @return Phản hồi chứa user_id và username hoặc lỗi đăng nhập.
 * @note Kiểm tra mật khẩu trước khi báo tài khoản đang online. Đặt lại last_queued để giao tin còn chờ.
 */
static json_t *login_user(sqlite3 *db, struct sessions *sessions, int slot,
                          json_t *id, json_t *data) {
    if (sessions->user_id[slot])
        return error_response(id, "ALREADY_LOGGED_IN", "Kết nối đã đăng nhập.");

    const char *username = json_string_value(json_object_get(data, "username"));
    const char *password = json_string_value(json_object_get(data, "password"));
    if (!username || !password || !*username || !*password)
        return error_response(id, "INVALID_REQUEST", "Cần tên đăng nhập và mật khẩu.");

    sqlite3_int64 user_id;
    enum login_result result = auth_login(db, username, password, &user_id);
    if (result == LOGIN_ERROR)
        return error_response(id, "INTERNAL_ERROR", "Không thể đăng nhập lúc này.");
    if (result == LOGIN_INVALID)
        return error_response(id, "INVALID_CREDENTIALS", "Sai tên đăng nhập hoặc mật khẩu.");
    if (session_find(sessions, user_id))
        return error_response(id, "ACCOUNT_ONLINE", "Tài khoản đang đăng nhập ở nơi khác.");

    sessions->last_queued[slot] = 0;
    sessions->user_id[slot] = user_id;
    return success_response(id, json_pack("{s:I,s:s}", "user_id",
                            (json_int_t)user_id, "username", username));
}

/**
 * @brief Thu hồi phiên đăng nhập trên socket gửi yêu cầu.
 * @param[in,out] sessions Bảng phiên theo slot socket.
 * @param[in] slot Chỉ số kết nối trong bảng phiên, từ 1 đến MAX_CLIENTS.
 * @param[in] id ID yêu cầu để ghép phản hồi.
 * @return Phản hồi thành công hoặc lỗi khi chưa đăng nhập.
 * @note Vòng lặp server so sánh trạng thái trước và sau để kết thúc chat và báo offline.
 */
static json_t *logout_user(struct sessions *sessions, int slot, json_t *id) {
    if (!sessions->user_id[slot])
        return error_response(id, "NOT_AUTHENTICATED", "Bạn chưa đăng nhập.");

    sessions->user_id[slot] = 0;
    return success_response(id, json_object());
}

/**
 * @brief Đọc hồ sơ của tài khoản trong phiên hiện tại.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in] actor ID tài khoản thực hiện yêu cầu.
 * @param[in] id ID yêu cầu để ghép phản hồi.
 * @return Phản hồi chứa ID, tên đăng nhập, tên hiển thị và thời điểm tạo hoặc lỗi truy vấn.
 * @note Nếu chưa đặt tên hiển thị, dùng username.
 */
static json_t *get_profile(sqlite3 *db, sqlite3_int64 actor, json_t *id) {
    const char *sql = "SELECT username, COALESCE(display_name, username), created_at "
                      "FROM users WHERE id=?";
    sqlite3_stmt *stmt = NULL;
    int status = sqlite3_prepare_v2(db, sql, -1, &stmt, NULL);
    if (status == SQLITE_OK)
        status = sqlite3_bind_int64(stmt, 1, actor);
    if (status == SQLITE_OK)
        status = sqlite3_step(stmt);

    json_t *profile = NULL;
    if (status == SQLITE_ROW)
        profile = json_pack("{s:I,s:s,s:s,s:I}", "user_id", (json_int_t)actor,
                            "username", (const char *)sqlite3_column_text(stmt, 0),
                            "display_name", (const char *)sqlite3_column_text(stmt, 1),
                            "created_at", (json_int_t)sqlite3_column_int64(stmt, 2));
    sqlite3_finalize(stmt);
    if (!profile)
        return error_response(id, "INTERNAL_ERROR", "Không thể tải hồ sơ.");
    return success_response(id, profile);
}

/**
 * @brief Kiểm tra phiên và điều phối yêu cầu xem hồ sơ, đổi tên hoặc đổi mật khẩu.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in] actor ID tài khoản thực hiện yêu cầu.
 * @param[in] action Tên lệnh đã được dispatch() chọn.
 * @param[in] id ID yêu cầu để ghép phản hồi.
 * @param[in] data Đối tượng data trong yêu cầu JSON.
 * @return Phản hồi theo thao tác hoặc lỗi xác thực, dữ liệu hay lưu trữ.
 * @note Chỉ cập nhật các trường được phép. Log chỉ ghi tên thao tác và kết quả.
 */
static json_t *manage_account(sqlite3 *db, sqlite3_int64 actor, const char *action,
                              json_t *id, json_t *data) {
    if (!actor)
        return error_response(id, "NOT_AUTHENTICATED", "Bạn chưa đăng nhập.");

    if (strcmp(action, "get_profile") == 0) {
        if (json_object_size(data) != 0)
            return error_response(id, "INVALID_REQUEST", "get_profile yêu cầu data rỗng.");
        return get_profile(db, actor, id);
    }

    enum account_result result;
    const char *name = NULL;
    if (strcmp(action, "update_profile") == 0) {
        if (json_unpack(data, "{s:s!}", "display_name", &name) < 0)
            return error_response(id, "INVALID_REQUEST", "Chỉ được cập nhật display_name.");
        result = auth_update_profile(db, actor, name);
    } else {
        const char *current, *replacement;
        if (json_unpack(data, "{s:s,s:s!}", "current_password", &current,
                        "new_password", &replacement) < 0)
            return error_response(id, "INVALID_REQUEST", "Cần mật khẩu hiện tại và mật khẩu mới.");
        result = auth_change_password(db, actor, current, replacement);
    }

    if (log_activity(db, actor, action, result == ACCOUNT_OK) < 0)
        fprintf(stderr, "Cannot log %s: %s\n", action, sqlite3_errmsg(db));
    switch (result) {
    case ACCOUNT_OK:
        return success_response(id, name ? json_pack("{s:s}", "display_name", name)
                                         : json_object());
    case ACCOUNT_INVALID_NAME:
        return error_response(id, "INVALID_DISPLAY_NAME",
                              "Tên hiển thị cần 1–64 ký tự, không có khoảng trắng ở hai đầu.");
    case ACCOUNT_WRONG_PASSWORD:
        return error_response(id, "INVALID_CREDENTIALS", "Mật khẩu hiện tại không đúng.");
    case ACCOUNT_INVALID_PASSWORD:
        return error_response(id, "INVALID_PASSWORD", "Mật khẩu mới cần từ 8 đến 128 byte.");
    default:
        return error_response(id, "INTERNAL_ERROR", "Không thể cập nhật tài khoản.");
    }
}

/**
 * @brief Tạo nhóm cho tài khoản đang đăng nhập.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in] user_id ID tài khoản đang thao tác.
 * @param[in] id ID yêu cầu để ghép phản hồi.
 * @param[in] data Đối tượng data trong yêu cầu JSON.
 * @return Phản hồi chứa group_id hoặc lỗi tạo nhóm.
 * @note Người tạo được lấy từ phiên, trở thành chủ nhóm sau khi giao dịch hoàn tất.
 */
static json_t *create_group(sqlite3 *db, sqlite3_int64 user_id, json_t *id,
                            json_t *data) {
    if (!user_id)
        return error_response(id, "NOT_AUTHENTICATED", "Bạn chưa đăng nhập.");

    const char *name = json_string_value(json_object_get(data, "name"));
    sqlite3_int64 group_id;
    switch (group_create(db, user_id, name, &group_id)) {
    case GROUP_OK:
        return success_response(id, json_pack("{s:I}", "group_id", (json_int_t)group_id));
    case GROUP_INVALID_NAME:
        return error_response(id, "INVALID_GROUP_NAME", "Tên nhóm cần từ 1 đến 80 ký tự.");
    default:
        return error_response(id, "INTERNAL_ERROR", "Không thể tạo nhóm lúc này.");
    }
}

/**
 * @brief Đọc trường ID dương trong dữ liệu JSON.
 * @param[in] data Đối tượng JSON chứa trường cần đọc.
 * @param[in] key Tên trường cần đọc.
 * @return ID hợp lệ hoặc 0 khi thiếu, sai kiểu hay ngoài miền số nguyên an toàn của TypeScript.
 */
static sqlite3_int64 read_id(json_t *data, const char *key) {
    json_int_t id = json_integer_value(json_object_get(data, key));
    return id > 0 && id <= 9007199254740991LL ? id : 0;
}

/**
 * @brief Chuyển mã nghiệp vụ nhóm thành phản hồi cho client.
 * @param[in] id ID yêu cầu để ghép phản hồi.
 * @param[in] result Kết quả nghiệp vụ nhóm.
 * @return Phản hồi thành công với data rỗng hoặc mã lỗi tương ứng.
 */
static json_t *group_response(json_t *id, enum group_result result) {
    switch (result) {
    case GROUP_OK:
        return success_response(id, json_object());
    case GROUP_NOT_MEMBER:
        return error_response(id, "NOT_MEMBER", "Người dùng chưa là thành viên nhóm.");
    case GROUP_NOT_OWNER:
        return error_response(id, "NOT_OWNER", "Chỉ chủ nhóm được xóa thành viên.");
    case GROUP_ALREADY_MEMBER:
        return error_response(id, "ALREADY_MEMBER", "Người dùng đã là thành viên.");
    case GROUP_ALREADY_INVITED:
        return error_response(id, "ALREADY_INVITED", "Lời mời đang chờ trả lời.");
    case GROUP_NO_INVITE:
        return error_response(id, "NO_INVITE", "Không tìm thấy lời mời.");
    case GROUP_USER_NOT_FOUND:
        return error_response(id, "USER_NOT_FOUND", "Không tìm thấy tài khoản.");
    case GROUP_TRANSFER_REQUIRED:
        return error_response(id, "TRANSFER_REQUIRED", "Chủ nhóm cần chuyển quyền trước khi rời.");
    default:
        return error_response(id, "INTERNAL_ERROR", "Không thể cập nhật nhóm lúc này.");
    }
}

/**
 * @brief Tra ID người được mời theo tên đăng nhập chính xác.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in] username Tên đăng nhập kết thúc bằng NUL.
 * @param[out] user_id ID tài khoản đang thao tác.
 * @return 1 nếu truy vấn hoàn tất, 0 khi SQLite lỗi.
 * @note Nếu tên không tồn tại, truy vấn vẫn thành công và user_id nhận 0.
 */
static int find_invitee(sqlite3 *db, const char *username, sqlite3_int64 *user_id) {
    sqlite3_stmt *stmt = NULL;
    int status = sqlite3_prepare_v2(db, "SELECT id FROM users WHERE username=?", -1,
                                   &stmt, NULL);
    if (status == SQLITE_OK)
        status = sqlite3_bind_text(stmt, 1, username, -1, SQLITE_STATIC);
    if (status == SQLITE_OK)
        status = sqlite3_step(stmt);
    *user_id = status == SQLITE_ROW ? sqlite3_column_int64(stmt, 0) : 0;
    sqlite3_finalize(stmt);
    return status == SQLITE_ROW || status == SQLITE_DONE;
}

/**
 * @brief Xử lý lời mời, phản hồi lời mời, xóa thành viên và rời nhóm.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in] user_id ID tài khoản đang thao tác.
 * @param[in] action Tên lệnh đã được dispatch() chọn.
 * @param[in] id ID yêu cầu để ghép phản hồi.
 * @param[in] data Chứa group_id và tham số của thao tác thành viên.
 * @param[in,out] event Thông tin sự kiện chuyển cho vòng lặp socket.
 * @return Phản hồi thành công hoặc lỗi dữ liệu, quyền hay nghiệp vụ nhóm.
 * @note Chỉ đặt trường sự kiện sau khi giao dịch thành công. Vòng lặp socket dùng thông tin này để báo cho các phiên liên quan.
 */
static json_t *manage_group(sqlite3 *db, sqlite3_int64 user_id, const char *action,
                            json_t *id, json_t *data, struct protocol_event *event) {
    if (!user_id)
        return error_response(id, "NOT_AUTHENTICATED", "Bạn chưa đăng nhập.");

    sqlite3_int64 group_id = read_id(data, "group_id");
    if (!group_id)
        return error_response(id, "INVALID_REQUEST", "group_id phải là ID hợp lệ.");

    if (strcmp(action, "invite_member") == 0) {
        sqlite3_int64 invitee_id = read_id(data, "invitee_id");
        /* Chấp nhận một trong hai cách định danh người nhận lời mời. */
        if (json_object_get(data, "invitee_username")) {
            const char *username = json_string_value(json_object_get(data, "invitee_username"));
            if (!username || !*username || json_object_get(data, "invitee_id"))
                return error_response(id, "INVALID_REQUEST", "Hãy gửi một tên đăng nhập hợp lệ.");
            if (!find_invitee(db, username, &invitee_id))
                return group_response(id, GROUP_ERROR);
        } else if (!invitee_id) {
            return error_response(id, "INVALID_REQUEST", "Cần tên đăng nhập hoặc ID người nhận.");
        }
        enum group_result result = group_invite(db, user_id, group_id, invitee_id);
        if (result == GROUP_OK)
            event->group_invitee_id = invitee_id;
        return group_response(id, result);
    }
    if (strcmp(action, "reply_group_invite") == 0) {
        json_t *accept = json_object_get(data, "accept");
        if (!json_is_boolean(accept))
            return error_response(id, "INVALID_REQUEST", "accept phải là true hoặc false.");
        enum group_result result = group_reply_invite(db, user_id, group_id, json_is_true(accept));
        if (result == GROUP_OK && json_is_true(accept)) {
            event->changed_group_id = group_id;
            event->changed_member_id = user_id;
            event->group_change = "joined";
        }
        return group_response(id, result);
    }
    if (strcmp(action, "remove_member") == 0) {
        sqlite3_int64 member_id = read_id(data, "member_id");
        if (!member_id)
            return error_response(id, "INVALID_REQUEST", "member_id phải là ID hợp lệ.");
        enum group_result result = group_remove_member(db, user_id, group_id, member_id);
        if (result == GROUP_OK) {
            event->changed_group_id = group_id;
            event->changed_member_id = member_id;
            event->group_change = "removed";
        }
        return group_response(id, result);
    }

    /* Thành viên thường có thể bỏ qua người kế nhiệm khi rời nhóm. */
    sqlite3_int64 successor_id = read_id(data, "successor_id");
    if (json_object_get(data, "successor_id") && !successor_id)
        return error_response(id, "INVALID_REQUEST", "successor_id phải là ID hợp lệ.");
    int closed;
    enum group_result result = group_leave(db, user_id, group_id, successor_id, &closed);
    if (result == GROUP_OK) {
        event->changed_group_id = group_id;
        event->changed_member_id = user_id;
        event->group_change = closed ? "closed" : "left";
    }
    return group_response(id, result);
}

/**
 * @brief Đọc nội dung tin nhóm và gọi group_send_message() với ID người gửi từ phiên.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in] user_id ID tài khoản đang thao tác.
 * @param[in] id ID yêu cầu để ghép phản hồi.
 * @param[in] data Chứa group_id và body của tin nhóm.
 * @param[out] message_id Nhận ID tin sau khi lưu thành công.
 * @return Phản hồi chứa message_id và trạng thái stored hoặc lỗi gửi tin.
 * @note stored xác nhận server đã lưu tin. Người nhận gửi ACK ở bước riêng.
 */
static json_t *send_group_message(sqlite3 *db, sqlite3_int64 user_id, json_t *id,
                                  json_t *data, sqlite3_int64 *message_id) {
    if (!user_id)
        return error_response(id, "NOT_AUTHENTICATED", "Bạn chưa đăng nhập.");

    sqlite3_int64 group_id = read_id(data, "group_id");
    if (!group_id)
        return error_response(id, "INVALID_REQUEST", "group_id phải là ID hợp lệ.");

    const char *body = json_string_value(json_object_get(data, "body"));
    enum group_result result = group_send_message(db, user_id, group_id, body, message_id);
    if (result == GROUP_INVALID_MESSAGE)
        return error_response(id, "INVALID_MESSAGE", "Tin nhắn cần từ 1 đến 4096 byte.");
    if (result != GROUP_OK)
        return group_response(id, result);
    return success_response(id, json_pack("{s:I,s:s}", "message_id", (json_int_t)*message_id,
                                          "status", "stored"));
}

/**
 * @brief Lấy danh sách bạn bè hoặc lời mời kết bạn đến của phiên.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in] sessions Bảng phiên theo slot socket.
 * @param[in] slot Chỉ số kết nối trong bảng phiên, từ 1 đến MAX_CLIENTS.
 * @param[in] id ID yêu cầu để ghép phản hồi.
 * @param[in] data Chứa after_id nếu tải trang tiếp theo.
 * @param[in] requests Khác 0 để lấy lời mời đến, bằng 0 để lấy bạn bè.
 * @return Phản hồi có tối đa 100 mục và next_after_id hoặc lỗi truy vấn.
 * @note Tra cả hai chiều của friendships. Trạng thái online lấy từ phiên hiện tại của từng người bạn.
 */
static json_t *list_contacts(sqlite3 *db, const struct sessions *sessions, int slot,
                            json_t *id, json_t *data, int requests) {
    sqlite3_int64 user_id = sessions->user_id[slot];
    if (!user_id)
        return error_response(id, "NOT_AUTHENTICATED", "Bạn chưa đăng nhập.");

    sqlite3_int64 after_id = read_id(data, "after_id");
    if (json_object_get(data, "after_id") && !after_id)
        return error_response(id, "INVALID_REQUEST", "after_id phải là ID hợp lệ.");

    const char *sql = requests
        ? "SELECT u.id, u.username FROM friend_requests r JOIN users u "
          "ON u.id=r.requester_id WHERE r.recipient_id=?1 AND u.id>?2 "
          "ORDER BY u.id LIMIT 101"
        : "SELECT u.id, u.username FROM users u JOIN ("
          "SELECT user_high_id AS id FROM friendships WHERE user_low_id=?1 "
          "UNION ALL SELECT user_low_id FROM friendships WHERE user_high_id=?1"
          ") f ON f.id=u.id WHERE u.id>?2 ORDER BY u.id LIMIT 101";
    sqlite3_stmt *stmt = NULL;
    json_t *items = json_array();
    int status = items ? sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) : SQLITE_NOMEM;
    if (status == SQLITE_OK)
        status = sqlite3_bind_int64(stmt, 1, user_id);
    if (status == SQLITE_OK)
        status = sqlite3_bind_int64(stmt, 2, after_id);

    sqlite3_int64 last_id = 0;
    if (status == SQLITE_OK) {
        while ((status = sqlite3_step(stmt)) == SQLITE_ROW) {
            /* Hàng thứ 101 chỉ báo còn trang. Trả ID cuối đã đưa vào mảng làm mốc. */
            if (json_array_size(items) == 100)
                break;
            last_id = sqlite3_column_int64(stmt, 0);
            const char *name = (const char *)sqlite3_column_text(stmt, 1);
            json_t *friend = requests
                ? json_pack("{s:I,s:s}", "requester_id", (json_int_t)last_id, "username", name)
                : json_pack("{s:I,s:s,s:b}", "user_id", (json_int_t)last_id,
                            "username", name, "online", session_find(sessions, last_id) != 0);
            if (!friend || json_array_append_new(items, friend) < 0) {
                status = SQLITE_NOMEM;
                break;
            }
        }
    }
    sqlite3_finalize(stmt);
    if (status != SQLITE_DONE && status != SQLITE_ROW) {
        json_decref(items);
        return error_response(id, "INTERNAL_ERROR", "Không thể tải danh sách.");
    }

    json_t *next = status == SQLITE_ROW ? json_integer(last_id) : json_null();
    if (!next) {
        json_decref(items);
        return NULL;
    }
    return success_response(id, json_pack("{s:o,s:o}", requests ? "requests" : "friends",
                                          items, "next_after_id", next));
}

/**
 * @brief Liệt kê nhóm đang mở mà tài khoản tham gia.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in] user_id ID tài khoản đang thao tác.
 * @param[in] id ID yêu cầu để ghép phản hồi.
 * @param[in] data Chứa after_id nếu tải trang tiếp theo.
 * @return Phản hồi có tối đa 100 nhóm và next_after_id hoặc lỗi truy vấn.
 * @note Đọc thêm một dòng để biết còn trang sau. Mốc tiếp theo là ID cuối đã trả về.
 */
static json_t *list_groups(sqlite3 *db, sqlite3_int64 user_id, json_t *id, json_t *data) {
    if (!user_id)
        return error_response(id, "NOT_AUTHENTICATED", "Bạn chưa đăng nhập.");

    sqlite3_int64 after_id = read_id(data, "after_id");
    if (json_object_get(data, "after_id") && !after_id)
        return error_response(id, "INVALID_REQUEST", "after_id phải là ID hợp lệ.");

    const char *sql = "SELECT g.id, g.name, g.owner_id FROM group_members m "
                      "JOIN chat_groups g ON g.id=m.group_id "
                      "WHERE m.user_id=?1 AND g.id>?2 AND g.closed_at IS NULL ORDER BY g.id LIMIT 101";
    sqlite3_stmt *stmt = NULL;
    json_t *groups = json_array();
    int status = groups ? sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) : SQLITE_NOMEM;
    if (status == SQLITE_OK)
        status = sqlite3_bind_int64(stmt, 1, user_id);
    if (status == SQLITE_OK)
        status = sqlite3_bind_int64(stmt, 2, after_id);

    sqlite3_int64 last_id = 0;
    if (status == SQLITE_OK) {
        while ((status = sqlite3_step(stmt)) == SQLITE_ROW) {
            if (json_array_size(groups) == 100)
                break;
            last_id = sqlite3_column_int64(stmt, 0);
            json_t *group = json_pack("{s:I,s:s,s:I}", "group_id", (json_int_t)last_id,
                "name", (const char *)sqlite3_column_text(stmt, 1),
                "owner_id", (json_int_t)sqlite3_column_int64(stmt, 2));
            if (!group || json_array_append_new(groups, group) < 0) {
                status = SQLITE_NOMEM;
                break;
            }
        }
    }
    sqlite3_finalize(stmt);
    if (status != SQLITE_DONE && status != SQLITE_ROW) {
        json_decref(groups);
        return error_response(id, "INTERNAL_ERROR", "Không thể lấy danh sách nhóm.");
    }
    return success_response(id, json_pack("{s:o,s:o}", "groups", groups,
        "next_after_id", status == SQLITE_ROW ? json_integer(last_id) : json_null()));
}

/**
 * @brief Kiểm tra quyền xem và liệt kê thành viên của nhóm.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in] actor ID tài khoản thực hiện yêu cầu.
 * @param[in] id ID yêu cầu để ghép phản hồi.
 * @param[in] data Chứa group_id và after_id nếu tải trang tiếp theo.
 * @return Phản hồi có tối đa 50 thành viên và next_after_id hoặc lỗi quyền, truy vấn.
 * @note LEFT JOIN phân biệt người ngoài nhóm với thành viên đã đọc hết danh sách. Cờ owner xác định chủ nhóm.
 */
static json_t *list_group_members(sqlite3 *db, sqlite3_int64 actor, json_t *id, json_t *data) {
    if (!actor)
        return error_response(id, "NOT_AUTHENTICATED", "Bạn chưa đăng nhập.");
    sqlite3_int64 group_id = read_id(data, "group_id");
    sqlite3_int64 after_id = read_id(data, "after_id");
    if (!group_id || (json_object_get(data, "after_id") && !after_id))
        return error_response(id, "INVALID_REQUEST", "Nhóm hoặc mốc phân trang không hợp lệ.");

    const char *sql = "SELECT u.id,u.username,COALESCE(u.display_name,u.username),g.owner_id "
                      "FROM group_members a JOIN chat_groups g ON g.id=a.group_id "
                      "LEFT JOIN group_members m ON m.group_id=g.id AND m.user_id>?3 "
                      "LEFT JOIN users u ON u.id=m.user_id "
                      "WHERE a.group_id=?1 AND a.user_id=?2 AND g.closed_at IS NULL "
                      "ORDER BY m.user_id LIMIT 51";
    sqlite3_stmt *stmt = NULL;
    json_t *members = json_array();
    int status = members ? sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) : SQLITE_NOMEM;
    if (status == SQLITE_OK) status = sqlite3_bind_int64(stmt, 1, group_id);
    if (status == SQLITE_OK) status = sqlite3_bind_int64(stmt, 2, actor);
    if (status == SQLITE_OK) status = sqlite3_bind_int64(stmt, 3, after_id);
    if (status == SQLITE_OK) status = sqlite3_step(stmt);
    if (status == SQLITE_DONE) {
        sqlite3_finalize(stmt);
        json_decref(members);
        return group_response(id, GROUP_NOT_MEMBER);
    }

    sqlite3_int64 last_id = 0;
    while (status == SQLITE_ROW && json_array_size(members) < 50) {
        if (sqlite3_column_type(stmt, 0) == SQLITE_NULL) {
            status = SQLITE_DONE;
            break;
        }
        last_id = sqlite3_column_int64(stmt, 0);
        json_t *member = json_pack("{s:I,s:s,s:s,s:b}",
            "user_id", (json_int_t)last_id,
            "username", (const char *)sqlite3_column_text(stmt, 1),
            "display_name", (const char *)sqlite3_column_text(stmt, 2),
            "owner", last_id == sqlite3_column_int64(stmt, 3));
        if (!member || json_array_append_new(members, member) < 0) {
            status = SQLITE_NOMEM;
            break;
        }
        status = sqlite3_step(stmt);
    }
    sqlite3_finalize(stmt);
    if (status != SQLITE_ROW && status != SQLITE_DONE) {
        json_decref(members);
        return error_response(id, "INTERNAL_ERROR", "Không thể tải danh sách thành viên.");
    }
    return success_response(id, json_pack("{s:o,s:o}", "members", members,
        "next_after_id", status == SQLITE_ROW ? json_integer(last_id) : json_null()));
}

/**
 * @brief Kiểm tra người nhận và lưu tin riêng của tài khoản đang đăng nhập.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in] user_id ID tài khoản đang thao tác.
 * @param[in] id ID yêu cầu để ghép phản hồi.
 * @param[in] data Chứa recipient_id và body của tin riêng.
 * @param[out] message_id Nhận ID tin sau khi lưu thành công.
 * @return Phản hồi chứa message_id, created_at và trạng thái stored hoặc lỗi gửi tin.
 * @note Quyền gửi dựa trên quan hệ bạn bè. Người nhận có thể đang offline.
 */
static json_t *send_private_message(sqlite3 *db, sqlite3_int64 user_id, json_t *id,
                                    json_t *data, sqlite3_int64 *message_id) {
    if (!user_id)
        return error_response(id, "NOT_AUTHENTICATED", "Bạn chưa đăng nhập.");
    sqlite3_int64 recipient = read_id(data, "recipient_id");
    if (!recipient || recipient == user_id)
        return error_response(id, "INVALID_REQUEST", "Cần ID của người nhận khác bạn.");

    const char *body = json_string_value(json_object_get(data, "body"));
    sqlite3_int64 created_at;
    enum private_result result = private_send(db, user_id, recipient, body, message_id, &created_at);
    if (log_activity(db, user_id, "private_message", result == PRIVATE_OK) < 0)
        fprintf(stderr, "Cannot log private message: %s\n", sqlite3_errmsg(db));
    if (result == PRIVATE_INVALID_MESSAGE)
        return error_response(id, "INVALID_MESSAGE", "Tin nhắn không được trống hoặc vượt 4096 byte.");
    if (result == PRIVATE_NOT_FRIENDS)
        return error_response(id, "NOT_FRIENDS", "Chỉ có thể nhắn tin cho bạn bè.");
    if (result != PRIVATE_OK)
        return error_response(id, "INTERNAL_ERROR", "Không thể lưu tin nhắn.");
    return success_response(id, json_pack("{s:I,s:I,s:s}", "message_id", (json_int_t)*message_id,
                                          "created_at", (json_int_t)created_at, "status", "stored"));
}

/**
 * @brief Xác nhận lượt giao tin của tài khoản trên socket hiện tại.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in] sessions Bảng phiên theo slot socket.
 * @param[in] slot Chỉ số kết nối trong bảng phiên, từ 1 đến MAX_CLIENTS.
 * @param[in] id ID yêu cầu để ghép phản hồi.
 * @param[in] data Chứa message_id cần xác nhận.
 * @param[in,out] event Thông tin sự kiện chuyển cho vòng lặp socket.
 * @return Phản hồi chứa message_id và acknowledged hoặc lỗi xác nhận.
 * @note Chỉ xóa lượt chờ đã được xếp gửi cho đúng người. ACK lặp hoặc sai người trả false và không phát message_delivered.
 */
static json_t *ack_message(sqlite3 *db, const struct sessions *sessions, int slot,
                           json_t *id, json_t *data, struct protocol_event *event) {
    sqlite3_int64 user_id = sessions->user_id[slot];
    if (!user_id)
        return error_response(id, "NOT_AUTHENTICATED", "Bạn chưa đăng nhập.");
    sqlite3_int64 message_id = read_id(data, "message_id");
    if (!message_id)
        return error_response(id, "INVALID_REQUEST", "message_id không hợp lệ.");

    const char *sql = "DELETE FROM pending_message_deliveries "
                      "WHERE user_id=?1 AND message_id=?2 AND message_id<=?3 "
                      "RETURNING (SELECT sender_id FROM messages WHERE id=?2)";
    sqlite3_stmt *stmt = NULL;
    int status = sqlite3_prepare_v2(db, sql, -1, &stmt, NULL);
    if (status == SQLITE_OK)
        status = sqlite3_bind_int64(stmt, 1, user_id);
    if (status == SQLITE_OK)
        status = sqlite3_bind_int64(stmt, 2, message_id);
    if (status == SQLITE_OK)
        status = sqlite3_bind_int64(stmt, 3, sessions->last_queued[slot]);
    if (status == SQLITE_OK)
        status = sqlite3_step(stmt);
    sqlite3_int64 sender = 0;
    if (status == SQLITE_ROW) {
        sender = sqlite3_column_int64(stmt, 0);
        status = sqlite3_step(stmt);
    }
    sqlite3_finalize(stmt);
    if (status != SQLITE_DONE)
        return error_response(id, "INTERNAL_ERROR", "Không thể xác nhận tin nhắn.");
    if (sender) {
        event->ack_message_id = message_id;
        event->ack_sender_id = sender;
    }
    return success_response(id, json_pack("{s:I,s:b}", "message_id", (json_int_t)message_id,
                                          "acknowledged", sender != 0));
}

/**
 * @brief Tải một trang lịch sử nhóm hoặc chat riêng theo ID giảm dần.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in] user_id ID tài khoản đang thao tác.
 * @param[in] id ID yêu cầu để ghép phản hồi.
 * @param[in] data Chứa group_id hoặc peer_id và mốc before_id tùy chọn.
 * @param[in] group Khác 0 để đọc lịch sử nhóm, bằng 0 để đọc tin riêng.
 * @return Phản hồi chứa tối đa hai tin và next_before_id hoặc lỗi truy vấn, quyền truy cập.
 * @note Dòng thứ ba báo còn trang. Tin nhóm phải sau mốc tham gia, tin riêng được lấy theo cả hai chiều của cặp tài khoản.
 */
static json_t *message_history(sqlite3 *db, sqlite3_int64 user_id, json_t *id,
                               json_t *data, int group) {
    if (!user_id)
        return error_response(id, "NOT_AUTHENTICATED", "Bạn chưa đăng nhập.");

    sqlite3_int64 target = read_id(data, group ? "group_id" : "peer_id");
    sqlite3_int64 before_id = read_id(data, "before_id");
    if (!target || (!group && target == user_id) || (json_object_get(data, "before_id") && !before_id))
        return error_response(id, "INVALID_REQUEST", "ID cuộc trò chuyện hoặc before_id không hợp lệ.");

    const char *sql = group
        ? "SELECT t.id,t.sender_id,t.body,t.created_at FROM group_members m "
          "JOIN chat_groups g ON g.id=m.group_id AND g.closed_at IS NULL "
          "LEFT JOIN messages t ON t.group_id=m.group_id AND t.id>m.history_after_id "
          "AND (?3=0 OR t.id<?3) WHERE m.group_id=?1 AND m.user_id=?2 "
          "ORDER BY t.id DESC LIMIT 3"
        : "SELECT id,sender_id,body,created_at FROM messages "
          "WHERE sender_id=?2 AND recipient_id=?1 AND id<?3 UNION ALL "
          "SELECT id,sender_id,body,created_at FROM messages "
          "WHERE sender_id=?1 AND recipient_id=?2 AND id<?3 ORDER BY id DESC LIMIT 3";
    if (!group && !before_id)
        before_id = INT64_MAX;
    sqlite3_stmt *stmt = NULL;
    json_t *messages = json_array();
    int status = messages ? sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) : SQLITE_NOMEM;
    if (status == SQLITE_OK)
        status = sqlite3_bind_int64(stmt, 1, target);
    if (status == SQLITE_OK)
        status = sqlite3_bind_int64(stmt, 2, user_id);
    if (status == SQLITE_OK)
        status = sqlite3_bind_int64(stmt, 3, before_id);
    if (status == SQLITE_OK)
        status = sqlite3_step(stmt);
    if (group && status == SQLITE_DONE) {
        sqlite3_finalize(stmt);
        json_decref(messages);
        return group_response(id, GROUP_NOT_MEMBER);
    }

    sqlite3_int64 last_id = 0;
    while (status == SQLITE_ROW) {
        /* LEFT JOIN giữ một dòng NULL khi thành viên chưa có tin trong trang. */
        if (sqlite3_column_type(stmt, 0) == SQLITE_NULL) {
            status = SQLITE_DONE;
            break;
        }
        /* Dòng thứ ba chỉ dùng để xác định có thể tải thêm tin cũ. */
        if (json_array_size(messages) == 2)
            break;
        last_id = sqlite3_column_int64(stmt, 0);
        json_t *message = json_pack("{s:I,s:I,s:s,s:I}", "message_id", (json_int_t)last_id,
            "sender_id", (json_int_t)sqlite3_column_int64(stmt, 1),
            "body", (const char *)sqlite3_column_text(stmt, 2),
            "created_at", (json_int_t)sqlite3_column_int64(stmt, 3));
        if (!message || json_array_append_new(messages, message) < 0) {
            status = SQLITE_NOMEM;
            break;
        }
        status = sqlite3_step(stmt);
    }
    sqlite3_finalize(stmt);
    if (status != SQLITE_DONE && status != SQLITE_ROW) {
        json_decref(messages);
        return error_response(id, "INTERNAL_ERROR", "Không thể lấy lịch sử tin nhắn.");
    }
    return success_response(id, json_pack("{s:o,s:o}", "messages", messages,
        "next_before_id", status == SQLITE_ROW ? json_integer(last_id) : json_null()));
}

/**
 * @brief Tra thông tin công khai của một tài khoản theo đúng username.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in] actor ID tài khoản thực hiện yêu cầu.
 * @param[in] id ID yêu cầu để ghép phản hồi.
 * @param[in] data Chứa username cần tìm.
 * @return Phản hồi chứa user_id và username hoặc lỗi tìm tài khoản.
 */
static json_t *find_user(sqlite3 *db, sqlite3_int64 actor, json_t *id, json_t *data) {
    if (!actor)
        return error_response(id, "NOT_AUTHENTICATED", "Bạn chưa đăng nhập.");
    const char *name = json_string_value(json_object_get(data, "username"));
    if (!name || !*name)
        return error_response(id, "INVALID_REQUEST", "Cần nhập tên đăng nhập.");

    sqlite3_int64 user_id;
    enum friend_result result = friend_find(db, name, &user_id);
    if (result == FRIEND_USER_NOT_FOUND)
        return error_response(id, "USER_NOT_FOUND", "Không tìm thấy tài khoản.");
    if (result != FRIEND_OK)
        return error_response(id, "INTERNAL_ERROR", "Không thể tìm tài khoản.");
    return success_response(id, json_pack("{s:I,s:s}", "user_id",
                                          (json_int_t)user_id, "username", name));
}

/**
 * @brief Tìm theo tên đăng nhập hoặc tên hiển thị, ưu tiên kết quả khớp chính xác.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in] actor ID tài khoản thực hiện yêu cầu.
 * @param[in] id ID yêu cầu để ghép phản hồi.
 * @param[in] data Chứa từ khóa trong trường display_name.
 * @return Phản hồi chứa tối đa 20 tài khoản hoặc lỗi tìm kiếm.
 * @note Từ khóa nằm trong trường display_name. lower_name() xử lý chữ hoa thường, còn dấu tiếng Việt vẫn được giữ.
 */
static json_t *search_users(sqlite3 *db, sqlite3_int64 actor, json_t *id, json_t *data) {
    if (!actor)
        return error_response(id, "NOT_AUTHENTICATED", "Bạn chưa đăng nhập.");
    const char *name = json_string_value(json_object_get(data, "display_name"));
    if (!name || !*name || strlen(name) > 256)
        return error_response(id, "INVALID_REQUEST", "Tên tìm kiếm không hợp lệ.");

    const char *sql = "SELECT id,username,COALESCE(display_name,username) AS name FROM users "
                      "WHERE instr(lower_name(username),lower_name(?1))>0 "
                      "OR instr(lower_name(display_name),lower_name(?1))>0 "
                      "ORDER BY (username=?1) DESC,(name=?1) DESC,name COLLATE NOCASE,username LIMIT 20";
    sqlite3_stmt *stmt = NULL;
    json_t *users = json_array();
    int status = users ? sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) : SQLITE_NOMEM;
    if (status == SQLITE_OK)
        status = sqlite3_bind_text(stmt, 1, name, -1, SQLITE_STATIC);
    if (status == SQLITE_OK) {
        while ((status = sqlite3_step(stmt)) == SQLITE_ROW) {
            json_t *user = json_pack("{s:I,s:s,s:s}",
                "user_id", (json_int_t)sqlite3_column_int64(stmt, 0),
                "username", (const char *)sqlite3_column_text(stmt, 1),
                "display_name", (const char *)sqlite3_column_text(stmt, 2));
            if (!user || json_array_append_new(users, user) < 0) {
                status = SQLITE_NOMEM;
                break;
            }
        }
    }
    sqlite3_finalize(stmt);
    if (status != SQLITE_DONE) {
        json_decref(users);
        return error_response(id, "INTERNAL_ERROR", "Không thể tìm tài khoản.");
    }
    return success_response(id, json_pack("{s:o}", "users", users));
}

/**
 * @brief Xử lý kết bạn, trả lời lời mời và hủy kết bạn theo tài khoản trong phiên.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in,out] sessions Bảng phiên theo slot socket.
 * @param[in] slot Chỉ số kết nối trong bảng phiên, từ 1 đến MAX_CLIENTS.
 * @param[in] action Tên lệnh đã được dispatch() chọn.
 * @param[in] id ID yêu cầu để ghép phản hồi.
 * @param[in] data Đối tượng data trong yêu cầu JSON.
 * @param[in,out] event Thông tin sự kiện chuyển cho vòng lặp socket.
 * @return Phản hồi chứa ID tài khoản liên quan hoặc lỗi nghiệp vụ.
 * @note Khi hủy bạn thành công, chỉ kết thúc phiên chat với đúng người vừa bị hủy kết bạn.
 */
static json_t *manage_friend(sqlite3 *db, struct sessions *sessions, int slot,
                             const char *action, json_t *id, json_t *data,
                             struct protocol_event *event) {
    sqlite3_int64 actor = sessions->user_id[slot];
    if (!actor)
        return error_response(id, "NOT_AUTHENTICATED", "Bạn chưa đăng nhập.");

    enum friend_action operation;
    const char *notification;
    sqlite3_int64 peer;
    if (strcmp(action, "send_friend_request") == 0) {
        peer = read_id(data, "recipient_id");
        operation = FRIEND_SEND;
        notification = "friend_request";
    } else if (strcmp(action, "reply_friend_request") == 0) {
        peer = read_id(data, "requester_id");
        json_t *accept = json_object_get(data, "accept");
        if (!json_is_boolean(accept))
            return error_response(id, "INVALID_REQUEST", "accept phải là true hoặc false.");
        operation = json_is_true(accept) ? FRIEND_ACCEPT : FRIEND_DECLINE;
        notification = json_is_true(accept) ? "friend_accepted" : "friend_declined";
    } else {
        peer = read_id(data, "friend_id");
        operation = FRIEND_REMOVE;
        notification = "friend_removed";
    }
    if (!peer)
        return error_response(id, "INVALID_REQUEST", "ID tài khoản không hợp lệ.");

    enum friend_result result = friend_update(db, operation, actor, peer);
    if (log_activity(db, actor, action, result == FRIEND_OK) < 0)
        fprintf(stderr, "Cannot log %s: %s\n", action, sqlite3_errmsg(db));
    switch (result) {
    case FRIEND_OK:
        /* Chỉ dừng phiên với đúng người vừa hủy bạn sau khi SQLite đã commit. */
        if (operation == FRIEND_REMOVE && sessions->chat_peer[slot] &&
            sessions->user_id[sessions->chat_peer[slot]] == peer)
            session_end_chat(sessions, slot);
        event->recipient_id = peer;
        event->friend_action = notification;
        return success_response(id, json_pack("{s:I}", "user_id", (json_int_t)peer));
    case FRIEND_SELF:
        return error_response(id, "SELF_REQUEST", "Không thể thao tác với chính mình.");
    case FRIEND_USER_NOT_FOUND:
        return error_response(id, "USER_NOT_FOUND", "Không tìm thấy tài khoản.");
    case FRIEND_ALREADY_ADDED:
        return error_response(id, "ALREADY_FRIENDS", "Hai tài khoản đã là bạn bè.");
    case FRIEND_PENDING:
        return error_response(id, "REQUEST_PENDING", "Đã có lời mời đang chờ.");
    case FRIEND_NO_REQUEST:
        return error_response(id, "NO_FRIEND_REQUEST", "Không có lời mời phù hợp.");
    case FRIEND_NOT_ADDED:
        return error_response(id, "NOT_FRIENDS", "Hai tài khoản chưa là bạn bè.");
    default:
        return error_response(id, "INTERNAL_ERROR", "Không thể cập nhật quan hệ bạn bè.");
    }
}

/**
 * @brief Đọc các lời mời nhóm gửi tới tài khoản đang đăng nhập.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in] user_id ID tài khoản đang thao tác.
 * @param[in] id ID yêu cầu để ghép phản hồi.
 * @param[in] data Chứa after_id nếu tải trang tiếp theo.
 * @return Phản hồi chứa tối đa 50 lời mời và next_after_id hoặc lỗi truy vấn.
 * @note Mỗi mục gồm ID nhóm, tên nhóm và tên đăng nhập của người mời.
 */
static json_t *list_group_invites(sqlite3 *db, sqlite3_int64 user_id, json_t *id, json_t *data) {
    if (!user_id)
        return error_response(id, "NOT_AUTHENTICATED", "Bạn chưa đăng nhập.");

    sqlite3_int64 after_id = read_id(data, "after_id");
    if (json_object_get(data, "after_id") && !after_id)
        return error_response(id, "INVALID_REQUEST", "after_id phải là ID hợp lệ.");

    const char *sql = "SELECT g.id,g.name,u.username FROM group_invites i "
                      "JOIN chat_groups g ON g.id=i.group_id "
                      "JOIN users u ON u.id=i.inviter_id "
                      "WHERE i.invitee_id=?1 AND i.group_id>?2 ORDER BY i.group_id LIMIT 51";
    sqlite3_stmt *stmt = NULL;
    json_t *invites = json_array();
    int status = invites ? sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) : SQLITE_NOMEM;
    if (status == SQLITE_OK)
        status = sqlite3_bind_int64(stmt, 1, user_id);
    if (status == SQLITE_OK)
        status = sqlite3_bind_int64(stmt, 2, after_id);

    sqlite3_int64 last_id = 0;
    if (status == SQLITE_OK) {
        while ((status = sqlite3_step(stmt)) == SQLITE_ROW) {
            if (json_array_size(invites) == 50)
                break;
            last_id = sqlite3_column_int64(stmt, 0);
            json_t *invite = json_pack("{s:I,s:s,s:s}", "group_id", (json_int_t)last_id,
                "group_name", (const char *)sqlite3_column_text(stmt, 1),
                "inviter_username", (const char *)sqlite3_column_text(stmt, 2));
            if (!invite || json_array_append_new(invites, invite) < 0) {
                status = SQLITE_NOMEM;
                break;
            }
        }
    }
    sqlite3_finalize(stmt);
    if (status != SQLITE_DONE && status != SQLITE_ROW) {
        json_decref(invites);
        return error_response(id, "INTERNAL_ERROR", "Không thể lấy lời mời nhóm.");
    }
    return success_response(id, json_pack("{s:o,s:o}", "invites", invites,
        "next_after_id", status == SQLITE_ROW ? json_integer(last_id) : json_null()));
}

/**
 * @brief Kiểm tra quan hệ bạn bè và ghép hai slot đang online vào phiên chat riêng.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in,out] sessions Bảng phiên theo slot socket.
 * @param[in] slot Chỉ số kết nối trong bảng phiên, từ 1 đến MAX_CLIENTS.
 * @param[in] id ID yêu cầu để ghép phản hồi.
 * @param[in] data Chứa peer_id của người muốn trò chuyện.
 * @return Phản hồi thành công hoặc lỗi xác thực, quyền, offline hay đang bận.
 * @note Gọi lại với cùng đối phương vẫn thành công. Mỗi slot chỉ liên kết với một đối phương tại một thời điểm.
 */
static json_t *start_chat(sqlite3 *db, struct sessions *sessions, int slot,
                          json_t *id, json_t *data) {
    if (!sessions->user_id[slot])
        return error_response(id, "NOT_AUTHENTICATED", "Bạn chưa đăng nhập.");

    sqlite3_int64 peer_id = read_id(data, "peer_id");
    if (!peer_id || peer_id == sessions->user_id[slot])
        return error_response(id, "INVALID_REQUEST", "peer_id phải là ID của người khác.");
    enum friend_result result = friend_check(db, sessions->user_id[slot], peer_id);
    if (result == FRIEND_NOT_ADDED)
        return error_response(id, "NOT_FRIENDS", "Chỉ có thể mở phiên với bạn bè.");
    if (result != FRIEND_OK)
        return error_response(id, "INTERNAL_ERROR", "Không thể kiểm tra quan hệ bạn bè.");

    int peer = session_find(sessions, peer_id);
    if (!peer)
        return error_response(id, "PEER_OFFLINE", "Người này hiện không online.");
    /* Yêu cầu mở lại đúng phiên hiện tại không tạo liên kết mới. */
    if (sessions->chat_peer[slot] == peer)
        return success_response(id, json_object());
    if (sessions->chat_peer[slot] || sessions->chat_peer[peer])
        return error_response(id, "CHAT_BUSY", "Một trong hai người đang có cuộc trò chuyện.");

    sessions->chat_peer[slot] = peer;
    sessions->chat_peer[peer] = slot;
    return success_response(id, json_object());
}

/**
 * @brief Kiểm tra cấu trúc yêu cầu và chọn hàm xử lý theo action.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in,out] sessions Bảng phiên theo slot socket.
 * @param[in] slot Chỉ số kết nối trong bảng phiên, từ 1 đến MAX_CLIENTS.
 * @param[in] request Bản tin JSON có type, id, action và data.
 * @param[in,out] event Thông tin sự kiện chuyển cho vòng lặp socket.
 * @return Đối tượng JSON phản hồi hoặc NULL nếu tạo phản hồi thất bại.
 * @note Dùng user_id từ slot cho các thao tác cần đăng nhập. Lệnh không hỗ trợ trả UNKNOWN_ACTION.
 */
static json_t *dispatch(sqlite3 *db, struct sessions *sessions, int slot,
                        json_t *request, struct protocol_event *event) {
    json_t *id = json_object_get(request, "id");
    /* TypeScript dùng number nên id phải nằm trong miền số nguyên an toàn. */
    if (!json_is_integer(id) || json_integer_value(id) < 1 ||
        json_integer_value(id) > 9007199254740991LL)
        return error_response(json_null(), "INVALID_REQUEST", "ID yêu cầu không hợp lệ.");

    const char *type = json_string_value(json_object_get(request, "type"));
    const char *action = json_string_value(json_object_get(request, "action"));
    json_t *data = json_object_get(request, "data");
    if (!type || strcmp(type, "request") != 0 || !action || !*action ||
        !json_is_object(data))
        return error_response(id, "INVALID_REQUEST", "Cấu trúc yêu cầu không hợp lệ.");

    if (strcmp(action, "login") == 0 || strcmp(action, "logout") == 0) {
        sqlite3_int64 before = sessions->user_id[slot];
        json_t *response = strcmp(action, "login") == 0
            ? login_user(db, sessions, slot, id, data)
            : logout_user(sessions, slot, id);
        sqlite3_int64 after = sessions->user_id[slot];
        if (log_activity(db, before ? before : after, action, before != after) < 0)
            fprintf(stderr, "Cannot log %s: %s\n", action, sqlite3_errmsg(db));
        return response;
    }
    if (strcmp(action, "register") == 0)
        return register_user(db, id, data);
    if (strcmp(action, "get_profile") == 0 || strcmp(action, "update_profile") == 0 ||
        strcmp(action, "change_password") == 0)
        return manage_account(db, sessions->user_id[slot], action, id, data);
    if (strcmp(action, "find_user") == 0)
        return find_user(db, sessions->user_id[slot], id, data);
    if (strcmp(action, "search_users") == 0)
        return search_users(db, sessions->user_id[slot], id, data);
    if (strcmp(action, "list_friends") == 0 || strcmp(action, "list_friend_requests") == 0)
        return list_contacts(db, sessions, slot, id, data,
                             strcmp(action, "list_friend_requests") == 0);
    if (strcmp(action, "send_friend_request") == 0 ||
        strcmp(action, "reply_friend_request") == 0 || strcmp(action, "remove_friend") == 0)
        return manage_friend(db, sessions, slot, action, id, data, event);
    if (strcmp(action, "start_chat") == 0)
        return start_chat(db, sessions, slot, id, data);
    if (strcmp(action, "stop_chat") == 0) {
        if (!sessions->user_id[slot])
            return error_response(id, "NOT_AUTHENTICATED", "Bạn chưa đăng nhập.");
        if (session_end_chat(sessions, slot))
            log_activity(db, sessions->user_id[slot], "stop_chat", 1);
        return success_response(id, json_object());
    }
    if (strcmp(action, "list_groups") == 0)
        return list_groups(db, sessions->user_id[slot], id, data);
    if (strcmp(action, "list_group_members") == 0)
        return list_group_members(db, sessions->user_id[slot], id, data);
    if (strcmp(action, "list_group_invites") == 0)
        return list_group_invites(db, sessions->user_id[slot], id, data);
    if (strcmp(action, "ack_message") == 0)
        return ack_message(db, sessions, slot, id, data, event);
    if (strcmp(action, "group_history") == 0 || strcmp(action, "private_history") == 0)
        return message_history(db, sessions->user_id[slot], id, data, strcmp(action, "group_history") == 0);
    if (strcmp(action, "send_private_message") == 0)
        return send_private_message(db, sessions->user_id[slot], id, data, &event->message_id);
    if (strcmp(action, "create_group") == 0)
        return create_group(db, sessions->user_id[slot], id, data);
    if (strcmp(action, "send_group_message") == 0)
        return send_group_message(db, sessions->user_id[slot], id, data, &event->message_id);
    if (strcmp(action, "invite_member") == 0 || strcmp(action, "reply_group_invite") == 0 ||
        strcmp(action, "remove_member") == 0 || strcmp(action, "leave_group") == 0)
        return manage_group(db, sessions->user_id[slot], action, id, data, event);
    if (strcmp(action, "ping") == 0)
        return success_response(id, json_pack("{s:b}", "pong", 1));

    return error_response(id, "UNKNOWN_ACTION", "Lệnh chưa được hỗ trợ.");
}

/**
 * @brief Giải mã payload JSON, điều phối yêu cầu và ghi log lỗi giao thức.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in,out] sessions Bảng phiên theo slot socket.
 * @param[in] slot Chỉ số kết nối trong bảng phiên, từ 1 đến MAX_CLIENTS.
 * @param[in] payload Vùng dữ liệu của bản tin.
 * @param[in] size Số byte của payload.
 * @param[out] event Nhận thông tin sự kiện của yêu cầu hiện tại, mặc định bằng 0.
 * @return Chuỗi JSON phản hồi do bên gọi free(), hoặc NULL nếu không tạo được phản hồi.
 * @note Khởi tạo lại event cho mỗi request. Payload được đọc theo số byte thực nhận và có thể thiếu ký tự NUL cuối.
 */
char *protocol_handle(sqlite3 *db, struct sessions *sessions, int slot,
                      const uint8_t *payload, size_t size, struct protocol_event *event) {
    *event = (struct protocol_event){0};
    json_t *request = json_loadb((const char *)payload, size,
                                 JSON_REJECT_DUPLICATES | JSON_DECODE_ANY, NULL);
    json_t *response = request ? dispatch(db, sessions, slot, request, event)
                               : error_response(json_null(), "INVALID_JSON",
                                                "JSON không hợp lệ.");
    json_decref(request);
    if (!response)
        return NULL;
    /* Chỉ ghi mã lỗi giao thức đã xác định, tránh ghi dữ liệu yêu cầu. */
    const char *code = json_string_value(json_object_get(json_object_get(response, "error"), "code"));
    if (code && strcmp(code, "INVALID_JSON") == 0)
        log_server_event(db, sessions->user_id[slot], "invalid_json", 0);
    else if (code && strcmp(code, "UNKNOWN_ACTION") == 0)
        log_server_event(db, sessions->user_id[slot], "unknown_action", 0);
    char *text = json_dumps(response, JSON_COMPACT);
    json_decref(response);
    return text;
}
