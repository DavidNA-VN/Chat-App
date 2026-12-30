/**
 * @file frame.c
 * @brief Đóng và tách frame TCP dùng chung cho client và server.
 *
 * Mỗi frame gồm header 4 byte theo thứ tự byte mạng và payload dài 1 đến 65.536 byte.
 * Mỗi kết nối có reader riêng để giữ dữ liệu nhận dở.
 */
#include "frame.h"

#include <arpa/inet.h>
#include <stdlib.h>
#include <string.h>

/**
 * @brief Đóng gói dữ liệu thành một frame liên tục để gửi qua TCP.
 * @param[in] payload Vùng dữ liệu của bản tin.
 * @param[in] size Số byte payload, từ 1 đến FRAME_MAX_PAYLOAD.
 * @param[out] wire Nhận con trỏ tới frame được cấp phát.
 * @param[out] wire_size Nhận tổng số byte của header và payload.
 * @return 0 nếu thành công, -1 nếu kích thước sai hoặc cấp phát thất bại.
 * @note Header 4 byte theo thứ tự byte mạng chỉ chứa độ dài payload. Bên gọi giải phóng wire sau khi gửi xong.
 */
int frame_encode(const void *payload, size_t size, uint8_t **wire,
                 size_t *wire_size) {
    if (size == 0 || size > FRAME_MAX_PAYLOAD)
        return -1;

    uint8_t *buffer = malloc(FRAME_HEADER_SIZE + size);
    if (!buffer)
        return -1;

    /* Chuyển độ dài sang big-endian trước khi chép vào 4 byte đầu. */
    uint32_t header = htonl((uint32_t)size);
    memcpy(buffer, &header, sizeof(header));
    memcpy(buffer + FRAME_HEADER_SIZE, payload, size);
    *wire = buffer;
    *wire_size = FRAME_HEADER_SIZE + size;
    return 0;
}

/**
 * @brief Chép phần còn thiếu của header hoặc payload từ đoạn vừa nhận.
 * @param[out] dest Vùng đích đủ chỗ cho số byte cần chép.
 * @param[in] needed Số byte còn thiếu ở vùng đích.
 * @param[in] input Con trỏ tới byte tiếp theo trong đoạn vừa nhận.
 * @param[in,out] remaining Số byte chưa xử lý trong đoạn đầu vào.
 * @return Số byte thực tế đã chép, tối đa bằng số byte còn lại trong input.
 * @note Dịch con trỏ nguồn và giảm remaining để lần đọc sau bắt đầu đúng vị trí.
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
 * @brief Tách tối đa một frame từ luồng TCP của một kết nối.
 * @param[in,out] reader Trạng thái đọc frame của một kết nối.
 * @param[in] input Con trỏ tới byte tiếp theo trong đoạn vừa nhận.
 * @param[in,out] remaining Số byte chưa xử lý trong đoạn đầu vào.
 * @param[out] payload Nhận vùng nhớ payload khi trả FRAME_READY.
 * @param[out] size Nhận số byte payload khi trả FRAME_READY.
 * @return FRAME_READY khi đủ frame, FRAME_PENDING khi thiếu byte, FRAME_ERROR khi độ dài sai hoặc hết bộ nhớ.
 * @note Giữ reader qua các lần recv(). Khi đủ frame, bên gọi nhận quyền sở hữu payload và phải free(). Nếu còn byte, gọi lại để đọc frame tiếp theo.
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
        /* Đổi về thứ tự byte của máy và kiểm tra giới hạn trước khi cấp phát. */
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
 * @brief Giải phóng phần payload đang nhận dở và đặt lại trạng thái đọc.
 * @param[in,out] reader Trạng thái đọc frame của một kết nối.
 */
void frame_reader_clear(struct frame_reader *reader) {
    free(reader->payload);
    *reader = (struct frame_reader){0};
}
