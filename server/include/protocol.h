#ifndef PROTOCOL_H
#define PROTOCOL_H

#include <sqlite3.h>
#include <stddef.h>
#include <stdint.h>

#define MAX_CLIENTS 32

/** Chỉ số phiên trùng với slot poll(). ID 0 biểu thị socket chưa đăng nhập. */
struct sessions {
    sqlite3_int64 user_id[MAX_CLIENTS + 1];
};

/** Trả về slot đang giữ phiên của tài khoản hoặc 0 nếu offline. */
int session_find(const struct sessions *sessions, sqlite3_int64 user_id);

/** Dữ liệu để vòng lặp socket phát sự kiện sau khi nghiệp vụ đã commit. */
struct protocol_event {
    sqlite3_int64 group_message_id;
    sqlite3_int64 recipient_id;
    const char *friend_action;
};

/**
 * Xử lý một payload JSON đầy đủ, kể cả khi không có byte NUL kết thúc.
 * @param[out] event Được đặt về 0 nếu yêu cầu không phát sinh sự kiện.
 * @return Chuỗi phản hồi do bên gọi giải phóng bằng free(), hoặc NULL khi
 * không tạo được phản hồi. Lỗi yêu cầu được trả về trong JSON.
 */
char *protocol_handle(sqlite3 *db, struct sessions *sessions, int slot,
                      const uint8_t *payload, size_t size, struct protocol_event *event);

#endif
