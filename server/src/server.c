/**
 * @file server.c
 * @brief Server TCP dùng poll() và socket non-blocking.
 *
 * Nhận kết nối, tách frame, xử lý JSON và xếp phản hồi vào bộ đệm gửi.
 * Mỗi slot giữ riêng socket, phiên và trạng thái gửi nhận.
 */
#include "database.h"
#include "logger.h"
#include <netinet/tcp.h>
#include "protocol.h"
#include "frame.h"
#include <jansson.h>
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <locale.h>
#include <signal.h>
#include <sodium.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define DELIVERY_BATCH 8 /* Giới hạn số tin đọc từ SQLite trong một lượt poll. */
#define OUTPUT_LIMIT (1024 * 1024) /* Giới hạn 1 MiB chờ gửi cho mỗi client. */

struct client {
    struct frame_reader reader;
    int has_pending; /* Còn tin cần lấy từ SQLite cho phiên này. */
    uint8_t *output;
    size_t length;
    size_t sent; /* Dữ liệu chờ gửi nằm trong output[sent..length). */
};

/** Slot 0 dành cho listener. Các slot còn lại gắn một socket với một phiên. */
struct server {
    sqlite3 *db;
    struct sessions sessions;
    struct client clients[MAX_CLIENTS + 1];
    struct pollfd sockets[MAX_CLIENTS + 1];
};

/**
 * @brief Bật O_NONBLOCK trên socket và giữ các cờ trạng thái hiện có.
 * @param[in] fd File descriptor của socket.
 * @return 0 khi thành công, -1 khi fcntl() thất bại.
 */
static int nonblocking(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0)
        return -1;
    return fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

/**
 * @brief Bật chế độ không chặn và TCP keepalive cho socket mới nhận.
 * @param[in] fd File descriptor của socket.
 * @return 0 khi cấu hình thành công, -1 khi một tùy chọn thất bại.
 * @note Sau 60 giây rảnh, TCP thăm dò tối đa 3 lần cách nhau 10 giây. Bên gọi đóng socket nếu cấu hình lỗi.
 */
static int configure_client(int fd) {
    int enabled = 1, idle = 60, interval = 10, probes = 3;
    if (nonblocking(fd) < 0 ||
        setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &enabled, sizeof(enabled)) < 0 ||
        setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof(idle)) < 0 ||
        setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &interval, sizeof(interval)) < 0 ||
        setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &probes, sizeof(probes)) < 0)
        return -1;
    return 0;
}

/**
 * @brief Đóng frame và nối phản hồi hoặc sự kiện vào hàng gửi của client.
 * @param[in,out] client Trạng thái gửi nhận của kết nối.
 * @param[in] message Chuỗi JSON kết thúc bằng NUL, được sao chép vào frame.
 * @return 0 khi xếp thành công, -1 nếu đóng frame, cấp phát hoặc giới hạn hàng gửi thất bại.
 * @note Dồn byte chưa gửi về đầu rồi đặt sent về 0. Bên gọi xử lý đóng kết nối khi hàm báo lỗi.
 */
static int queue_message(struct client *client, const char *message) {
    uint8_t *wire;
    size_t wire_size;
    if (frame_encode(message, strlen(message), &wire, &wire_size) < 0)
        return -1;
    /* Chỉ tính phần chưa gửi vào giới hạn 1 MiB của mỗi client. */
    size_t pending = client->length - client->sent;
    if (pending + wire_size > OUTPUT_LIMIT) {
        free(wire);
        return -1;
    }
    /* Dồn phần chưa gửi về đầu bộ đệm trước khi nối thêm frame mới. */
    if (pending)
        memmove(client->output, client->output + client->sent, pending);
    uint8_t *output = realloc(client->output, pending + wire_size);
    if (!output) {
        free(wire);
        return -1;
    }
    memcpy(output + pending, wire, wire_size);
    free(wire);
    client->output = output;
    client->length = pending + wire_size;
    client->sent = 0;
    return 0;
}

/**
 * @brief Báo thay đổi quan hệ bạn bè cho tài khoản liên quan đang online.
 * @param[in,out] server Trạng thái chung của server và các slot client.
 * @param[in] actor ID tài khoản thực hiện yêu cầu.
 * @param[in] event Thông tin sự kiện chuyển cho vòng lặp socket.
 * @note Sự kiện chứa ID người thao tác để phía nhận cập nhật danh sách.
 */
