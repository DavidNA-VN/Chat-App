import { createConnection } from "node:net";
import { encodeFrame, FrameReader } from "./frame";

export interface TcpClient {
  /** Gửi chuỗi JSON. Promise hoàn tất khi socket đã ghi frame vào luồng TCP. */
  send(payload: string): Promise<void>;
  /** Kết thúc kết nối sau khi gửi hết dữ liệu đang chờ ghi. */
  close(): void;
}

/**
 * Mở một kết nối TCP cho Electron Main. Promise bị từ chối nếu kết nối thất bại.
 * onMessage nhận từng payload hoàn chỉnh theo thứ tự trên luồng.
 * Sau khi kết nối thành công, onClose được gọi một lần khi socket đóng.
 */
export async function connectTcp(
  host: string,
  port: number,
  onMessage: (payload: string) => void,
  onClose: (error?: Error) => void,
): Promise<TcpClient> {
  const socket = createConnection({ host, port });
  const reader = new FrameReader();
  let connected = false;
  let failure: Error | undefined;

  socket.on("data", (chunk: Buffer) => {
    let messages: string[];
    try {
      messages = reader.read(chunk);
    } catch (error) {
      socket.destroy(error instanceof Error ? error : new Error(String(error)));
      return;
    }
    for (const message of messages) onMessage(message);
  });

  await new Promise<void>((resolve, reject) => {
    socket.on("error", (error) => {
      failure = error;
      if (!connected) reject(error);
    });
    socket.once("close", () => {
      if (connected) onClose(failure);
      else reject(failure ?? new Error("Socket closed before connection"));
    });
    socket.once("connect", () => {
      connected = true;
      resolve();
    });
  });

  return {
    async send(payload) {
      if (!socket.writable) throw new Error("Socket is closed");
      const frame = encodeFrame(payload);
      await new Promise<void>((resolve, reject) => {
        socket.write(frame, (error) => error ? reject(error) : resolve());
      });
    },
    close() {
      socket.end();
    },
  };
}
