const { contextBridge, ipcRenderer } = require("electron") as typeof import("electron");

contextBridge.exposeInMainWorld("chat", {
  connect: () => ipcRenderer.invoke("chat:connect"),
  request: (action: string, data: object) => ipcRenderer.invoke("chat:request", action, data),
  onEvent: (receive: (message: unknown) => void) =>
    ipcRenderer.on("chat:event", (_event, message) => receive(message)),
  onClose: (receive: () => void) => ipcRenderer.on("chat:closed", () => receive()),
  onStyleChange: (receive: () => void) => ipcRenderer.on("chat:reload-style", () => receive()),
});
