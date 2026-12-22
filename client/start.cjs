/** Chạy từ WSL bằng node.exe mà không qua CMD vốn không hỗ trợ thư mục UNC. */
const { cpSync, existsSync, mkdirSync, mkdtempSync, renameSync } = require("node:fs");
const { dirname, join } = require("node:path");
const { execFileSync } = require("node:child_process");

/** Electron Windows cần chạy các tiến trình con từ ổ cục bộ, không phải ổ mạng WSL. */
function electronPath() {
  const executable = require("electron");
  if (process.platform !== "win32" || !executable.startsWith("\\\\")) return executable;

  const root = join(process.env.LOCALAPPDATA, "Tram");
  const version = require("electron/package.json").version;
  const target = join(root, "electron-" + version + "-" + process.arch);
  if (!existsSync(target)) {
    mkdirSync(root, { recursive: true });
    const temp = mkdtempSync(join(root, "install-"));
    cpSync(dirname(executable), temp, { recursive: true });
    renameSync(temp, target);
  }
  return join(target, "electron.exe");
}

if (require.main === module) {
  const options = { cwd: __dirname, stdio: "inherit" };
  execFileSync(process.execPath, [require.resolve("typescript/bin/tsc"), "-p", "tsconfig.json"], options);
  execFileSync(electronPath(), [__dirname, ...process.argv.slice(2)], options);
}

module.exports = electronPath;
