#ifndef AUTH_H
#define AUTH_H

#include <sqlite3.h>

enum register_result {
    REGISTER_OK,
    REGISTER_INVALID_USERNAME,
    REGISTER_INVALID_PASSWORD,
    REGISTER_USERNAME_TAKEN,
    REGISTER_ERROR
};

/**
 * Tạo tài khoản từ hai chuỗi UTF-8 đã được bộ phân tích JSON kiểm tra.
 * @param[out] user_id Chỉ được gán sau khi SQLite lưu tài khoản thành công.
 */
enum register_result auth_register(sqlite3 *db, const char *username,
                                   const char *password, sqlite3_int64 *user_id);

enum login_result { LOGIN_OK, LOGIN_INVALID, LOGIN_ERROR };

/**
 * Xác minh mật khẩu bằng chuỗi Argon2id đã lưu trong SQLite.
 * @param[out] user_id Chỉ nhận ID khi thông tin đăng nhập hợp lệ.
 */
enum login_result auth_login(sqlite3 *db, const char *username,
                             const char *password, sqlite3_int64 *user_id);

enum account_result {
    ACCOUNT_OK,
    ACCOUNT_INVALID_NAME,
    ACCOUNT_WRONG_PASSWORD,
    ACCOUNT_INVALID_PASSWORD,
    ACCOUNT_ERROR
};

/** Cập nhật tên hiển thị của tài khoản đang đăng nhập. */
enum account_result auth_update_profile(sqlite3 *db, sqlite3_int64 user_id,
                                        const char *display_name);

/** Xác minh mật khẩu hiện tại trước khi thay chuỗi băm của tài khoản trong phiên. */
enum account_result auth_change_password(sqlite3 *db, sqlite3_int64 user_id,
                                         const char *current, const char *replacement);

#endif
