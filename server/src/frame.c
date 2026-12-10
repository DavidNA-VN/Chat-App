#include "frame.h"

#include <arpa/inet.h>
#include <stdlib.h>
#include <string.h>

/**
 * Tạo một buffer liên tục để bên gửi có thể tiếp tục từ đúng byte sau mỗi lần ghi.
 */
int frame_encode(const void *payload, size_t size, uint8_t **wire,
                 size_t *wire_size) {
    if (size == 0 || size > FRAME_MAX_PAYLOAD)
        return -1;

    uint8_t *buffer = malloc(FRAME_HEADER_SIZE + size);
    if (!buffer)
        return -1;

    uint32_t header = htonl((uint32_t)size);
    memcpy(buffer, &header, sizeof(header));
    memcpy(buffer + FRAME_HEADER_SIZE, payload, size);
    *wire = buffer;
    *wire_size = FRAME_HEADER_SIZE + size;
    return 0;
}

/**
 * Chép tối đa needed byte vào dest và cập nhật vị trí đọc trong đoạn đầu vào.
 * @return Số byte thực tế đã chép để reader cập nhật tiến độ.
 */
static size_t take_bytes(uint8_t *dest, size_t needed, const uint8_t **input,
                         size_t *remaining) {
    size_t count = needed < *remaining ? needed : *remaining;
    if (count) {
        memcpy(dest, *input, count);
        *input += count;
        *remaining -= count;
    }
    return count;
}

/**
 * Ghép đủ header trước khi cấp phát payload. Mỗi lần gọi dừng ở cuối
 * frame đầu tiên để bên gọi có thể xử lý ngay và đọc tiếp phần còn lại.
 */
enum frame_result frame_read(struct frame_reader *reader, const uint8_t **input,
                             size_t *remaining, uint8_t **payload, size_t *size) {
    if (!reader->payload) {
        reader->header_used += take_bytes(reader->header + reader->header_used,
            FRAME_HEADER_SIZE - reader->header_used, input, remaining);
        if (reader->header_used < FRAME_HEADER_SIZE)
            return FRAME_PENDING;

        uint32_t header;
        memcpy(&header, reader->header, sizeof(header));
        reader->length = ntohl(header);
        if (reader->length == 0 || reader->length > FRAME_MAX_PAYLOAD)
            return FRAME_ERROR;
        reader->payload = malloc(reader->length);
        if (!reader->payload)
            return FRAME_ERROR;
    }

    reader->used += take_bytes(reader->payload + reader->used,
                               reader->length - reader->used, input, remaining);
    if (reader->used < reader->length)
        return FRAME_PENDING;

    /* Chuyển quyền sở hữu payload trước khi đặt lại reader cho frame kế tiếp. */
    *payload = reader->payload;
    *size = reader->length;
    *reader = (struct frame_reader){0};
    return FRAME_READY;
}

/**
 * Dọn phần frame còn dang dở khi kết nối kết thúc.
 */
void frame_reader_clear(struct frame_reader *reader) {
    free(reader->payload);
    *reader = (struct frame_reader){0};
}
