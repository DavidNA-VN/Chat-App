/**
 * @file auth.c
 * @brief Đăng ký, xác thực và cập nhật hồ sơ tài khoản.
 *
 * Giới hạn tên theo số ký tự UTF-8 và mật khẩu theo số byte.
 */
#include "auth.h"
#include <sodium.h>
#include <string.h>

/**
 * @brief Kiểm tra độ dài tên trên chuỗi UTF-8 và loại ký tự điều khiển ASCII.
 * @param[in] name Tên cần kiểm tra.
 * @param[in] limit Số ký tự tối đa.
 * @return 1 nếu tên hợp lệ, 0 nếu tên rỗng, quá dài hoặc có dấu cách ở hai đầu.
 * @note Đếm byte đầu của mỗi ký tự UTF-8. Dữ liệu đầu vào đã được đọc từ JSON.
 */
static int valid_name(const char *name, size_t limit) {
    if (!name || !*name || *name == ' ')
        return 0;

    size_t characters = 0;
    const unsigned char *p = (const unsigned char *)name;
    for (; *p; p++) {
        if (*p < 32 || *p == 127)
            return 0;
        if ((*p & 0xc0) != 0x80 && ++characters > limit)
            return 0;
    }
    return p[-1] != ' ';
}

/**
 * @brief Kiểm tra độ dài mật khẩu khi đăng ký hoặc đổi mật khẩu.
 * @param[in] password Mật khẩu dạng chuỗi C.
 * @return 1 nếu dài từ 8 đến 128 byte, 0 nếu ngoài giới hạn.
 */
static int valid_password(const char *password) {
    size_t length = password ? strlen(password) : 0;
    return length >= 8 && length <= 128;
}

/**
 * @brief Tạo chuỗi băm Argon2id bằng libsodium để lưu vào SQLite.
 * @param[out] hash Bộ đệm chứa chuỗi băm do libsodium tạo.
 * @param[in] password Mật khẩu dạng chuỗi C.
 * @return 0 nếu thành công, -1 nếu tạo chuỗi băm thất bại.
 * @note Chuỗi kết quả chứa cả salt và thông số cần cho lần xác minh sau.
 */
static int hash_password(char hash[crypto_pwhash_STRBYTES], const char *password) {
    return crypto_pwhash_str_alg(hash, password, strlen(password),
                                 crypto_pwhash_OPSLIMIT_INTERACTIVE,
                                 crypto_pwhash_MEMLIMIT_INTERACTIVE,
                                 crypto_pwhash_ALG_ARGON2ID13);
}

/**
 * @brief Kiểm tra thông tin đăng ký, băm mật khẩu và tạo tài khoản.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in] username Tên đăng nhập kết thúc bằng NUL.
 * @param[in] password Mật khẩu dạng chuỗi C.
 * @param[out] user_id Nhận ID tài khoản khi thao tác thành công.
 * @return REGISTER_OK khi tạo thành công hoặc mã lỗi tên, mật khẩu, trùng tên hay lỗi lưu trữ.
 * @note ON CONFLICT bỏ qua tên đã tồn tại. Kiểm tra số dòng thay đổi trước khi lấy ID mới.
 */
enum register_result auth_register(sqlite3 *db, const char *username,
                                   const char *password, sqlite3_int64 *user_id) {
    if (!valid_name(username, 32))
        return REGISTER_INVALID_USERNAME;
    if (!valid_password(password))
        return REGISTER_INVALID_PASSWORD;

    char hash[crypto_pwhash_STRBYTES];
    if (hash_password(hash, password) != 0)
        return REGISTER_ERROR;

    /* SQLite 3.37 trên Ubuntu 22.04 chưa hỗ trợ unixepoch() trong DEFAULT. */
    const char *sql = "INSERT INTO users(username, password_hash, created_at) "
                      "VALUES (?, ?, CAST(strftime('%s','now') AS INTEGER)) "
                      "ON CONFLICT(username) DO NOTHING";
    sqlite3_stmt *stmt = NULL;
    int status = sqlite3_prepare_v2(db, sql, -1, &stmt, NULL);
    if (status == SQLITE_OK)
        status = sqlite3_bind_text(stmt, 1, username, -1, SQLITE_STATIC);
    if (status == SQLITE_OK)
        status = sqlite3_bind_text(stmt, 2, hash, -1, SQLITE_STATIC);
    if (status == SQLITE_OK)
        status = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    sodium_memzero(hash, sizeof(hash));

    if (status != SQLITE_DONE)
        return REGISTER_ERROR;
    /* Tên trùng khiến INSERT bỏ qua bản ghi. Khi đó không được lấy ID của lần chèn trước. */
    if (sqlite3_changes(db) == 0)
        return REGISTER_USERNAME_TAKEN;
    *user_id = sqlite3_last_insert_rowid(db);
    return REGISTER_OK;
}

/**
 * @brief Tra tài khoản theo tên đăng nhập và xác minh mật khẩu.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in] username Tên đăng nhập kết thúc bằng NUL.
 * @param[in] password Mật khẩu dạng chuỗi C.
 * @param[out] user_id Nhận ID tài khoản khi thao tác thành công.
 * @return LOGIN_OK khi xác minh thành công, LOGIN_INVALID khi thông tin sai, LOGIN_ERROR khi lỗi lưu trữ.
 * @note Đọc ID và kiểm tra chuỗi băm trước khi giải phóng statement.
 */