static void notify_friend(struct server *server, sqlite3_int64 actor,
                          const struct protocol_event *event) {
    int slot = session_find(&server->sessions, event->recipient_id);
    if (!slot)
        return;

    char message[160];
    snprintf(message, sizeof(message),
             "{\"type\":\"event\",\"action\":\"%s\",\"data\":{\"user_id\":%lld}}",
             event->friend_action, (long long)actor);
    if (queue_message(&server->clients[slot], message) < 0)
        shutdown(server->sockets[slot].fd, SHUT_RDWR);
}

/**
 * @brief Báo trạng thái trực tuyến cho bạn bè đang có phiên đăng nhập.
 * @param[in,out] server Trạng thái chung của server và các slot client.
 * @param[in] user_id ID tài khoản cần tra trạng thái.
 * @param[in] online Khác 0 khi đăng nhập, bằng 0 khi offline.
 * @note Tìm bạn bè ở cả hai cột ID của friendships rồi tra slot bằng session_find().
 */
static void notify_presence(struct server *server, sqlite3_int64 user_id, int online) {
    const char *sql = "SELECT user_high_id FROM friendships WHERE user_low_id = ?1 "
                      "UNION ALL SELECT user_low_id FROM friendships WHERE user_high_id = ?1";
    char event[160];
    snprintf(event, sizeof(event),
             "{\"type\":\"event\",\"action\":\"presence\",\"data\":{\"user_id\":%lld,\"online\":%s}}",
             (long long)user_id, online ? "true" : "false");

    sqlite3_stmt *stmt = NULL;
    int status = sqlite3_prepare_v2(server->db, sql, -1, &stmt, NULL);
    if (status == SQLITE_OK)
        status = sqlite3_bind_int64(stmt, 1, user_id);
    if (status == SQLITE_OK) {
        while ((status = sqlite3_step(stmt)) == SQLITE_ROW) {
            int slot = session_find(&server->sessions, sqlite3_column_int64(stmt, 0));
            if (slot && queue_message(&server->clients[slot], event) < 0)
                shutdown(server->sockets[slot].fd, SHUT_RDWR);
        }
    }
    if (status != SQLITE_DONE)
        fprintf(stderr, "Cannot notify friends: %s\n", sqlite3_errmsg(server->db));
    sqlite3_finalize(stmt);
}

/**
 * @brief Đánh dấu phiên online có tin mới cần lấy từ hàng chờ SQLite.
 * @param[in,out] server Trạng thái chung của server và các slot client.
 * @param[in] message_id ID tin nhắn.
 * @note Người offline giữ lượt giao trong database để nhận sau khi đăng nhập.
 */
static void schedule_message(struct server *server, sqlite3_int64 message_id) {
    const char *sql = "SELECT user_id FROM pending_message_deliveries WHERE message_id=?";
    sqlite3_stmt *stmt = NULL;
    int status = sqlite3_prepare_v2(server->db, sql, -1, &stmt, NULL);
    if (status == SQLITE_OK)
        status = sqlite3_bind_int64(stmt, 1, message_id);
    if (status == SQLITE_OK) {
        while ((status = sqlite3_step(stmt)) == SQLITE_ROW) {
            int slot = session_find(&server->sessions, sqlite3_column_int64(stmt, 0));
            if (slot)
                server->clients[slot].has_pending = 1;
        }
    }
    if (status != SQLITE_DONE)
        fprintf(stderr, "Cannot schedule message: %s\n", sqlite3_errmsg(server->db));
    sqlite3_finalize(stmt);
}

/**
 * @brief Tạo sự kiện tin riêng hoặc tin nhóm từ hàng kết quả của deliver_pending().
 * @param[in,out] client Trạng thái gửi nhận của kết nối.
 * @param[in] row Statement đang trỏ đến một hàng tin chờ giao.
 * @return 0 khi xếp frame thành công, -1 nếu tạo JSON hoặc xếp gửi thất bại.
 * @note Cột group_id có giá trị thì phát group_message. Tin giao lại giữ nguyên message_id.
 */
static int queue_delivery(struct client *client, sqlite3_stmt *row) {
    int group = sqlite3_column_type(row, 1) != SQLITE_NULL;
    json_t *message = json_pack("{s:s,s:s,s:{s:I,s:I,s:I,s:s,s:I}}",
        "type", "event", "action", group ? "group_message" : "private_message", "data",
        "message_id", (json_int_t)sqlite3_column_int64(row, 0),
        group ? "group_id" : "recipient_id", (json_int_t)sqlite3_column_int64(row, group ? 1 : 5),
        "sender_id", (json_int_t)sqlite3_column_int64(row, 2),
        "body", (const char *)sqlite3_column_text(row, 3),
        "created_at", (json_int_t)sqlite3_column_int64(row, 4));
    char *text = message ? json_dumps(message, JSON_COMPACT) : NULL;
    json_decref(message);
    int result = text ? queue_message(client, text) : -1;
    free(text);
    return result;
}

