#include "auth.h"
#include <sodium.h>
#include <string.h>

/** Đếm ký tự Unicode theo cách SQLite tính length() trên chuỗi UTF-8. */
static int valid_username(const char *name) {
    if (!name || !*name || *name == ' ')
        return 0;

    size_t characters = 0;
    const unsigned char *p = (const unsigned char *)name;
    for (; *p; p++) {
        if (*p < 32 || *p == 127)
            return 0;
        if ((*p & 0xc0) != 0x80 && ++characters > 32)
            return 0;
    }
    return p[-1] != ' ';
}

enum register_result auth_register(sqlite3 *db, const char *username,
                                   const char *password, sqlite3_int64 *user_id) {
    if (!valid_username(username))
        return REGISTER_INVALID_USERNAME;
    size_t length = password ? strlen(password) : 0;
    if (length < 8 || length > 128)
        return REGISTER_INVALID_PASSWORD;

    /* Chuỗi mã hóa của libsodium chứa cả salt và tham số để xác minh khi đăng nhập. */
    char hash[crypto_pwhash_STRBYTES];
    if (crypto_pwhash_str_alg(hash, password, length,
                              crypto_pwhash_OPSLIMIT_INTERACTIVE,
                              crypto_pwhash_MEMLIMIT_INTERACTIVE,
                              crypto_pwhash_ALG_ARGON2ID13) != 0)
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
    if (sqlite3_changes(db) == 0)
        return REGISTER_USERNAME_TAKEN;
    *user_id = sqlite3_last_insert_rowid(db);
    return REGISTER_OK;
}

enum login_result auth_login(sqlite3 *db, const char *username,
                             const char *password, sqlite3_int64 *user_id) {
    if (!valid_username(username) || !password || !*password || strlen(password) > 128)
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
