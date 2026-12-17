#include "protocol.h"
#include <jansson.h>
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

/** Kiểm tra các trường chung trước khi chuyển yêu cầu tới từng nghiệp vụ. */
static json_t *dispatch(json_t *request) {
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

    if (strcmp(action, "ping") == 0)
        return success_response(id, json_pack("{s:b}", "pong", 1));

    return error_response(id, "UNKNOWN_ACTION", "Lệnh chưa được hỗ trợ.");
}

char *protocol_handle(const uint8_t *payload, size_t size) {
    json_t *request = json_loadb((const char *)payload, size,
                                 JSON_REJECT_DUPLICATES | JSON_DECODE_ANY, NULL);
    json_t *response = request ? dispatch(request)
                               : error_response(json_null(), "INVALID_JSON",
                                                "JSON không hợp lệ.");
    json_decref(request);
    if (!response)
        return NULL;
    char *text = json_dumps(response, JSON_COMPACT);
    json_decref(response);
    return text;
}
