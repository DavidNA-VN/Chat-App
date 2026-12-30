"""Kiểm thử mục 2 bằng TCP trên WSL. Chạy python3 tests/test_poll.py."""

import json
import socket
import sqlite3
import struct
import subprocess
import tempfile
import time
from contextlib import closing
from pathlib import Path
from select import select


ROOT = Path(__file__).resolve().parents[1]


def ping(request_id):
    # Header 4 byte theo thứ tự mạng, sau đó là JSON UTF-8.
    request = {"type": "request", "id": request_id, "action": "ping", "data": {}}
    payload = json.dumps(request).encode("utf-8")
    return struct.pack("!I", len(payload)) + payload


def read_exact(client, size):
    data = bytearray()
    while len(data) < size:
        chunk = client.recv(size - len(data))
        if not chunk:
            raise ConnectionError("Server đóng kết nối khi chưa gửi đủ dữ liệu")
        data.extend(chunk)
    return data


def expect_pong(client, request_id, client_name):
    size = struct.unpack("!I", read_exact(client, 4))[0]
    if not 0 < size <= 65536:
        raise ValueError(f"Độ dài phản hồi sai: {size}")
    reply = json.loads(read_exact(client, size))
    print(f"  {client_name} nhận {size + 4} byte  {json.dumps(reply, ensure_ascii=False)}")
    if (reply["type"] != "response" or reply["id"] != request_id
            or reply["ok"] is not True or reply["data"]["pong"] is not True):
        raise AssertionError(f"Phản hồi sai: {reply}")
    return size + 4


def connect(port):
    return socket.create_connection(("127.0.0.1", port), timeout=3)


def wait_for_server(server, port):
    deadline = time.monotonic() + 3
    while server.poll() is None and time.monotonic() < deadline:
        try:
            return connect(port)
        except ConnectionRefusedError:
            time.sleep(0.02)
    raise RuntimeError("Server chưa sẵn sàng")


def test_read(server, port):
    with wait_for_server(server, port) as an, connect(port) as binh, connect(port) as chi:
        packet = ping(1)
        an.sendall(packet[:2])
        if select([an], [], [], 0.1)[0]:
            raise AssertionError("An nhận phản hồi khi gói tin chưa đủ")

        print("  A chưa nhận phản hồi sau khi gửi 2 byte.")
        for name, client, request_id in [("B", binh, 2), ("C", chi, 3)]:
            client.sendall(ping(request_id))
            expect_pong(client, request_id, name)

        print("  A gửi nốt gói tin.")
        an.sendall(packet[2:])
        expect_pong(an, 1, "A")


def test_write(server, port):
    with wait_for_server(server, port) as client:
        client.sendall(ping(1))
        return expect_pong(client, 1, "A")


def run_test(folder, short_send):
    binary = folder / "chat-server"
    database = folder / ("write.sqlite" if short_send else "read.sqlite")
    command = ["cc", "-std=c11", "-Icommon/include", "-Iserver/include",
               "common/src/frame.c", *sorted((ROOT / "server/src").glob("*.c"))]
    if short_send:
        command.extend(["tests/short_send.c", "-Wl,--wrap=send"])
    command.extend(["-lsqlite3", "-ljansson", "-lsodium", "-o", binary])
    subprocess.run(command, cwd=ROOT, check=True)

    with closing(sqlite3.connect(database)) as db:
        for schema in sorted((ROOT / "database").glob("0*.sql")):
            db.executescript(schema.read_text(encoding="utf-8"))
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        port = sock.getsockname()[1]

    server = subprocess.Popen([binary, str(port), database], cwd=ROOT,
                              stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
    try:
        if short_send:
            size = test_write(server, port)
        else:
            test_read(server, port)
    finally:
        server.terminate()
        _, log = server.communicate()
        if log:
            print("  Server", log.strip())

    if short_send:
        if f"partial: 7/{size}" not in log.splitlines():
            raise AssertionError("Chưa xác nhận được lần gửi thiếu")


def show_input(short_send):
    if short_send:
        print("\n[2/2] POLLOUT - Gửi phản hồi nhiều lần")
        print("Đầu vào")
        print("  A (An) gửi trọn gói ping id=1. B và C không tham gia.")
        print("  Giới hạn lần send() đầu tiên của server ở 7 byte.")
        print("Mong đợi")
        print("  A nhận đủ phản hồi pong id=1 sau khi server gửi tiếp phần còn lại.")
    else:
        print("\n[1/2] POLLIN - Nhận dữ liệu từ 3 client")
        print("Đầu vào")
        print("  A (An) gửi 2/4 byte đầu của header gói ping id=1 rồi tạm dừng.")
        print("  B (Bình) gửi trọn gói ping id=2, sau đó C (Chi) gửi trọn gói ping id=3.")
        print("  Khi B và C đã nhận phản hồi, A gửi 2 byte header còn lại và JSON.")
        print("Mong đợi")
        print("  B và C nhận pong đúng id khi A còn gửi dở. A nhận pong sau khi gửi đủ.")
    print("Kết quả thực tế", flush=True)


if __name__ == "__main__":
    passed = 0
    with tempfile.TemporaryDirectory() as temp:
        for short_send in (False, True):
            show_input(short_send)
            try:
                run_test(Path(temp), short_send)
            except (AssertionError, OSError, ValueError, KeyError, RuntimeError,
                    sqlite3.Error, subprocess.CalledProcessError) as error:
                print(f"  {error}")
                print("Đánh giá  FAIL")
            else:
                passed += 1
                print("Đánh giá  PASS")
    print(f"\nTổng kết  {passed}/2 bài đạt")
    raise SystemExit(0 if passed == 2 else 1)
