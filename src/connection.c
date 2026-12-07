#include "proxy.h"

#include <errno.h>
#include <stdio.h>
#include <unistd.h>

static const char *reason_for(int status)
{
    switch (status) {
    case 405: return "Method Not Allowed";
    case 408: return "Request Timeout";
    case 414: return "URI Too Long";
    case 431: return "Request Header Fields Too Large";
    case 501: return "Not Implemented";
    default: return "Bad Request";
    }
}

static void serve_miss(int client_fd, const HttpRequest *request,
                       const ProxyConfig *config, CacheEntry *cache)
{
    int origin_fd = connect_origin(request, config->timeout_seconds);
    if (origin_fd < 0) {
        bool timed_out = errno == ETIMEDOUT;
        send_http_error(client_fd, timed_out ? 504 : 502,
                        timed_out ? "Gateway Timeout" : "Bad Gateway");
        return;
    }
    if (send_origin_request(origin_fd, request) < 0) {
        send_http_error(client_fd, 502, "Bad Gateway");
        close(origin_fd);
        return;
    }
    if (cache_begin(cache) < 0) {
        send_http_error(client_fd, 500, "Internal Server Error");
        close(origin_fd);
        return;
    }

    RelayResult result = {0};
    int relayed = relay_response(origin_fd, client_fd, cache->fd, &result);
    close(origin_fd);
    if (relayed == 0 && result.cacheable) {
        if (cache_commit(cache) < 0)
            perror("cache commit");
    } else if (relayed < 0 && !result.started) {
        send_http_error(client_fd, result.timed_out ? 504 : 502,
                        result.timed_out ? "Gateway Timeout" : "Bad Gateway");
    }
    cache_abort(cache);
}

void serve_client(int client_fd, const ProxyConfig *config, Logger *logger)
{
    if (set_socket_timeout(client_fd, config->timeout_seconds) < 0)
        return;
    HttpRequest request;
    int status = read_http_request(client_fd, &request);
    if (status != 0) {
        send_http_error(client_fd, status, reason_for(status));
        return;
    }

    CacheEntry cache;
    if (cache_prepare(&cache, config->data_dir, request.cache_key_url) < 0) {
        send_http_error(client_fd, 500, "Internal Server Error");
        return;
    }
    int cached_fd = cache_open(&cache);
    if (cached_fd < 0 && errno != ENOENT) {
        send_http_error(client_fd, 500, "Internal Server Error");
        return;
    }
    bool hit = cached_fd >= 0;
    LogJob log_job;
    if (log_job_start(&log_job, logger, request.cache_key_url, hit) < 0)
        perror("log thread");
    printf("%s %s\n", hit ? "HIT " : "MISS", request.cache_key_url);

    if (hit) {
        if (copy_fd(cached_fd, client_fd) < 0)
            perror("cache response");
        close(cached_fd);
    } else {
        serve_miss(client_fd, &request, config, &cache);
    }
    /* Join after response processing, so logging can overlap network I/O. */
    if (log_job_finish(&log_job) < 0)
        perror("log completion");
}
