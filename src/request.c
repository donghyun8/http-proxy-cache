#include "proxy.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int parse_target(char *target, HttpRequest *request)
{
    if (strncmp(target, "https://", 8) == 0)
        return 501;
    if (strncmp(target, "http://", 7) != 0)
        return 400;

    char *authority = target + 7;
    size_t authority_length = strcspn(authority, "/?#");
    if (authority_length == 0 || authority_length >= sizeof(request->authority))
        return 400;
    char suffix[URL_LIMIT];
    const char *path = authority + authority_length;
    if (strchr(target, '#') != NULL)
        return 400;
    int size = snprintf(suffix, sizeof(suffix), "%s%s", *path == '/' ? "" : "/", path);
    if (size < 0 || (size_t)size >= sizeof(suffix))
        return 414;
    authority[authority_length] = '\0';

    /* Normalize host case so equivalent absolute URLs share a cache key. */
    for (char *p = authority; *p != '\0'; ++p) {
        if (!(isalnum((unsigned char)*p) || *p == '.' || *p == '-' || *p == ':'))
            return 400;
        *p = (char)tolower((unsigned char)*p);
    }
    request->port = 80;
    char *port = strchr(authority, ':');
    if (port != NULL) {
        *port++ = '\0';
        if (*port == '\0')
            return 400;
        for (char *p = port; *p; ++p)
            if (!isdigit((unsigned char)*p))
                return 400;
        char *end;
        errno = 0;
        unsigned long number = strtoul(port, &end, 10);
        if (errno != 0 || *end != '\0' || number == 0 || number > 65535)
            return 400;
        request->port = (unsigned short)number;
    }
    if (strlen(authority) == 0 || strlen(authority) >= sizeof(request->host))
        return 400;
    strcpy(request->host, authority);
    strcpy(request->path, suffix);
    if (request->port == 80)
        snprintf(request->authority, sizeof(request->authority), "%s", request->host);
    else
        snprintf(request->authority, sizeof(request->authority), "%s:%u", request->host, request->port);
    snprintf(request->cache_key_url, sizeof(request->cache_key_url), "http://%s%s",
             request->authority, request->path);
    return 0;
}

int read_http_request(int fd, HttpRequest *request)
{
    char header[REQUEST_LIMIT + 1];
    size_t used = 0;
    for (;;) {
        ssize_t count = read(fd, header + used, REQUEST_LIMIT - used);
        if (count < 0 && errno == EINTR)
            continue;
        if (count < 0)
            return errno == EAGAIN || errno == EWOULDBLOCK ? 408 : 400;
        if (count == 0)
            return 400;
        if (memchr(header + used, '\0', (size_t)count) != NULL)
            return 400;
        used += (size_t)count;
        header[used] = '\0';
        if (strstr(header, "\r\n\r\n") != NULL)
            break;
        if (used == REQUEST_LIMIT)
            return 431;
    }

    char method[16], target[URL_LIMIT], version[16], extra;
    char *line_end = strstr(header, "\r\n");
    if (line_end == NULL)
        return 400;
    *line_end = '\0';
    if (sscanf(header, "%15s %4095s %15s %c", method, target, version, &extra) != 3)
        return 400;
    if (strcmp(method, "CONNECT") == 0)
        return 501;
    if (strcmp(method, "GET") != 0)
        return 405;
    if (strcmp(version, "HTTP/1.0") != 0 && strcmp(version, "HTTP/1.1") != 0)
        return 400;
    return parse_target(target, request);
}

int send_origin_request(int fd, const HttpRequest *request)
{
    char message[URL_LIMIT + 512];
    int length = snprintf(message, sizeof(message),
                          "GET %s HTTP/1.0\r\nHost: %s\r\n"
                          "Connection: close\r\nAccept: */*\r\n\r\n",
                          request->path, request->authority);
    if (length < 0 || (size_t)length >= sizeof(message))
        return -1;
    return write_all(fd, message, (size_t)length);
}
