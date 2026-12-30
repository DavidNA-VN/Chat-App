/**
 * @file client.c
 * @brief Cầu nối giữa Electron và server TCP.
 *
 * Đọc JSON từng dòng từ stdin, đóng frame và gửi qua socket.
 * Nhận frame từ server, ghi JSON ra stdout. Thông báo lỗi đi qua stderr.
 */
#define _POSIX_C_SOURCE 200809L
#include "frame.h"
#include <errno.h>
#include <fcntl.h>
#include <jansson.h>
#include <netdb.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHUNK_SIZE 4096
#define DRAIN_TIMEOUT_MS 10000

struct client {
    struct frame_reader reader;
    char line[FRAME_MAX_PAYLOAD + 2]; /* Chừa chỗ cho CRLF. */
    size_t used;
    int eof;
    size_t pending;
    uint8_t *wire;
    size_t length;
    size_t sent;
};

/**
 * @brief Thử từng địa chỉ của máy chủ cho đến khi kết nối TCP thành công.
 * @param[in] host Tên máy hoặc địa chỉ IP của server.
 * @param[in] port Cổng TCP dạng chuỗi số.
 * @return Socket đã kết nối hoặc -1 nếu thất bại.
 * @note connect() chạy trước khi bật O_NONBLOCK. Bên gọi chịu trách nhiệm đóng socket.
 */
static int connect_server(const char *host, const char *port) {
    struct addrinfo hints = {.ai_socktype = SOCK_STREAM, .ai_flags = AI_NUMERICSERV};
    struct addrinfo *addresses;
    int error = getaddrinfo(host, port, &hints, &addresses);
    if (error) {
        fprintf(stderr, "getaddrinfo: %s\n", gai_strerror(error));
        return -1;
    }
    int fd = -1;
    for (struct addrinfo *a = addresses; a; a = a->ai_next) {
        fd = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (fd < 0)
            continue;
        if (connect(fd, a->ai_addr, a->ai_addrlen) == 0)
            break;
        close(fd);
        fd = -1;
    }
    freeaddrinfo(addresses);
    if (fd < 0) {
        perror("connect");
        return -1;
    }
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        perror("fcntl");
        close(fd);
        return -1;
    }
    return fd;
}

/**
 * @brief Tách một dòng JSON từ stdin và chuẩn bị tối đa một frame chờ gửi.
 * @param[in,out] client Bộ đệm stdin và frame chờ gửi của client.
 * @return 1 nếu đã xử lý một dòng, 0 nếu cần đọc thêm, -1 nếu quá dài hoặc đóng frame thất bại.
 * @note Dòng rỗng hoặc sai kiểu bị bỏ qua. Khi gặp EOF, xử lý cả dòng cuối chưa có newline.
 */
static int prepare_request(struct client *client) {
    char *end = memchr(client->line, '\n', client->used);
    if (!end && !client->eof && client->used < sizeof(client->line))
        return 0;
    size_t size = end ? (size_t)(end - client->line) : client->used;
    /* Tính số byte cần bỏ khỏi stdin trước khi loại CR khỏi payload. */
    size_t consumed = size + (end != NULL);
    if (size && client->line[size - 1] == '\r')
        size--;
    if (size > FRAME_MAX_PAYLOAD) {
        fprintf(stderr, "Request exceeds frame limit\n");
        return -1;
    }
    if (size) {
        json_t *request = json_loadb(client->line, size, JSON_REJECT_DUPLICATES, NULL);
        const char *type = json_string_value(json_object_get(request, "type"));
        int valid = type && strcmp(type, "request") == 0;
        json_decref(request);
        if (!valid) {
            fprintf(stderr, "Expected a JSON request on stdin\n");
        } else if (frame_encode(client->line, size, &client->wire, &client->length) < 0) {
            fprintf(stderr, "Cannot encode request\n");
            return -1;
        }
    }
    /* Giữ lại các dòng tiếp theo nếu read() lấy nhiều yêu cầu cùng lúc. */
    client->used -= consumed;
    memmove(client->line, client->line + consumed, client->used);
    return 1;
}

