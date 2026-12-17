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

#endif
