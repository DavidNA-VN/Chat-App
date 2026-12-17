#ifndef PROTOCOL_H
#define PROTOCOL_H

#include <stddef.h>
#include <stdint.h>

/**
 * Xử lý một payload JSON đầy đủ, kể cả khi không có byte NUL kết thúc.
 * @return Chuỗi phản hồi do bên gọi giải phóng bằng free(), hoặc NULL khi
 * không tạo được phản hồi. Lỗi yêu cầu được trả về trong JSON.
 */
char *protocol_handle(const uint8_t *payload, size_t size);

#endif
