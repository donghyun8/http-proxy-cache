#include "proxy.h"

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

static int connect_with_timeout(int fd, const struct addrinfo *address, unsigned seconds)
{
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0)
        return -1;
    int result = connect(fd, address->ai_addr, address->ai_addrlen);
    if (result < 0 && errno != EINPROGRESS)
        return -1;
    if (result < 0) {
        struct pollfd event = {.fd = fd, .events = POLLOUT};
        do {
            result = poll(&event, 1, (int)seconds * 1000);
        } while (result < 0 && errno == EINTR);
        if (result == 0) {
            errno = ETIMEDOUT;
            return -1;
        }
        if (result < 0)
            return -1;
        int error = 0;
        socklen_t length = sizeof(error);
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &length) < 0)
            return -1;
        if (error != 0) {
            errno = error;
            return -1;
        }
    }
    return fcntl(fd, F_SETFL, flags);
}

int connect_origin(const HttpRequest *request, unsigned timeout_seconds)
{
    char service[6];
    snprintf(service, sizeof(service), "%u", request->port);
    struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM};
    struct addrinfo *addresses;
    if (getaddrinfo(request->host, service, &hints, &addresses) != 0) {
        errno = EHOSTUNREACH;
        return -1;
    }

    int fd = -1;
    int error = ECONNREFUSED;
    for (struct addrinfo *address = addresses; address != NULL; address = address->ai_next) {
        fd = socket(address->ai_family, address->ai_socktype, address->ai_protocol);
        if (fd < 0) {
            error = errno;
            continue;
        }
        if (connect_with_timeout(fd, address, timeout_seconds) == 0 &&
            set_socket_timeout(fd, timeout_seconds) == 0)
            break;
        error = errno;
        close(fd);
        fd = -1;
    }
    freeaddrinfo(addresses);
    if (fd < 0)
        errno = error;
    return fd;
}

/* Parse a bounded header copy; response body buffers remain binary data. */
static int response_info(char *header, long long *content_length, bool *cacheable)
{
    int status;
    if (sscanf(header, "HTTP/%*u.%*u %d", &status) != 1 || status < 200 || status > 599)
        return -1;
    *content_length = -1;
    *cacheable = status == 200;
    char *line = strstr(header, "\r\n");
    while (line != NULL && line[2] != '\r') {
        line += 2;
        char *end = strstr(line, "\r\n");
        if (end == NULL)
            return -1;
        *end = '\0';
        if (strncasecmp(line, "Content-Length:", 15) == 0) {
            char *value = line + 15;
            while (*value == ' ' || *value == '\t')
                value++;
            if (*value < '0' || *value > '9')
                return -1;
            char *tail;
            errno = 0;
            long long parsed = strtoll(value, &tail, 10);
            while (*tail == ' ' || *tail == '\t')
                tail++;
            if (errno != 0 || *tail != '\0' ||
                (*content_length >= 0 && *content_length != parsed))
                return -1;
            *content_length = parsed;
        }
        if (strncasecmp(line, "Transfer-Encoding:", 18) == 0)
            *cacheable = false;
        *end = '\r';
        line = end;
    }
    return 0;
}

static ssize_t read_origin(int fd, void *buffer, size_t size, RelayResult *result)
{
    ssize_t count;
    do {
        count = read(fd, buffer, size);
    } while (count < 0 && errno == EINTR);
    if (count < 0)
        result->timed_out = errno == EAGAIN || errno == EWOULDBLOCK;
    return count;
}

static int forward_chunk(int client_fd, int cache_fd, const void *data, size_t size,
                         RelayResult *result)
{
    if (write_all(client_fd, data, size) < 0)
        return -1;
    result->started = true;
    result->bytes += size;
    if (result->cacheable && write_all(cache_fd, data, size) < 0)
        return -1;
    return 0;
}

int relay_response(int origin_fd, int client_fd, int cache_fd, RelayResult *result)
{
    char first[REQUEST_LIMIT + 1];
    size_t used = 0;
    char *header_end = NULL;
    while (header_end == NULL) {
        ssize_t count = read_origin(origin_fd, first + used, REQUEST_LIMIT - used, result);
        if (count <= 0)
            return -1;
        used += (size_t)count;
        first[used] = '\0';
        header_end = strstr(first, "\r\n\r\n");
        if (header_end == NULL && used == REQUEST_LIMIT)
            return -1;
    }
    size_t header_length = (size_t)(header_end - first) + 4;
    char header[REQUEST_LIMIT + 1];
    memcpy(header, first, header_length);
    header[header_length] = '\0';
    long long expected;
    if (response_info(header, &expected, &result->cacheable) < 0)
        return -1;
    size_t body_bytes = used - header_length;
    if (expected >= 0 && (unsigned long long)expected < body_bytes)
        return -1;
    if (forward_chunk(client_fd, cache_fd, first, used, result) < 0)
        return -1;

    unsigned char buffer[IO_BUFFER_SIZE];
    while (expected < 0 || (unsigned long long)expected > body_bytes) {
        ssize_t count = read_origin(origin_fd, buffer, sizeof(buffer), result);
        if (count < 0)
            return -1;
        if (count == 0)
            return expected < 0 || (unsigned long long)expected == body_bytes ? 0 : -1;
        body_bytes += (size_t)count;
        if (expected >= 0 && (unsigned long long)expected < body_bytes)
            return -1;
        if (forward_chunk(client_fd, cache_fd, buffer, (size_t)count, result) < 0)
            return -1;
    }
    return 0;
}
