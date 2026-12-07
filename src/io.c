#include "proxy.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

int write_all(int fd, const void *data, size_t length)
{
    const unsigned char *next = data;
    while (length > 0) {
        ssize_t written = write(fd, next, length);
        if (written < 0 && errno == EINTR)
            continue;
        if (written <= 0)
            return -1;
        next += written;
        length -= (size_t)written;
    }
    return 0;
}

int copy_fd(int from, int to)
{
    unsigned char buffer[IO_BUFFER_SIZE];
    for (;;) {
        ssize_t count = read(from, buffer, sizeof(buffer));
        if (count < 0 && errno == EINTR)
            continue;
        if (count < 0)
            return -1;
        if (count == 0)
            return 0;
        if (write_all(to, buffer, (size_t)count) < 0)
            return -1;
    }
}

int mkdir_if_missing(const char *path)
{
    if (mkdir(path, 0755) == 0)
        return 0;
    if (errno != EEXIST)
        return -1;
    struct stat info;
    return stat(path, &info) == 0 && S_ISDIR(info.st_mode) ? 0 : -1;
}

int set_socket_timeout(int fd, unsigned seconds)
{
    struct timeval timeout = {.tv_sec = seconds, .tv_usec = 0};
    if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) < 0)
        return -1;
    return setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
}

void send_http_error(int fd, int status, const char *reason)
{
    char response[512];
    size_t body_length = strlen(reason) + 1;
    int length = snprintf(response, sizeof(response),
                          "HTTP/1.0 %d %s\r\nContent-Type: text/plain\r\n"
                          "Content-Length: %zu\r\nConnection: close\r\n\r\n%s\n",
                          status, reason, body_length, reason);
    if (length > 0 && (size_t)length < sizeof(response))
        (void)write_all(fd, response, (size_t)length);
}
