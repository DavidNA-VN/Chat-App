/**
 * @file database.c
 * @brief Mở SQLite và hỗ trợ tìm kiếm tên tiếng Việt.
 *
 * Đăng ký lower_name() trên kết nối và kiểm tra các cột cần cho schema 4.
 */
#include "database.h"
#include <stdio.h>
#include <stdlib.h>
#include <wctype.h>

/**
 * @brief Chuyển tên UTF-8 thành chữ thường cho truy vấn tìm kiếm của SQLite.
 * @param[out] ctx Ngữ cảnh để trả kết quả cho SQLite.
 * @param[in] argc Số đối số của hàm SQL, luôn bằng 1.
 * @param[in] args Mảng đối số, phần tử đầu tiên chứa tên cần đổi.
 * @note Dùng locale của server để đổi hoa thường tiếng Việt. SQLite sao chép chuỗi kết quả trước khi hàm trả về.
 */
static void lower_name(sqlite3_context *ctx, int argc, sqlite3_value **args) {
    (void)argc;
    const char *text = (const char *)sqlite3_value_text(args[0]);
    /* Tên và từ khóa tìm kiếm đều có tối đa 256 byte UTF-8. */
    wchar_t letters[257];
    char result[257];
    if (!text)
        return;
    size_t count = mbstowcs(letters, text, 257);
    if (count > 256)
        return;
    for (size_t i = 0; i < count; i++)
        letters[i] = towlower(letters[i]);
    size_t bytes = wcstombs(result, letters, sizeof(result));
    if (bytes <= 256)
        sqlite3_result_text(ctx, result, (int)bytes, SQLITE_TRANSIENT);
}

/**
 * @brief Mở database có sẵn, đăng ký hàm tìm tên và bật khóa ngoại.
 * @param[in] path Đường dẫn tới file SQLite đã khởi tạo.
 * @return Kết nối SQLite đã kiểm tra hoặc NULL nếu mở hay kiểm tra cấu trúc thất bại.
 * @note Các câu SELECT LIMIT 0 kiểm tra cột bắt buộc. Bên gọi đóng kết nối bằng sqlite3_close().
 */
sqlite3 *database_open(const char *path) {
    sqlite3 *db = NULL;
    /* Tránh tạo nhầm database rỗng khi chạy server từ thư mục khác. */
    int status = sqlite3_open_v2(path, &db, SQLITE_OPEN_READWRITE, NULL);
    if (status == SQLITE_OK)
        status = sqlite3_create_function(db, "lower_name", 1, SQLITE_UTF8 | SQLITE_DETERMINISTIC,
                                         NULL, lower_name, NULL, NULL);
    if (status == SQLITE_OK)
        status = sqlite3_exec(db, "PRAGMA foreign_keys = ON", NULL, NULL, NULL);
    /* Kiểm tra cấu trúc bảng bằng LIMIT 0 trước khi phục vụ kết nối. */
    if (status == SQLITE_OK)
        status = sqlite3_exec(db, "SELECT id, username, password_hash, display_name, created_at FROM users LIMIT 0",
                              NULL, NULL, NULL);
    if (status == SQLITE_OK)
        status = sqlite3_exec(db, "SELECT closed_at FROM chat_groups LIMIT 0", NULL, NULL, NULL);
    if (status == SQLITE_OK)
        status = sqlite3_exec(db, "SELECT level FROM activity_logs LIMIT 0", NULL, NULL, NULL);
    if (status != SQLITE_OK) {
        fprintf(stderr, "Database %s: %s\n", path, sqlite3_errmsg(db));
        sqlite3_close(db);
        return NULL;
    }
    return db;
}
