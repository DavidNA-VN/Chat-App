import { Buffer } from "node:buffer";

const HEADER_SIZE = 4;
export const MAX_PAYLOAD = 65536;

/**
 * Kiểm tra số byte lấy từ header hoặc tính từ chuỗi trước khi cấp phát.
 * @throws RangeError khi payload rỗng hoặc vượt MAX_PAYLOAD.
 */
function checkLength(length: number): void {
  if (length === 0 || length > MAX_PAYLOAD) {
    throw new RangeError("Frame payload must contain 1 to 65536 bytes");
  }
}

/**
 * Đóng gói chuỗi thành frame dùng chung định dạng với server C.
 * @param payload Chuỗi JSON đã được tuần tự hóa.
 * @returns Buffer gồm độ dài UTF-8 theo byte (4 byte big-endian) và payload.
 * @throws RangeError khi độ dài UTF-8 nằm ngoài khoảng 1 đến MAX_PAYLOAD.
 */
export function encodeFrame(payload: string): Buffer {
  const length = Buffer.byteLength(payload, "utf8");
  checkLength(length);
  const frame = Buffer.allocUnsafe(HEADER_SIZE + length);
  frame.writeUInt32BE(length, 0);
  frame.write(payload, HEADER_SIZE, length, "utf8");
  return frame;
}

/** Mỗi socket dùng một reader riêng trong suốt vòng đời kết nối. */
export class FrameReader {
  private header = Buffer.alloc(HEADER_SIZE);
  private payload: Buffer | undefined;
  private used = 0;

  /**
   * Ghép dữ liệu mới với phần header hoặc payload còn dở từ lần đọc trước.
   * @param chunk Các byte nhận từ sự kiện data của socket, theo thứ tự đến.
   * @returns Các payload UTF-8 hoàn chỉnh theo thứ tự trên luồng TCP.
   * Mảng rỗng nếu cần thêm byte để hoàn tất frame đầu tiên.
   * @throws RangeError khi header khai báo độ dài sai. Bên gọi đóng socket
   * và bỏ reader vì ranh giới của các frame tiếp theo không còn đáng tin cậy.
   */
  read(chunk: Buffer): string[] {
    const messages: string[] = [];
    let offset = 0;
    while (offset < chunk.length) {
      const target = this.payload ?? this.header;
      const count = Math.min(target.length - this.used, chunk.length - offset);
      chunk.copy(target, this.used, offset, offset + count);
      this.used += count;
      offset += count;

      if (this.used === target.length) {
        this.used = 0;
        if (this.payload) {
          // Chỉ giải mã khi đủ payload vì một ký tự UTF-8 có thể nằm giữa hai chunk.
          messages.push(this.payload.toString("utf8"));
          this.payload = undefined;
        } else {
          const length = this.header.readUInt32BE(0);
          checkLength(length);
          this.payload = Buffer.allocUnsafe(length);
        }
      }
    }
    return messages;
  }
}
