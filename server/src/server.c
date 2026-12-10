/**
 * @file server.c
 * @brief Server TCP nhi?u client d?ng poll() v? socket non-blocking.
 *
 * M?i client gi? b? ??c frame v? d? li?u ch? g?i ri?ng. Hi?n server ph?n h?i
 * nguy?n payload nh?n ???c ?? ki?m tra framing tr??c khi gh?p nghi?p v? chat.
 */
#include "frame.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MAX_CLIENTS 32 /* S? k?t n?i ??ng th?i, ch?a t?nh socket l?ng nghe. */
#define OUTPUT_LIMIT (1024 * 1024) /* T?i ?a 1 MiB ch? g?i cho m?i client. */

/* Slot i d?ng chung ch? s? v?i sockets[i]; slot 0 d?nh cho listener. */
struct client {
    struct frame_reader reader;
    uint8_t *output;
    size_t length;
    size_t sent; /* Ph?n ch?a g?i n?m trong output[sent..length). */
};

/**
 * @brief B?t O_NONBLOCK, gi? c?c c? tr?ng th?i hi?n c? c?a socket.
 * @param[in] fd Socket ?? m?.
 * @return 0 khi th?nh c?ng, -1 khi fcntl() l?i; errno gi? nguy?n l?i.
 */
static int nonblocking(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0)
        return -1;
    return fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

/**
 * @brief ??ng socket v? thu h?i to?n b? d? li?u c?a m?t client.
 * @param[in,out] socket Slot ?ang d?ng, ???c ??nh d?u fd = -1 sau khi ??ng.
 * @param[in,out] client Gi?i ph?ng frame nh?n d? v? buffer g?i, ??t l?i v? 0.
 */
static void disconnect(struct pollfd *socket, struct client *client) {
    close(socket->fd);
    socket->fd = -1;
    frame_reader_clear(&client->reader);
    free(client->output);
    *client = (struct client){0};
}

/**
 * @brief Nh?n m?t ?o?n TCP, t?ch c?c frame ho?n ch?nh v? x?p ph?n h?i echo.
 *
 * TCP c? th? chia m?t frame qua nhi?u l?n recv() ho?c g?p nhi?u frame.
 * Reader gi? ph?n nh?n d?. Buffer output thu?c client, ???c disconnect()
 * gi?i ph?ng; payload v? wire t?m ???c gi?i ph?ng ngay trong h?m n?y.
 *
 * @param[in] fd Socket client ? ch? ?? non-blocking.
 * @param[in,out] client Tr?ng th?i nh?n v? h?ng ??i g?i c?a k?t n?i.
 * @return 0 n?u x? l? ???c ho?c c?n ??i th?m; -1 n?u EOF, frame sai,
 * l?i b? nh?, l?i socket ho?c h?ng ??i v??t gi?i h?n. Caller ??ng phi?n.
 */
static int receive_frames(int fd, struct client *client) {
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
        uint8_t *payload, *wire;
        size_t size, wire_size;
        enum frame_result result = frame_read(&client->reader, &input,
                                               &remaining, &payload, &size);
        if (result == FRAME_ERROR)
            return -1;
        if (result == FRAME_PENDING)
            break;
        /* ?i?m gh?p x? l? nghi?p v?: hi?n ??ng l?i payload ?? echo. */
        int encoded = frame_encode(payload, size, &wire, &wire_size);
        free(payload);
        if (encoded < 0)
            return -1;
        size_t pending = client->length - client->sent;
        if (pending + wire_size > OUTPUT_LIMIT) {
            free(wire);
            return -1;
        }
        /* D?n ph?n ch?a g?i v? ??u tr??c khi n?i frame m?i v?o h?ng ??i. */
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
    }
    return 0;
}

