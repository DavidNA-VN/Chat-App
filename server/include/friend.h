#ifndef FRIEND_H
#define FRIEND_H

#include <sqlite3.h>

enum friend_action {
    FRIEND_SEND,
    FRIEND_ACCEPT,
    FRIEND_DECLINE,
    FRIEND_REMOVE
};

enum friend_result {
    FRIEND_OK,
    FRIEND_SELF,
    FRIEND_USER_NOT_FOUND,
    FRIEND_ALREADY_ADDED,
    FRIEND_PENDING,
    FRIEND_NO_REQUEST,
    FRIEND_NOT_ADDED,
    FRIEND_ERROR
};

/** Tìm chính xác tên đăng nhập. Chỉ gán user_id khi tìm thấy tài khoản. */
enum friend_result friend_find(sqlite3 *db, const char *username,
                               sqlite3_int64 *user_id);

/** Trả FRIEND_OK nếu còn là bạn, FRIEND_NOT_ADDED nếu không, FRIEND_ERROR khi lỗi DB. */
enum friend_result friend_check(sqlite3 *db, sqlite3_int64 actor, sqlite3_int64 peer);

/**
 * Cập nhật lời mời hoặc quan hệ bạn bè trong một giao dịch.
 * @param actor ID lấy từ phiên TCP đã xác thực.
 * @param peer ID tài khoản còn lại, là người gửi khi trả lời lời mời.
 * @return FRIEND_OK sau khi commit, hoặc mã lỗi tương ứng.
 */
enum friend_result friend_update(sqlite3 *db, enum friend_action action,
                                 sqlite3_int64 actor, sqlite3_int64 peer);

#endif
