import { spawn } from "node:child_process";
import { join, resolve } from "node:path";
import { createInterface } from "node:readline";

const MAX_PAYLOAD = 65536; // FRAME_MAX_PAYLOAD của common/include/frame.h
const TIMEOUT_MS = 12000;
type Pending = {
  resolve: (data: unknown) => void;
  reject: (error: Error) => void;
  timer: ReturnType<typeof setTimeout>;
};

/** Chạy binary POSIX trực tiếp trên Linux hoặc qua đúng bản WSL chứa dự án. */
function spawnClient(host: string, port: number) {
  const root = resolve(__dirname, "../../..");
  const args = [host, String(port)];
  const options = { windowsHide: true };
  if (process.platform !== "win32")
    return spawn(join(root, "build", "chat-client"), args, options);

  // Đường dẫn UNC của WSL chứa cả tên bản Linux và đường dẫn trong Linux.
  const unc = /^\\\\(?:wsl\.localhost|wsl\$)\\([^\\]+)\\(.+)$/i.exec(root);
  const distro = unc?.[1] ?? process.env.WEBCHAT_WSL_DISTRO;
  const cwd = unc ? "/" + unc[2].replaceAll("\\", "/") : root;
  return spawn("wsl.exe", [
    ...(distro ? ["-d", distro] : []),
    "--cd", cwd, "--exec", "./build/chat-client", ...args,
  ], options);
}

/**
 * Mỗi cửa sổ sở hữu một tiến trình C và một bảng yêu cầu đang chờ.
 * Electron chỉ trao đổi JSON từng dòng. Client C quản lý socket và đóng frame.
 */
export function startClient(onEvent: (event: unknown) => void, onClose: () => void) {
  const host = process.env.WEBCHAT_HOST?.trim() || "127.0.0.1";
  const port = Number(process.env.WEBCHAT_PORT ?? 5500);
  if (!Number.isInteger(port) || port < 1 || port > 65535)
    throw new Error("Cổng TCP không hợp lệ.");

  const child = spawnClient(host, port);
  const pending = new Map<number, Pending>();
  let next = 1;
  let closed = false;
  let connected = false;

  /** Đóng stdin để client C nhận EOF. Dọn cả yêu cầu chưa có phản hồi. */
  function close() {
    if (closed) return;
    closed = true;
    child.stdin.end();
    for (const item of pending.values()) {
      clearTimeout(item.timer);
      item.reject(new Error("Kết nối đã đóng."));
    }
    pending.clear();
    if (child.exitCode === null && child.signalCode === null) {
      const timer = setTimeout(() => child.kill(), 1000);
      timer.unref();
      child.once("close", () => clearTimeout(timer));
    }
    if (connected) onClose();
  }

  /** Ghép theo ID vì sự kiện có thể đến giữa hai phản hồi. */
  function receive(line: string) {
    if (closed) return;
    let message;
    try { message = JSON.parse(line); }
    catch { return close(); }
    if (message?.type === "event") return onEvent(message);
    if (message?.type !== "response") return close();
    const item = pending.get(message.id);
    if (!item) return;
    pending.delete(message.id);
    clearTimeout(item.timer);
    if (message.ok) item.resolve(message.data);
    else item.reject(new Error(message.error?.message ?? "Yêu cầu thất bại."));
  }

  /** Ghi trọn một dòng UTF-8, không đưa dữ liệu đăng nhập vào tham số dòng lệnh. */
  async function request(action: string, data: object = {}) {
    if (closed) throw new Error("Kết nối đã đóng.");
    const id = next++;
    const payload = JSON.stringify({ type: "request", id, action, data });
    if (Buffer.byteLength(payload) > MAX_PAYLOAD)
      throw new Error("Yêu cầu vượt quá 65.536 byte.");
    return new Promise<unknown>((resolve, reject) => {
      const timer = setTimeout(() => {
        pending.delete(id);
        reject(new Error("Thao tác mất quá nhiều thời gian. Vui lòng thử lại."));
      }, TIMEOUT_MS);
      pending.set(id, { resolve, reject, timer });
      child.stdin.write(payload + "\n", (error) => { if (error) close(); });
    });
  }

  // readline ghép dòng bị chia nhỏ, kể cả khi một ký tự UTF-8 nằm giữa hai lần đọc.
  const lines = createInterface({ input: child.stdout, crlfDelay: Infinity });
  lines.on("line", receive);
  lines.on("error", close);
  child.stderr.setEncoding("utf8").on("data", text => console.error(text.trimEnd()));
  child.stderr.on("error", close);
  child.stdin.on("error", close);
  child.on("error", close);
  child.once("close", close);

  // spawn thành công chưa bảo đảm client C đã kết nối được tới server.
  const ready = request("ping").then((reply) => {
    if (closed || !(reply as { pong?: boolean })?.pong)
      throw new Error("Không nhận được phản hồi từ server.");
    connected = true;
  }).catch((error) => {
    close();
    throw error;
  });
  return { ready, request, close };
}