/**
 * @brief Gửi tiếp phần frame chưa ghi vào socket.
 * @param[in] fd Socket TCP đã kết nối tới server.
 * @param[in,out] client Trạng thái gửi nhận của kết nối.
 * @return 0 nếu có thể tiếp tục, -1 nếu lỗi kết nối.
 * @note Chỉ tăng pending khi toàn bộ frame đã được gửi. Nếu send() trả EAGAIN thì giữ nguyên offset.
 */
static int send_request(int fd, struct client *client) {
    ssize_t count = send(fd, client->wire + client->sent,
                         client->length - client->sent, 0);
    if (count < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
        return 0;
    if (count <= 0) {
        perror("send");
        return -1;
    }
    client->sent += (size_t)count;
    if (client->sent == client->length) {
        free(client->wire);
        client->wire = NULL;
        client->sent = 0;
        /* Chỉ đếm yêu cầu đã gửi hết frame, kể cả khi chưa có phản hồi. */
        client->pending++;
    }
    return 0;
}

/**
 * @brief Chuyển response hoặc event từ server thành một dòng JSON cho Electron.
 * @param[in,out] client Trạng thái client dùng để cập nhật số phản hồi đang chờ.
 * @param[in] payload Vùng dữ liệu của bản tin.
 * @param[in] size Số byte của payload.
 * @return 0 nếu ghi thành công, -1 nếu bản tin sai hoặc lỗi stdout.
 * @note Chỉ response làm giảm pending. Electron Main dùng id để ghép phản hồi với yêu cầu.
 */
static int publish(struct client *client, const uint8_t *payload, size_t size) {
    json_t *message = json_loadb((const char *)payload, size, JSON_REJECT_DUPLICATES, NULL);
    const char *type = json_string_value(json_object_get(message, "type"));
    if (!type || (strcmp(type, "response") && strcmp(type, "event"))) {
        fprintf(stderr, "Invalid server message\n");
        json_decref(message);
        return -1;
    }
    /* Event có thể đến giữa các phản hồi và không làm giảm pending. */
    if (strcmp(type, "response") == 0 && client->pending)
        client->pending--;
    int result = json_dumpf(message, stdout, JSON_COMPACT);
    json_decref(message);
    if (result < 0 || putchar('\n') == EOF || fflush(stdout) == EOF) {
        fprintf(stderr, "Cannot write to stdout\n");
        return -1;
    }
    return 0;
}

/**
 * @brief Đọc một đoạn TCP và chuyển các frame hoàn chỉnh sang stdout.
 * @param[in] fd Socket TCP đã kết nối tới server.
 * @param[in,out] client Trạng thái gửi nhận của kết nối.
 * @return 0 nếu có thể tiếp tục, -1 nếu mất kết nối, frame sai hoặc ghi stdout lỗi.
 * @note Mỗi lần recv() lấy tối đa CHUNK_SIZE byte. Reader giữ phần dở cho lần đọc sau.
 */
static int receive_messages(int fd, struct client *client) {
    uint8_t buffer[CHUNK_SIZE];
    ssize_t count = recv(fd, buffer, sizeof(buffer), 0);
    if (count < 0) {
        if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
            return 0;
        perror("recv");
        return -1;
    }
    if (count == 0) {
        fprintf(stderr, "Server disconnected\n");
        return -1;
    }
    const uint8_t *input = buffer;
    size_t remaining = (size_t)count;
    while (remaining) {
        uint8_t *payload;
        size_t size;
        enum frame_result result = frame_read(&client->reader, &input, &remaining,
                                               &payload, &size);
        if (result == FRAME_PENDING)
            break;
        if (result == FRAME_ERROR) {
            fprintf(stderr, "Invalid TCP frame\n");
            return -1;
        }
        int status = publish(client, payload, size);
        free(payload);
        if (status < 0)
            return -1;
    }
    return 0;
}

/**
 * @brief Theo dõi stdin và socket TCP bằng một vòng lặp poll().
 * @param[in] fd Socket TCP đã kết nối tới server.
 * @param[in,out] client Trạng thái gửi nhận của kết nối.
 * @return 0 khi hết đầu vào và đã nhận đủ phản hồi, -1 khi lỗi hoặc hết thời gian chờ.
 * @note Tạm ngừng đọc stdin khi còn frame chờ gửi. Socket vẫn được theo dõi để nhận sự kiện từ server.
 */
static int run_client(int fd, struct client *client) {
    for (;;) {
        while (!client->wire && client->used) {
            int result = prepare_request(client);
            if (result < 0)
                return -1;
            if (result == 0)
                break;
        }
        /* Khi stdin đóng, chờ nốt các response đã gửi trước khi thoát. */
        int draining = client->eof && !client->wire;
        if (draining && !client->pending)
            return 0;
        /* fd âm khiến poll() bỏ qua stdin trong lúc còn frame chờ gửi. */
        struct pollfd fds[] = {
            {.fd = client->wire || client->eof ? -1 : STDIN_FILENO, .events = POLLIN},
            {.fd = fd, .events = POLLIN | (client->wire ? POLLOUT : 0)}
        };
        /* Timeout áp dụng cho từng lần chờ khi đang nhận nốt phản hồi. */
        int ready = poll(fds, 2, draining ? DRAIN_TIMEOUT_MS : -1);
        if (ready < 0) {
            if (errno == EINTR)
                continue;
            perror("poll");
            return -1;
        }
        if (!ready) {
            fprintf(stderr, "Timed out waiting for server response\n");
            return -1;
        }
        /* Đọc cả khi có POLLHUP vì socket có thể còn byte trước EOF. */
        if ((fds[1].revents & (POLLIN | POLLHUP | POLLERR)) &&
            receive_messages(fd, client) < 0)
            return -1;
        if ((fds[1].revents & POLLOUT) && send_request(fd, client) < 0)
            return -1;
        if (fds[0].revents & (POLLERR | POLLNVAL))
            return -1;
        if (fds[0].revents & (POLLIN | POLLHUP)) {
            ssize_t count = read(STDIN_FILENO, client->line + client->used,
                                 sizeof(client->line) - client->used);
            if (count < 0) {
                if (errno == EINTR || errno == EAGAIN)
                    continue;
                perror("stdin");
                return -1;
            }
            client->eof = count == 0;
            client->used += (size_t)count;
        }
    }
}

/**
 * @brief Khởi động client C cho một kết nối TCP và dọn tài nguyên khi kết thúc.
 * @param[in] argc Số đối số dòng lệnh, gồm tên chương trình.
 * @param[in] argv Tên chương trình, địa chỉ server và cổng TCP.
 * @return 0 khi kết thúc bình thường, 1 khi tham số sai hoặc xảy ra lỗi.
 * @note Nhận HOST PORT từ dòng lệnh. stdout dành cho JSON, stderr dành cho thông báo chẩn đoán.
 */
int main(int argc, char **argv) {
    char *end;
    long port = argc == 3 ? strtol(argv[2], &end, 10) : 0;
    if (argc != 3 || *end || port < 1 || port > 65535) {
        fprintf(stderr, "Usage: %s HOST PORT\n", argv[0]);
        return 1;
    }
    signal(SIGPIPE, SIG_IGN);
    int fd = connect_server(argv[1], argv[2]);
    if (fd < 0)
        return 1;
    struct client client = {0};
    int status = run_client(fd, &client);
    frame_reader_clear(&client.reader);
    free(client.wire);
    close(fd);
    return status == 0 ? 0 : 1;
}
