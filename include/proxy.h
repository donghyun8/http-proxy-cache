#ifndef PROXY_H
#define PROXY_H

#include <limits.h>
#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

#define REQUEST_LIMIT 16384
#define URL_LIMIT 4096
#define IO_BUFFER_SIZE 16384

typedef struct {
    unsigned short port;
    unsigned timeout_seconds;
    const char *data_dir;
} ProxyConfig;

typedef struct {
    char host[256];
    char authority[272];
    char path[URL_LIMIT];
    char cache_key_url[URL_LIMIT + 280];
    unsigned short port;
} HttpRequest;

typedef struct {
    char directory[PATH_MAX];
    char final_path[PATH_MAX];
    char temporary_path[PATH_MAX];
    int fd;
} CacheEntry;

typedef struct {
    int fd;
    int semaphore_id;
} Logger;

typedef struct {
    Logger *logger;
    pthread_t thread;
    bool started;
    int result;
    char message[URL_LIMIT + 512];
} LogJob;

typedef struct {
    bool started;
    bool timed_out;
    bool cacheable;
    size_t bytes;
} RelayResult;

int write_all(int fd, const void *data, size_t length);
int copy_fd(int from, int to);
int mkdir_if_missing(const char *path);
int set_socket_timeout(int fd, unsigned seconds);
void send_http_error(int fd, int status, const char *reason);

/* Returns an HTTP status on malformed/unsupported requests, zero on success. */
int read_http_request(int fd, HttpRequest *request);
int connect_origin(const HttpRequest *request, unsigned timeout_seconds);
int send_origin_request(int fd, const HttpRequest *request);
int relay_response(int origin_fd, int client_fd, int cache_fd, RelayResult *result);

int cache_prepare(CacheEntry *entry, const char *data_dir, const char *url);
int cache_open(const CacheEntry *entry);
int cache_begin(CacheEntry *entry);
int cache_commit(CacheEntry *entry);
void cache_abort(CacheEntry *entry);

int logger_open(Logger *logger, const char *data_dir, unsigned short port);
int log_job_start(LogJob *job, Logger *logger, const char *url, bool hit);
int log_job_finish(LogJob *job);
int logger_write(Logger *logger, const char *message);
void logger_close(Logger *logger);

void serve_client(int client_fd, const ProxyConfig *config, Logger *logger);

#endif
