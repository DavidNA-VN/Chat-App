# SQLite cho Chat-App desktop

Server C quản lý SQLite. Client Electron trao đổi với server qua TCP.

## Khởi tạo

Chạy từ thư mục gốc dự án, dùng SQLite 3.38 trở lên. Với database mới, chạy hai migration theo thứ tự. Với database đã ở phiên bản 1, chạy riêng migration 002.

```sh
sqlite3 -bail database/chat.sqlite ".read database/001_create_messages.sql"
sqlite3 -bail database/chat.sqlite ".read database/002_add_friends_and_activity.sql"
sqlite3 database/chat.sqlite "PRAGMA user_version;"
```

Lệnh kiểm tra phiên bản trả về `2`. File database được Git bỏ qua.

## Dữ liệu lưu trữ

![Sơ đồ chín bảng SQLite và quan hệ khóa ngoại](schema-erd.png)

| Bảng | Nội dung |
| --- | --- |
| `users` | Tài khoản, username duy nhất có phân biệt hoa thường, mật khẩu đã băm |
| `chat_groups` | Nhóm do người dùng tạo, mỗi nhóm có một chủ nhóm |
| `group_members` | Thành viên hiện tại và mốc bắt đầu xem lịch sử |
| `group_invites` | Lời mời đang chờ, mỗi người có tối đa một lời mời trong một nhóm |
| `messages` | Tin phòng chung, tin riêng và tin nhóm |
| `pending_message_deliveries` | Tin riêng hoặc tin nhóm đang chờ từng người nhận xác nhận |
| `friend_requests` | Lời mời kết bạn đang chờ, mỗi cặp người dùng có tối đa một lời mời ở cả hai chiều |
| `friendships` | Quan hệ bạn bè, lưu một dòng cho mỗi cặp với ID nhỏ đặt trước |
| `activity_logs` | Thời điểm, tác nhân, hành động và kết quả |

Tin phòng chung có cả `recipient_id` và `group_id` là `NULL`. Tin riêng điền `recipient_id`. Tin nhóm điền `group_id`. Nội dung giới hạn 4096 byte. Timestamp dùng Unix time theo giây UTC. Server quản lý danh sách online, cuộc chat đang mở và thông báo ngắt kết nối theo phiên TCP.

## Quy tắc khi tích hợp server C

Bật `PRAGMA foreign_keys = ON` trên mỗi kết nối SQLite. Dùng prepared statement và bind tham số. Lấy ID người gửi hoặc người thao tác từ phiên đã xác thực. Server băm mật khẩu bằng thư viện xác thực trước khi ghi `password_hash`.

- **Tạo nhóm:** thêm nhóm và dòng thành viên của chủ nhóm trong cùng transaction. Khóa ngoại trì hoãn kiểm tra tư cách thành viên của chủ nhóm khi commit. Khi chủ nhóm rời, chuyển quyền cho thành viên khác trước trong cùng transaction.
- **Mời và tham gia:** kiểm tra người mời là thành viên và người được mời chưa tham gia. Khi chấp nhận, kiểm tra lời mời, thêm thành viên và xóa lời mời trong cùng transaction. Đặt `history_after_id` bằng `COALESCE(MAX(id), 0)` của tin nhắn trong nhóm tại thời điểm tham gia. Khi rời nhóm, xóa tư cách thành viên và các mục chờ giao tin của nhóm cho người đó trong cùng transaction.
- **Xóa thành viên:** lấy quyền chủ nhóm từ database. Trong cùng transaction, xóa tư cách thành viên và các mục chờ giao tin của nhóm cho người bị xóa. Việc chủ nhóm rời nhóm dùng luồng chuyển quyền.
- **Kết bạn:** trước khi gửi lời mời, kiểm tra cặp người dùng chưa là bạn. Chỉ người nhận được chấp nhận hoặc từ chối. Khi chấp nhận, trong cùng transaction xóa đúng lời mời đang chờ và tạo quan hệ theo cặp ID đã sắp xếp. Từ chối xóa lời mời. Hủy kết bạn xóa quan hệ của cặp đó. Khi lấy danh sách bạn bè, tìm ID người dùng ở cả hai cột và ghép với trạng thái từ các phiên TCP.
- **Ghi log:** dùng mã hành động ổn định như `login`, `friend_accept` hoặc `group_remove_member`. Đặt `actor_id` là `NULL` nếu chưa xác định tài khoản. Ghi các thao tác thành công cùng transaction với thay đổi dữ liệu khi phù hợp. Ghi thất bại sau khi rollback. Chỉ lưu mã hành động và kết quả, giữ mật khẩu, thông tin phiên và nội dung tin nhắn ngoài log.
- **Gửi tin:** kiểm tra tư cách thành viên trước khi ghi tin nhóm. Lưu tin và các mục chờ giao trong cùng transaction. Tin riêng có một người nhận. Tin nhóm tạo mục chờ cho từng thành viên hiện tại trừ người gửi. Commit thành công rồi mới xác nhận cho người gửi và phát sự kiện.
- **Nhận lại tin offline:** tra hàng chờ bằng ID người dùng từ phiên đăng nhập. Xóa mục theo cặp `(user_id, message_id)` sau khi đúng người dùng xác nhận. Client dùng ID tin nhắn để bỏ trùng khi server phát lại sau mất kết nối.

Dùng transaction ghi cho các luồng đọc rồi ghi ở trên để các bước kiểm tra và cập nhật cùng có hiệu lực. Khi lấy lịch sử, phân trang theo `id` giảm dần với điều kiện `id < cursor` từ trang thứ hai. Với phòng chung, lọc cả hai trường đích là `NULL`. Với chat riêng, lọc theo cặp người dùng ở hai chiều, trong đó một ID đến từ phiên đăng nhập. Với chat nhóm, kiểm tra tư cách thành viên hiện tại và lọc `messages.id > group_members.history_after_id`.
