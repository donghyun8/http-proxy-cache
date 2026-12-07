#include "proxy.h"

#include <errno.h>
#include <signal.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <netinet/in.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t stopping = 0;

static void stop_server(int signal_number)
{
    (void)signal_number;
    stopping = 1;
}

static void reap_children(int signal_number)
{
    (void)signal_number;
    int saved_errno = errno;
    while (waitpid(-1, NULL, WNOHANG) > 0) {}
    errno = saved_errno;
}

static unsigned parse_number(const char *value, unsigned limit)
{
    char *end;
    errno = 0;
    unsigned long result = strtoul(value, &end, 10);
    if (errno != 0 || *value == '\0' || *end != '\0' || result == 0 || result > limit)
        return 0;
    return (unsigned)result;
}

static int options(int argc, char **argv, ProxyConfig *config)
{
    *config = (ProxyConfig){.port = 39999, .timeout_seconds = 10, .data_dir = ".proxy-cache"};
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--help") == 0) {
            puts("Usage: proxy_cache [--port 39999] [--data-dir .proxy-cache] [--timeout 10]");
            exit(0);
        }
        if (i + 1 >= argc)
            return -1;
        const char *name = argv[i++];
        const char *value = argv[i];
        if (strcmp(name, "--port") == 0) {
            unsigned port = parse_number(value, 65535);
            if (port == 0) return -1;
            config->port = (unsigned short)port;
        } else if (strcmp(name, "--timeout") == 0) {
            config->timeout_seconds = parse_number(value, 3600);
            if (config->timeout_seconds == 0) return -1;
        } else if (strcmp(name, "--data-dir") == 0) {
            config->data_dir = value;
        } else {
            return -1;
        }
    }
    return 0;
}

static int listen_socket(unsigned short port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    int enabled = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &enabled, sizeof(enabled));
    struct sockaddr_in address = {
        .sin_family = AF_INET,
        .sin_port = htons(port),
        .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
    };
    if (bind(fd, (struct sockaddr *)&address, sizeof(address)) < 0 || listen(fd, 64) < 0) {
        int error = errno;
        close(fd);
        errno = error;
        return -1;
    }
    return fd;
}

int main(int argc, char **argv)
{
    ProxyConfig config;
    if (options(argc, argv, &config) < 0) {
        fputs("Invalid options. Run with --help for usage.\n", stderr);
        return EXIT_FAILURE;
    }
    if (mkdir_if_missing(config.data_dir) < 0) {
        perror("data directory");
        return EXIT_FAILURE;
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGPIPE, SIG_IGN);
    struct sigaction stop_action = {.sa_handler = stop_server};
    struct sigaction child_action = {.sa_handler = reap_children, .sa_flags = SA_RESTART};
    sigemptyset(&stop_action.sa_mask);
    sigemptyset(&child_action.sa_mask);
    sigaction(SIGINT, &stop_action, NULL);
    sigaction(SIGTERM, &stop_action, NULL);
    sigaction(SIGCHLD, &child_action, NULL);

    int listener = listen_socket(config.port);
    if (listener < 0) {
        perror("listen socket");
        return EXIT_FAILURE;
    }
    Logger logger;
    if (logger_open(&logger, config.data_dir, config.port) < 0) {
        perror("logger (check the port's semaphore with ipcs -s if it already exists)");
        close(listener);
        return EXIT_FAILURE;
    }
    time_t started = time(NULL);
    unsigned long children = 0;
    printf("HTTP proxy listening on 127.0.0.1:%u\n", config.port);

    while (!stopping) {
        struct pollfd ready = {.fd = listener, .events = POLLIN};
        int events = poll(&ready, 1, 250);
        if (events < 0 && errno == EINTR)
            continue;
        if (events < 0) {
            perror("poll");
            break;
        }
        if (events == 0 || stopping)
            continue;
        int client = accept(listener, NULL, NULL);
        if (client < 0) {
            if (errno == EINTR) continue;
            perror("accept");
            break;
        }
        pid_t child = fork();
        if (child == 0) {
            signal(SIGINT, SIG_DFL);
            signal(SIGTERM, SIG_DFL);
            close(listener);
            serve_client(client, &config, &logger);
            close(client);
            close(logger.fd);
            _exit(EXIT_SUCCESS);
        }
        if (child < 0)
            perror("fork");
        else
            children++;
        close(client);
    }

    close(listener);
    /* Keep the log semaphore alive until all request workers have finished. */
    while (waitpid(-1, NULL, 0) > 0 || errno == EINTR) {}
    char summary[160];
    snprintf(summary, sizeof(summary), "[SERVER] runtime=%llds children=%lu\n",
             (long long)(time(NULL) - started), children);
    if (logger_write(&logger, summary) < 0)
        perror("server summary");
    logger_close(&logger);
    return EXIT_SUCCESS;
}