/**
 * @brief Đọc một lô tin chờ theo thứ tự ID và xếp vào bộ đệm gửi.
 * @param[in,out] server Trạng thái chung của server và các slot client.
 * @param[in] slot Chỉ số kết nối trong bảng phiên, từ 1 đến MAX_CLIENTS.
 * @return 0 nếu hoàn tất hoặc tạm hoãn, -1 nếu truy vấn hay xếp gửi lỗi.
 * @note Mỗi lượt lấy tối đa 8 tin. last_queued chỉ đánh dấu đã xếp gửi trong phiên, còn ACK mới xóa lượt chờ.
 */
static int deliver_pending(struct server *server, int slot) {
    struct client *client = &server->clients[slot];
    if (!client->has_pending || client->length - client->sent >= OUTPUT_LIMIT / 2)
        return 0;

    const char *sql =
        "SELECT m.id,m.group_id,m.sender_id,m.body,m.created_at,m.recipient_id "
        "FROM pending_message_deliveries p JOIN messages m ON m.id=p.message_id "
        "WHERE p.user_id=?1 AND p.message_id>?2 AND (m.recipient_id=?1 OR EXISTS ("
        "SELECT 1 FROM group_members g WHERE g.group_id=m.group_id AND g.user_id=?1 "
        "AND m.id>g.history_after_id)) ORDER BY p.message_id LIMIT ?3";
    /* Con trỏ này thuộc phiên hiện tại. Lần đăng nhập sau bắt đầu lại từ 0. */
    sqlite3_int64 *cursor = &server->sessions.last_queued[slot];
    sqlite3_stmt *stmt = NULL;
    int status = sqlite3_prepare_v2(server->db, sql, -1, &stmt, NULL);
    if (status == SQLITE_OK)
        status = sqlite3_bind_int64(stmt, 1, server->sessions.user_id[slot]);
    if (status == SQLITE_OK)
        status = sqlite3_bind_int64(stmt, 2, *cursor);
    if (status == SQLITE_OK)
        status = sqlite3_bind_int(stmt, 3, DELIVERY_BATCH);
    int count = 0;
    if (status == SQLITE_OK) {
        while ((status = sqlite3_step(stmt)) == SQLITE_ROW) {
            if (queue_delivery(client, stmt) < 0)
                break;
            *cursor = sqlite3_column_int64(stmt, 0);
            count++;
        }
    }
    sqlite3_finalize(stmt);
    client->has_pending = count == DELIVERY_BATCH;
    return status == SQLITE_DONE ? 0 : -1;
}

/**
 * @brief Báo người gửi đang online khi một người nhận xác nhận tin.
 * @param[in,out] server Trạng thái chung của server và các slot client.
 * @param[in] recipient ID người vừa gửi ACK.
 * @param[in] event Thông tin sự kiện chuyển cho vòng lặp socket.
 * @note Mỗi sự kiện message_delivered ứng với một cặp message_id và recipient_id.
 */
static void notify_delivered(struct server *server, sqlite3_int64 recipient,
                             const struct protocol_event *event) {
    int slot = session_find(&server->sessions, event->ack_sender_id);
    if (!slot)
        return;
    char text[192];
    snprintf(text, sizeof(text),
        "{\"type\":\"event\",\"action\":\"message_delivered\",\"data\":{"
        "\"message_id\":%lld,\"recipient_id\":%lld,\"status\":\"delivered\"}}",
        (long long)event->ack_message_id, (long long)recipient);
    if (queue_message(&server->clients[slot], text) < 0)
        shutdown(server->sockets[slot].fd, SHUT_RDWR);
}

/**
 * @brief Báo cho đối phương khi phiên chat riêng bắt đầu hoặc kết thúc.
 * @param[in,out] server Trạng thái chung của server và các slot client.
 * @param[in] peer Slot đối phương, bằng 0 nếu không có phiên.
 * @param[in] user_id ID tài khoản có trạng thái chat thay đổi.
 * @param[in] action Sự kiện chat_started hoặc chat_ended.
 * @param[in] reason Lý do thay đổi phiên do server quy định.
 * @note peer là chỉ số slot. Trường peer_id trong JSON là ID tài khoản phía bên kia.
 */