/**
 * @brief Kh?i t?o server v? ph?c v? c?c k?t n?i b?ng m?t v?ng poll().
 * @param[in] argc Ph?i b?ng 2, g?m t?n ch??ng tr?nh v? c?ng.
 * @param[in] argv argv[1] ch?a c?ng TCP trong kho?ng 1..65535.
 * @return 1 khi tham s? ho?c kh?i t?o/poll l?i; 0 n?u v?ng ph?c v? k?t th?c.
 */
int main(int argc, char **argv) {
    char *end = NULL;
    long port = argc == 2 ? strtol(argv[1], &end, 10) : 0;
    if (argc != 2 || *end || port < 1 || port > 65535) {
        fprintf(stderr, "Usage: %s PORT\n", argv[0]);
        return 1;
    }
    /* G?i t?i peer ?? ??ng s? tr? l?i, tr?nh SIGPIPE k?t th?c c? server. */
    signal(SIGPIPE, SIG_IGN);
    struct pollfd sockets[MAX_CLIENTS + 1];
    struct client clients[MAX_CLIENTS + 1] = {0};
    for (int i = 0; i <= MAX_CLIENTS; i++)
        sockets[i] = (struct pollfd){.fd = -1};
    /* T?o socket, cho ph?p bind l?i c?ng r?i chuy?n sang non-blocking. */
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
    sockets[0] = (struct pollfd){.fd = listener, .events = POLLIN};
    int status = 0;
    /* poll() ng? ch? s? ki?n, m?i l??t x? l? c?c socket ?ang s?n s?ng. */
    for (;;) {
        /* Ch? theo d?i POLLOUT khi c?n d? li?u, tr?nh v?ng l?p ch?y li?n t?c. */
        for (int i = 1; i <= MAX_CLIENTS; i++)
            sockets[i].events = POLLIN |
                (clients[i].length > clients[i].sent ? POLLOUT : 0);
        if (poll(sockets, MAX_CLIENTS + 1, -1) < 0) {
            if (errno == EINTR)
                continue;
            perror("poll");
            status = 1;
            break;
        }
        /* Nh?n m?t k?t n?i m?i l??t; poll ti?p theo b?o n?u c?n k?t n?i ch?. */
        if (sockets[0].revents & POLLIN) {
            int fd = accept(listener, NULL, NULL);
            if (fd >= 0) {
                int slot;
                for (slot = 1; slot <= MAX_CLIENTS; slot++)
                    if (sockets[slot].fd < 0)
                        break;
                if (slot > MAX_CLIENTS || nonblocking(fd) < 0)
                    close(fd);
                else
                    sockets[slot] = (struct pollfd){.fd = fd};
            }
        }
        for (int i = 1; i <= MAX_CLIENTS; i++) {
            short events = sockets[i].revents;
            if (sockets[i].fd < 0)
                continue;
            if (events & (POLLERR | POLLNVAL)) {
                disconnect(&sockets[i], &clients[i]);
                continue;
            }
            /* ??c c? khi HUP ?? x? l? byte c?n trong buffer tr??c khi g?p EOF. */
            if ((events & (POLLIN | POLLHUP)) &&
                receive_frames(sockets[i].fd, &clients[i]) < 0) {
                disconnect(&sockets[i], &clients[i]);
                continue;
            }
            /* send() c? th? g?i thi?u; l??t POLLOUT sau ti?p t?c t? sent. */
            if (events & POLLOUT) {
                struct client *client = &clients[i];
                ssize_t count = send(sockets[i].fd,
                    client->output + client->sent,
                    client->length - client->sent, 0);
                if (count > 0)
                    client->sent += (size_t)count;
                else if (count == 0 || (errno != EINTR &&
                         errno != EAGAIN && errno != EWOULDBLOCK))
                    disconnect(&sockets[i], client);
            }
        }
    }
    for (int i = 1; i <= MAX_CLIENTS; i++)
        if (sockets[i].fd >= 0) disconnect(&sockets[i], &clients[i]);
    close(listener);
    return status;
}