enum login_result auth_login(sqlite3 *db, const char *username,
                             const char *password, sqlite3_int64 *user_id) {
    if (!valid_name(username, 32) || !password || !*password || strlen(password) > 128)
        return LOGIN_INVALID;

    const char *sql = "SELECT id, password_hash FROM users WHERE username = ?";
    sqlite3_stmt *stmt = NULL;
    int status = sqlite3_prepare_v2(db, sql, -1, &stmt, NULL);
    if (status == SQLITE_OK)
        status = sqlite3_bind_text(stmt, 1, username, -1, SQLITE_STATIC);
    if (status == SQLITE_OK)
        status = sqlite3_step(stmt);

    enum login_result result = LOGIN_ERROR;
    if (status == SQLITE_DONE) {
        result = LOGIN_INVALID;
    } else if (status == SQLITE_ROW) {
        const char *hash = (const char *)sqlite3_column_text(stmt, 1);
        if (hash && crypto_pwhash_str_verify(hash, password, strlen(password)) == 0) {
            *user_id = sqlite3_column_int64(stmt, 0);
            result = LOGIN_OK;
        } else if (hash) {
            result = LOGIN_INVALID;
        }
    }
    sqlite3_finalize(stmt);
    return result;
}

/**
 * @brief Cập nhật tên hiển thị của tài khoản đang đăng nhập.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in] user_id ID tài khoản đang thao tác.
 * @param[in] display_name Tên hiển thị mới, tối đa 64 ký tự.
 * @return ACCOUNT_OK khi cập nhật đúng một dòng, ACCOUNT_INVALID_NAME khi tên sai, ACCOUNT_ERROR khi ghi thất bại.
 */
enum account_result auth_update_profile(sqlite3 *db, sqlite3_int64 user_id,
                                        const char *display_name) {
    if (!valid_name(display_name, 64))
        return ACCOUNT_INVALID_NAME;

    sqlite3_stmt *stmt = NULL;
    const char *sql = "UPDATE users SET display_name=? WHERE id=?";
    int status = sqlite3_prepare_v2(db, sql, -1, &stmt, NULL);
    if (status == SQLITE_OK)
        status = sqlite3_bind_text(stmt, 1, display_name, -1, SQLITE_STATIC);
    if (status == SQLITE_OK)
        status = sqlite3_bind_int64(stmt, 2, user_id);
    if (status == SQLITE_OK)
        status = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    return status == SQLITE_DONE && sqlite3_changes(db) == 1 ? ACCOUNT_OK : ACCOUNT_ERROR;
}

/**
 * @brief Xác minh mật khẩu hiện tại trước khi thay bằng mật khẩu mới.
 * @param[in] db Kết nối SQLite đang mở.
 * @param[in] user_id ID tài khoản đang thao tác.
 * @param[in] current Mật khẩu hiện tại.
 * @param[in] replacement Mật khẩu mới, dài từ 8 đến 128 byte.
 * @return ACCOUNT_OK khi đổi thành công hoặc mã lỗi mật khẩu, tài khoản hay lưu trữ.
 * @note Sao chép chuỗi băm cũ trước khi finalize. Điều kiện UPDATE kiểm tra lại chuỗi băm để tránh ghi đè thay đổi đồng thời.
 */
enum account_result auth_change_password(sqlite3 *db, sqlite3_int64 user_id,
                                         const char *current, const char *replacement) {
    if (!valid_password(replacement))
        return ACCOUNT_INVALID_PASSWORD;
    if (!current || !*current || strlen(current) > 128)
        return ACCOUNT_WRONG_PASSWORD;

    sqlite3_stmt *stmt = NULL;
    const char *sql = "SELECT password_hash FROM users WHERE id=?";
    int status = sqlite3_prepare_v2(db, sql, -1, &stmt, NULL);
    if (status == SQLITE_OK)
        status = sqlite3_bind_int64(stmt, 1, user_id);
    if (status == SQLITE_OK)
        status = sqlite3_step(stmt);

    char previous[crypto_pwhash_STRBYTES];
    const unsigned char *stored = status == SQLITE_ROW ? sqlite3_column_text(stmt, 0) : NULL;
    if (!stored || sqlite3_column_bytes(stmt, 0) >= (int)sizeof(previous)) {
        sqlite3_finalize(stmt);
        return ACCOUNT_ERROR;
    }
    strcpy(previous, (const char *)stored);
    sqlite3_finalize(stmt);

    enum account_result result = ACCOUNT_ERROR;
    char hash[crypto_pwhash_STRBYTES];
    if (crypto_pwhash_str_verify(previous, current, strlen(current)) != 0) {
        result = ACCOUNT_WRONG_PASSWORD;
    } else if (hash_password(hash, replacement) == 0) {
        /* Tránh ghi đè nếu mật khẩu đã đổi trong lúc tính chuỗi băm mới. */
        sql = "UPDATE users SET password_hash=? WHERE id=? AND password_hash=?";
        status = sqlite3_prepare_v2(db, sql, -1, &stmt, NULL);
        if (status == SQLITE_OK)
            status = sqlite3_bind_text(stmt, 1, hash, -1, SQLITE_STATIC);
        if (status == SQLITE_OK)
            status = sqlite3_bind_int64(stmt, 2, user_id);
        if (status == SQLITE_OK)
            status = sqlite3_bind_text(stmt, 3, previous, -1, SQLITE_STATIC);
        if (status == SQLITE_OK)
            status = sqlite3_step(stmt);
        sqlite3_finalize(stmt);
        if (status == SQLITE_DONE && sqlite3_changes(db) == 1)
            result = ACCOUNT_OK;
    }
    sodium_memzero(previous, sizeof(previous));
    sodium_memzero(hash, sizeof(hash));
    return result;
}