static void notify_chat(struct server *server, int peer, sqlite3_int64 user_id,
                        const char *action, const char *reason) {
    if (!peer)
        return;
    char event[192];
    snprintf(event, sizeof(event),
        "{\"type\":\"event\",\"action\":\"%s\",\"data\":{\"peer_id\":%lld,\"reason\":\"%s\"}}",
        action, (long long)user_id, reason);
    if (queue_message(&server->clients[peer], event) < 0)
        shutdown(server->sockets[peer].fd, SHUT_RDWR);
}

/**
 * @brief Thu hồi phiên, đóng socket và giải phóng tài nguyên của một kết nối.
 * @param[in,out] server Trạng thái chung của server và các slot client.
 * @param[in] slot Chỉ số kết nối trong bảng phiên, từ 1 đến MAX_CLIENTS.
 * @note Lấy ID và slot đối phương trước khi xóa phiên. Đặt fd về -1 để poll() bỏ qua slot đã giải phóng.
 */
static void disconnect(struct server *server, int slot) {
    struct pollfd *socket = &server->sockets[slot];
    struct client *client = &server->clients[slot];
    sqlite3_int64 user_id = server->sessions.user_id[slot];
    int peer = session_end_chat(&server->sessions, slot);
    notify_chat(server, peer, user_id, "chat_ended", "disconnect");
    if (log_activity(server->db, user_id, "disconnect", 1) < 0)
        fprintf(stderr, "Cannot log disconnect: %s\n", sqlite3_errmsg(server->db));
    server->sessions.user_id[slot] = 0;
    if (user_id)
        notify_presence(server, user_id, 0);
    close(socket->fd);
    socket->fd = -1;
    frame_reader_clear(&client->reader);
    free(client->output);
    *client = (struct client){0};
}

/**
 * @brief Phát thay đổi thành viên sau khi giao dịch nhóm đã commit.
 * @param[in,out] server Trạng thái chung của server và các slot client.
 * @param[in] actor_slot Slot của người vừa thực hiện thao tác nhóm.
 * @param[in] event Thông tin sự kiện chuyển cho vòng lặp socket.
 * @note Hợp thêm ID người vừa bị xóa vào danh sách người nhận. Khi nhóm đóng, gửi tín hiệu tải lại hộp lời mời cho các phiên còn online.
 */
static void notify_group_change(struct server *server, int actor_slot,
                                const struct protocol_event *event) {
    if (strcmp(event->group_change, "closed") == 0) {
        /* Lời mời đã bị dọn cùng khi đóng nhóm. Chỉ yêu cầu tải lại hộp lời mời. */
        for (int i = 1; i <= MAX_CLIENTS; i++) {
            if (i != actor_slot && server->sessions.user_id[i] &&
                queue_message(&server->clients[i],
                    "{\"type\":\"event\",\"action\":\"group_invite\",\"data\":{}}") < 0)
                shutdown(server->sockets[i].fd, SHUT_RDWR);
        }
        return;
    }

    char message[192];
    snprintf(message, sizeof(message),
        "{\"type\":\"event\",\"action\":\"group_changed\",\"data\":{"
        "\"group_id\":%lld,\"change\":\"%s\",\"user_id\":%lld}}",
        (long long)event->changed_group_id, event->group_change, (long long)event->changed_member_id);
    /* Sau khi xóa, người bị xóa đã vắng trong group_members nên cần UNION thêm ID đó. */
    const char *sql = "SELECT user_id FROM group_members WHERE group_id=?1 UNION SELECT ?2";
    sqlite3_stmt *stmt = NULL;
    int status = sqlite3_prepare_v2(server->db, sql, -1, &stmt, NULL);
    if (status == SQLITE_OK) status = sqlite3_bind_int64(stmt, 1, event->changed_group_id);
    if (status == SQLITE_OK) status = sqlite3_bind_int64(stmt, 2, event->changed_member_id);
    if (status == SQLITE_OK) {
        while ((status = sqlite3_step(stmt)) == SQLITE_ROW) {
            int slot = session_find(&server->sessions, sqlite3_column_int64(stmt, 0));
            if (slot && slot != actor_slot && queue_message(&server->clients[slot], message) < 0)
                shutdown(server->sockets[slot].fd, SHUT_RDWR);
        }
    }
    if (status != SQLITE_DONE)
        log_server_event(server->db, 0, "group_notification_error", 0);
    sqlite3_finalize(stmt);
}

