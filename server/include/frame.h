#ifndef FRAME_H
#define FRAME_H

#include <stddef.h>
#include <stdint.h>

#define FRAME_HEADER_SIZE 4u
#define FRAME_MAX_PAYLOAD 65536u

/** Mỗi kết nối dùng một reader riêng, khởi tạo bằng {0}. */
struct frame_reader {
    uint8_t header[FRAME_HEADER_SIZE];
    size_t header_used;
    uint8_t *payload;
    size_t length;
    size_t used;
};

enum frame_result { FRAME_ERROR = -1, FRAME_PENDING, FRAME_READY };

/**
 * Đóng gói payload với header 4 byte big-endian để gửi qua TCP.
 * @param[in] payload Vùng nhớ chứa các byte cần gửi.
 * @param[in] size Số byte payload, từ 1 đến FRAME_MAX_PAYLOAD.
 * @param[out] wire Buffer mới chứa cả header và bản sao payload.
 * @param[out] wire_size Tổng số byte cần gửi. Bên gọi giữ buffer qua các
 * lần ghi một phần và gọi free(*wire) sau khi gửi xong hoặc hủy gửi.
 * @return 0 khi thành công, -1 nếu độ dài sai hoặc cấp phát thất bại.
 * Hai tham số đầu ra chỉ được gán khi thành công.
 */
int frame_encode(const void *payload, size_t size, uint8_t **wire,
                 size_t *wire_size);

/**
 * Đọc tối đa một frame từ đoạn dữ liệu hiện tại của một kết nối.
 * @param[in,out] reader Giữ header và payload đang nhận dở giữa các lần đọc.
 * @param[in,out] input Con trỏ đến byte kế tiếp, được dịch qua phần đã đọc.
 * @param[in,out] remaining Số byte còn lại trong đoạn dữ liệu tại *input.
 * @param[out] payload Khi FRAME_READY, bên gọi nhận buffer và phải free()
 * sau khi xử lý. Dùng *size để đọc vì buffer không có byte NUL kết thúc.
 * @param[out] size Số byte trong payload, chỉ có giá trị mới khi FRAME_READY.
 * @retval FRAME_READY Đã lấy một frame. Gọi tiếp nếu *remaining còn byte.
 * @retval FRAME_PENDING Đã dùng hết đoạn hiện tại. Giữ reader cho lần recv() sau.
 * @retval FRAME_ERROR Độ dài sai hoặc cấp phát thất bại. Đóng kết nối và
 * gọi frame_reader_clear() để dọn trạng thái.
 */
enum frame_result frame_read(struct frame_reader *reader, const uint8_t **input,
                             size_t *remaining, uint8_t **payload, size_t *size);

/**
 * Giải phóng payload còn nằm trong reader và đặt lại trạng thái ban đầu.
 * @param[in,out] reader Reader của kết nối cần dọn. Các payload đã trả về
 * qua FRAME_READY thuộc trách nhiệm giải phóng của bên gọi.
 */
void frame_reader_clear(struct frame_reader *reader);

#endif
