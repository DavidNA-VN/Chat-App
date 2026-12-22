import { app, BrowserWindow, ipcMain, Menu } from "electron";
import { spawn } from "node:child_process";
import { watch } from "node:fs";
import { join } from "node:path";
import { connectTcp, type TcpClient } from "./tcp-client";

type Pending = { resolve: (value: unknown) => void; reject: (error: Error) => void;
  timer: ReturnType<typeof setTimeout> };
type Connection = { tcp?: TcpClient; next: number; pending: Map<number, Pending> };
const connections = new Map<number, Connection>();
const desktopDir = join(__dirname, "../../src/desktop");

/** Theo dõi giao diện khi chạy npm run dev. */
function watchInterface() {
  const compiler = spawn(process.execPath, [require.resolve("typescript/bin/tsc"), "--watch"],
    { cwd: join(__dirname, "../.."), env: { ...process.env, ELECTRON_RUN_AS_NODE: "1" },
      stdio: "inherit", windowsHide: true });
  compiler.on("error", (error) => console.error(error.message));
  let scheduled: ReturnType<typeof setTimeout> | undefined;
  const refresh = () => {
    clearTimeout(scheduled);
    scheduled = setTimeout(() => {
      for (const window of BrowserWindow.getAllWindows()) {
        const id = window.webContents.id;
        const connection = connections.get(id);
        if (connection) closeConnection(id, connection);
        window.webContents.reload();
      }
    }, 160);
  };
  const files = watch(desktopDir, (_event, name) => {
    if (name === "index.html") refresh();
    if (name === "style.css")
      for (const window of BrowserWindow.getAllWindows()) window.webContents.send("chat:reload-style");
  });
  const output = watch(join(__dirname, "../desktop"), (_event, name) => {
    if (name === "renderer.js") refresh();
  });
  app.once("will-quit", () => {
    clearTimeout(scheduled);
    files.close();
    output.close();
    compiler.kill();
  });
}

function closeConnection(id: number, connection: Connection) {
  if (connections.get(id) !== connection) return;
  connections.delete(id);
  connection.tcp?.close();
  for (const pending of connection.pending.values()) {
    clearTimeout(pending.timer);
    pending.reject(new Error("Kết nối đã đóng."));
  }
  connection.pending.clear();
}

ipcMain.handle("chat:connect", async ({ sender }) => {
  const host = process.env.WEBCHAT_HOST?.trim() || "127.0.0.1";
  const port = Number(process.env.WEBCHAT_PORT || 5500);
  const id = sender.id;
  const previous = connections.get(id);
  if (previous?.tcp) return;
  if (previous) closeConnection(id, previous);
  const connection: Connection = { next: 1, pending: new Map() };
  connections.set(id, connection);
  try {
    const tcp = await connectTcp(host.trim(), port, (payload) => {
      if (connections.get(id) !== connection) return;
      let message;
      try { message = JSON.parse(payload); } catch { return; }
      if (message?.type === "event" && !sender.isDestroyed()) sender.send("chat:event", message);
      if (message?.type !== "response") return;
      const pending = connection.pending.get(message.id);
      if (!pending) return;
      connection.pending.delete(message.id);
      clearTimeout(pending.timer);
      if (message.ok) pending.resolve(message.data);
      else pending.reject(new Error(String(message.error?.message ?? "Yêu cầu thất bại.")));
    }, () => {
      if (connections.get(id) !== connection) return;
      closeConnection(id, connection);
      if (!sender.isDestroyed()) sender.send("chat:closed");
    });
    if (connections.get(id) === connection) connection.tcp = tcp;
    else tcp.close();
  } catch (error) {
    closeConnection(id, connection);
    throw error;
  }
});

ipcMain.handle("chat:request", ({ sender }, action: string, data: object) => {
  const connection = connections.get(sender.id);
  const tcp = connection?.tcp;
  if (!connection || !tcp) throw new Error("Không thể tiếp tục. Vui lòng đăng nhập lại.");
  const id = connection.next++;
  return new Promise((resolve, reject) => {
    const timer = setTimeout(() => {
      connection.pending.delete(id);
      reject(new Error("Thao tác mất nhiều thời gian. Vui lòng thử lại."));
    }, 12000);
    connection.pending.set(id, { resolve, reject, timer });
    tcp.send(JSON.stringify({ type: "request", id, action, data })).catch((error) => {
      clearTimeout(timer);
      connection.pending.delete(id);
      reject(error);
    });
  });
});

function openWindow() {
  const win = new BrowserWindow({
    width: 1280, height: 820, minWidth: 720, minHeight: 570, title: "Trạm",
    icon: join(desktopDir, "tram-mark.png"),
    webPreferences: { preload: join(__dirname, "preload.js"), sandbox: true,
      contextIsolation: true, nodeIntegration: false },
  });
  const id = win.webContents.id;
  win.webContents.on("before-input-event", (event, input) => {
    if (input.type === "keyDown" && !input.isAutoRepeat && !input.alt && !input.shift &&
        (process.platform === "darwin" ? input.meta : input.control) &&
        input.key.toLowerCase() === "n") {
      event.preventDefault();
      openWindow();
    }
  });
  win.webContents.setWindowOpenHandler(() => ({ action: "deny" }));
  win.webContents.on("will-navigate", (event) => event.preventDefault());
  win.on("closed", () => {
    const connection = connections.get(id);
    if (connection) closeConnection(id, connection);
  });
  void win.loadFile(join(__dirname, "../../src/desktop/index.html"));
}

app.whenReady().then(() => {
  if (process.argv.includes("--watch-ui")) watchInterface();
  Menu.setApplicationMenu(null);
  openWindow();
});
app.on("window-all-closed", () => app.quit());