/**
 * @brief Đọc byte từ socket, tách từng frame và xếp phản hồi vào hàng gửi.
 * @param[in,out] server Trạng thái chung của server và các slot client.
 * @param[in] slot Chỉ số kết nối trong bảng phiên, từ 1 đến MAX_CLIENTS.
 * @return 0 khi có thể tiếp tục, -1 khi cần đóng kết nối.
 * @note Một lần recv() có thể chứa nhiều frame. Reader giữ phần dở giữa các lượt poll(), còn payload hoàn chỉnh được giải phóng sau khi xử lý.
 */
static int receive_frames(struct server *server, int slot) {
    struct client *client = &server->clients[slot];
    int fd = server->sockets[slot].fd;
    uint8_t buffer[4096];
    ssize_t count = recv(fd, buffer, sizeof(buffer), 0);
    if (count == 0)
        return -1;
    if (count < 0) {
        if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
            return 0;
        return -1;
    }
    const uint8_t *input = buffer;
    size_t remaining = (size_t)count;
    while (remaining) {
        uint8_t *payload;
        size_t size;
        enum frame_result result = frame_read(&client->reader, &input,
                                               &remaining, &payload, &size);
        if (result == FRAME_ERROR) {
            log_server_event(server->db, server->sessions.user_id[slot], "frame_error", 0);
            return -1;
        }
        if (result == FRAME_PENDING)
            break;
        /* Giữ trạng thái cũ để nhận ra thay đổi do yêu cầu vừa xử lý. */
        sqlite3_int64 before = server->sessions.user_id[slot];
        int chat_before = server->sessions.chat_peer[slot];
        struct protocol_event event;
        char *response = protocol_handle(server->db, &server->sessions, slot,
                                         payload, size, &event);
        sodium_memzero(payload, size);
        free(payload);
        if (event.message_id)
            schedule_message(server, event.message_id);
        if (event.ack_message_id)
            notify_delivered(server, before, &event);
        if (event.friend_action)
            notify_friend(server, before, &event);
        if (event.group_change)
            notify_group_change(server, slot, &event);
        /* Báo riêng cho người nhận để tải lại danh sách lời mời. */
        int invite_slot = session_find(&server->sessions, event.group_invitee_id);
        if (invite_slot && queue_message(&server->clients[invite_slot],
            "{\"type\":\"event\",\"action\":\"group_invite\",\"data\":{}}") < 0)
            shutdown(server->sockets[invite_slot].fd, SHUT_RDWR);
        sqlite3_int64 after = server->sessions.user_id[slot];
        int chat_after = server->sessions.chat_peer[slot];
        /* Đăng xuất thu hồi tài khoản. Dừng chat chỉ thay đổi liên kết giữa hai slot. */
        if (before && !after) {
            int peer = session_end_chat(&server->sessions, slot);
            notify_chat(server, peer, before, "chat_ended", "logout");
        } else if (chat_before && !chat_after) {
            notify_chat(server, chat_before, before, "chat_ended", "stopped");
        } else if (!chat_before && chat_after) {
            notify_chat(server, chat_after, after, "chat_started", "started");
        }
        /* Khi đăng nhập, bật giao lại tin. Khi đăng xuất, ngừng lấy tin của phiên cũ. */
        if (before != after) {
            client->has_pending = after != 0;
            notify_presence(server, before ? before : after, after != 0);
        }
        if (!response)
            return -1;
        int queued = queue_message(client, response);
        free(response);
        if (queued < 0)
            return -1;
    }
    return 0;
}

/**
 * @brief Khởi động server TCP và xử lý các kết nối trong một vòng lặp poll().
 * @param[in] argc Số đối số dòng lệnh, gồm tên chương trình.
 * @param[in] argv Tên chương trình, cổng TCP và đường dẫn database tùy chọn.
 * @return 0 khi kết thúc bình thường, 1 khi khởi tạo hoặc poll() thất bại.
 * @note Slot 0 dành cho socket lắng nghe. Các slot còn lại quản lý độc lập phiên, dữ liệu nhận dở và hàng gửi.
 */
