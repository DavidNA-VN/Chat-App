#include <stdio.h>
#include <sys/socket.h>

/* Chỉ dùng trong bản server kiểm thử với -Wl,--wrap=send. */
ssize_t __real_send(int fd, const void *data, size_t size, int flags);

ssize_t __wrap_send(int fd, const void *data, size_t size, int flags) {
    static int first = 1;
    if (!first || size <= 7)
        return __real_send(fd, data, size, flags);

    /* Buộc server gửi phần còn lại ở lượt POLLOUT tiếp theo. */
    ssize_t sent = __real_send(fd, data, 7, flags);
    if (sent > 0) {
        fprintf(stderr, "partial: %zd/%zu\n", sent, size);
        first = 0;
    }
    return sent;
}
