import { app, BrowserWindow, ipcMain, Menu } from "electron";
import { spawn } from "node:child_process";
import { watch } from "node:fs";
import { join } from "node:path";
import { startClient } from "./client-process";

const connections = new Map<number, ReturnType<typeof startClient>>();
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
        closeConnection(id);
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

/** Xóa tham chiếu trước khi đóng để tiến trình cũ không ảnh hưởng lần kết nối sau. */
function closeConnection(id: number) {
  const client = connections.get(id);
  connections.delete(id);
  client?.close();
}

/** Dùng chung kết quả ping khi một cửa sổ gọi kết nối nhiều lần liên tiếp. */
ipcMain.handle("chat:connect", async ({ sender }) => {
  const id = sender.id;
  const previous = connections.get(id);
  if (previous) return previous.ready;
  const client = startClient((event) => {
    if (connections.get(id) === client && !sender.isDestroyed()) sender.send("chat:event", event);
  }, () => {
    if (connections.get(id) !== client) return;
    connections.delete(id);
    if (!sender.isDestroyed()) sender.send("chat:closed");
  });
  connections.set(id, client);
  try {
    await client.ready;
  } catch (error) {
    if (connections.get(id) === client) closeConnection(id);
    throw error;
  }
});

/** Chuyển yêu cầu của renderer tới đúng client C của cửa sổ hiện tại. */
ipcMain.handle("chat:request", async ({ sender }, action: string, data: object) => {
  const client = connections.get(sender.id);
  if (!client) throw new Error("Không thể tiếp tục. Vui lòng đăng nhập lại.");
  await client.ready;
  return client.request(action, data);
});

/** Mỗi cửa sổ có một phiên riêng, kể cả khi mở bằng Ctrl+N. */
function openWindow() {
  const win = new BrowserWindow({
    width: 1280, height: 820, minWidth: 720, minHeight: 570, title: app.getName(),
    icon: join(desktopDir, "chat-icon.png"),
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
  win.webContents.on("did-start-loading", () => closeConnection(id));
  win.webContents.on("render-process-gone", () => closeConnection(id));
  win.on("closed", () => closeConnection(id));
  void win.loadFile(join(__dirname, "../../src/desktop/index.html"));
}

app.setName("CHAT_APP");
app.whenReady().then(() => {
  if (process.argv.includes("--watch-ui")) watchInterface();
  Menu.setApplicationMenu(null);
  openWindow();
});
app.on("window-all-closed", () => app.quit());
