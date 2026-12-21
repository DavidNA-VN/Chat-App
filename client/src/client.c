/** @file client.c
 * Cầu nối giữa JSON từng dòng trên stdin/stdout và các frame trên TCP.
 * Mọi thông báo chẩn đoán đi qua stderr để Electron đọc stdout theo dòng.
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

/** Thử lần lượt các địa chỉ của host rồi chuyển socket sang chế độ không chặn. */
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
 * Xử lý một dòng stdin, giữ tối đa một frame chờ gửi.
 * @return 1 nếu đã lấy một dòng, 0 nếu cần đọc thêm, -1 khi gặp lỗi.
 */
static int prepare_request(struct client *client) {
    char *end = memchr(client->line, '\n', client->used);
    if (!end && !client->eof && client->used < sizeof(client->line))
        return 0;
    size_t size = end ? (size_t)(end - client->line) : client->used;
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
    client->used -= consumed;
    memmove(client->line, client->line + consumed, client->used);
    return 1;
}

/** Ghi tiếp từ byte đầu tiên chưa gửi, kể cả khi send() chỉ ghi được một phần. */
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
        client->pending++;
    }
    return 0;
}

/** Mỗi sự kiện được chuyển ngay cho giao diện, độc lập với số phản hồi đang chờ. */
static int publish(struct client *client, const uint8_t *payload, size_t size) {
    json_t *message = json_loadb((const char *)payload, size, JSON_REJECT_DUPLICATES, NULL);
    const char *type = json_string_value(json_object_get(message, "type"));
    if (!type || (strcmp(type, "response") && strcmp(type, "event"))) {
        fprintf(stderr, "Invalid server message\n");
        json_decref(message);
        return -1;
    }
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

/** Đọc một đoạn TCP và chuyển tất cả các frame đã hoàn chỉnh sang stdout. */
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

/** Theo dõi đồng thời stdin và TCP. Khi stdin đóng, nhận nốt phản hồi đã yêu cầu. */
static int run_client(int fd, struct client *client) {
    for (;;) {
        while (!client->wire && client->used) {
            int result = prepare_request(client);
            if (result < 0)
                return -1;
            if (result == 0)
                break;
        }
        int draining = client->eof && !client->wire;
        if (draining && !client->pending)
            return 0;
        struct pollfd fds[] = {
            {.fd = client->wire || client->eof ? -1 : STDIN_FILENO, .events = POLLIN},
            {.fd = fd, .events = POLLIN | (client->wire ? POLLOUT : 0)}
        };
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

/** Chạy một tiến trình client cho một kết nối TCP. */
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