int main(int argc, char **argv) {
    char *end = NULL;
    long port = argc >= 2 ? strtol(argv[1], &end, 10) : 0;
    if (argc < 2 || argc > 3 || *end || port < 1 || port > 65535) {
        fprintf(stderr, "Usage: %s PORT [DATABASE]\n", argv[0]);
        return 1;
    }
    /* Chỉ đặt bảng ký tự cho việc chuyển chữ hoa/thường, giữ nguyên định dạng số. */
    if (!setlocale(LC_CTYPE, "C.UTF-8"))
        setlocale(LC_CTYPE, "");
    if (sodium_init() < 0) {
        fprintf(stderr, "Cannot initialize libsodium\n");
        return 1;
    }
    /* Để send() báo lỗi khi peer đã đóng thay vì kết thúc tiến trình. */
    signal(SIGPIPE, SIG_IGN);
    struct server server = {0};
    struct pollfd *sockets = server.sockets;
    struct client *clients = server.clients;
    for (int i = 0; i <= MAX_CLIENTS; i++)
        sockets[i] = (struct pollfd){.fd = -1};
    /* Cho phép dùng lại địa chỉ khi khởi động lại server trên cùng cổng. */
    int listener = socket(AF_INET, SOCK_STREAM, 0);
    int reuse = 1;
    struct sockaddr_in address = {
        .sin_family = AF_INET, .sin_port = htons((uint16_t)port),
        .sin_addr.s_addr = htonl(INADDR_ANY)
    };
    if (listener < 0 || setsockopt(listener, SOL_SOCKET, SO_REUSEADDR,
        &reuse, sizeof(reuse)) < 0 || nonblocking(listener) < 0 ||
        bind(listener, (struct sockaddr *)&address, sizeof(address)) < 0 ||
        listen(listener, MAX_CLIENTS) < 0) {
        perror("listen");
        if (listener >= 0)
            close(listener);
        return 1;
    }
    server.db = database_open(argc == 3 ? argv[2] : "database/chat.sqlite");
    if (!server.db) {
        close(listener);
        return 1;
    }
    sockets[0] = (struct pollfd){.fd = listener, .events = POLLIN};
    int status = 0;
    for (;;) {
        /* Chỉ chờ POLLOUT khi hàng đợi còn dữ liệu để tránh lặp bận. */
        for (int i = 1; i <= MAX_CLIENTS; i++) {
            /* Phản hồi login đã vào bộ đệm trước mọi tin giao lại. */
            if (deliver_pending(&server, i) < 0) {
                disconnect(&server, i);
                continue;
            }
            sockets[i].events = POLLIN |
                (clients[i].length > clients[i].sent ? POLLOUT : 0);
        }
        if (poll(sockets, MAX_CLIENTS + 1, -1) < 0) {
            if (errno == EINTR)
                continue;
            perror("poll");
            status = 1;
            break;
        }
        /* Mỗi lượt nhận một kết nối để các client đang hoạt động cũng được phục vụ. */
        if (sockets[0].revents & POLLIN) {
            int fd = accept(listener, NULL, NULL);
            if (fd >= 0) {
                int slot;
                for (slot = 1; slot <= MAX_CLIENTS; slot++)
                    if (sockets[slot].fd < 0)
                        break;
                if (slot > MAX_CLIENTS || configure_client(fd) < 0)
                    close(fd);
                else {
                    sockets[slot] = (struct pollfd){.fd = fd};
                    log_server_event(server.db, 0, "connect", 1);
                }
            }
        }
        for (int i = 1; i <= MAX_CLIENTS; i++) {
            short events = sockets[i].revents;
            if (sockets[i].fd < 0)
                continue;
            if (events & (POLLERR | POLLNVAL)) {
                disconnect(&server, i);
                continue;
            }
            /* Khi có POLLHUP, bộ đệm nhận vẫn có thể còn dữ liệu trước EOF. */
            if ((events & (POLLIN | POLLHUP)) &&
                receive_frames(&server, i) < 0) {
                disconnect(&server, i);
                continue;
            }
            /* Nếu send() ghi thiếu, lượt sau tiếp tục từ vị trí sent. */
            if (events & POLLOUT) {
                struct client *client = &clients[i];
                ssize_t count = send(sockets[i].fd,
                    client->output + client->sent,
                    client->length - client->sent, 0);
                if (count > 0)
                    client->sent += (size_t)count;
                else if (count == 0 || (errno != EINTR &&
                         errno != EAGAIN && errno != EWOULDBLOCK))
                    disconnect(&server, i);
            }
        }
    }
    for (int i = 1; i <= MAX_CLIENTS; i++)
        if (sockets[i].fd >= 0) disconnect(&server, i);
    close(listener);
    sqlite3_close(server.db);
    return status;
}
