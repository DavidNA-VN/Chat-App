#include "protocol.h"
#include "auth.h"
#include "logger.h"
#include <jansson.h>
#include <stdio.h>
#include <string.h>

/** Trả lại id hợp lệ để client ghép lỗi với yêu cầu tương ứng. */
static json_t *error_response(json_t *id, const char *code, const char *message) {
    return json_pack("{s:s,s:O,s:b,s:{s:s,s:s}}",
                     "type", "response", "id", id, "ok", 0,
                     "error", "code", code, "message", message);
}

/** Đóng gói dữ liệu thành công và nhận quyền sở hữu data. */
static json_t *success_response(json_t *id, json_t *data) {
    return json_pack("{s:s,s:O,s:b,s:o}", "type", "response",
                     "id", id, "ok", 1, "data", data);
}

/** Chỉ trả định danh và tên tài khoản khi đăng ký thành công. */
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

/** Kiểm tra các trường chung trước khi chuyển yêu cầu tới từng nghiệp vụ. */
static json_t *dispatch(sqlite3 *db, json_t *request) {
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

    if (strcmp(action, "register") == 0)
        return register_user(db, id, data);
    if (strcmp(action, "ping") == 0)
        return success_response(id, json_pack("{s:b}", "pong", 1));

    return error_response(id, "UNKNOWN_ACTION", "Lệnh chưa được hỗ trợ.");
}

char *protocol_handle(sqlite3 *db, const uint8_t *payload, size_t size) {
    json_t *request = json_loadb((const char *)payload, size,
                                 JSON_REJECT_DUPLICATES | JSON_DECODE_ANY, NULL);
    json_t *response = request ? dispatch(db, request)
                               : error_response(json_null(), "INVALID_JSON",
                                                "JSON không hợp lệ.");
    json_decref(request);
    if (!response)
        return NULL;
    char *text = json_dumps(response, JSON_COMPACT);
    json_decref(response);
    return text;
}
