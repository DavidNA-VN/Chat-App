#ifndef DATABASE_H
#define DATABASE_H

#include <sqlite3.h>

/**
 * Mở database đã chạy migration và bật khóa ngoại cho kết nối này.
 * @return Kết nối do bên gọi đóng bằng sqlite3_close(), hoặc NULL khi lỗi.
 */
sqlite3 *database_open(const char *path);

#endif
