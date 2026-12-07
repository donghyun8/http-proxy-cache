#include "proxy.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/sem.h>
#include <time.h>
#include <unistd.h>

union SemaphoreArgument {
    int value;
};

static int semaphore_change(int id, short change)
{
    struct sembuf operation = {.sem_num = 0, .sem_op = change, .sem_flg = SEM_UNDO};
    int result;
    do {
        result = semop(id, &operation, 1);
    } while (result < 0 && errno == EINTR);
    return result;
}

int logger_open(Logger *logger, const char *data_dir, unsigned short port)
{
    logger->fd = -1;
    logger->semaphore_id = -1;
    char directory[PATH_MAX], path[PATH_MAX];
    int size = snprintf(directory, sizeof(directory), "%s/logfile", data_dir);
    if (size < 0 || (size_t)size >= sizeof(directory) || mkdir_if_missing(directory) < 0)
        return -1;
    size = snprintf(path, sizeof(path), "%s/logfile.txt", directory);
    if (size < 0 || (size_t)size >= sizeof(path))
        return -1;
    logger->fd = open(path, O_CREAT | O_WRONLY | O_APPEND, 0644);
    if (logger->fd < 0)
        return -1;
    /* Do not reset a semaphore owned by another running server. */
    logger->semaphore_id = semget((key_t)port, 1, IPC_CREAT | IPC_EXCL | 0600);
    if (logger->semaphore_id < 0) {
        int error = errno;
        close(logger->fd);
        logger->fd = -1;
        errno = error;
        return -1;
    }
    union SemaphoreArgument argument = {.value = 1};
    if (semctl(logger->semaphore_id, 0, SETVAL, argument) < 0) {
        int error = errno;
        logger_close(logger);
        errno = error;
        return -1;
    }
    return 0;
}

int logger_write(Logger *logger, const char *message)
{
    if (semaphore_change(logger->semaphore_id, -1) < 0)
        return -1;
    int written = write_all(logger->fd, message, strlen(message));
    int released = semaphore_change(logger->semaphore_id, 1);
    return written < 0 || released < 0 ? -1 : 0;
}

static void *write_log(void *argument)
{
    LogJob *job = argument;
    job->result = logger_write(job->logger, job->message);
    return NULL;
}

int log_job_start(LogJob *job, Logger *logger, const char *url, bool hit)
{
    memset(job, 0, sizeof(*job));
    job->logger = logger;
    time_t now = time(NULL);
    struct tm local;
    char timestamp[32];
    if (localtime_r(&now, &local) == NULL ||
        strftime(timestamp, sizeof(timestamp), "%Y-%m-%d %H:%M:%S", &local) == 0)
        return -1;
    snprintf(job->message, sizeof(job->message), "[%s] %s pid=%ld %s\n",
             hit ? "HIT" : "MISS", timestamp, (long)getpid(), url);
    int error = pthread_create(&job->thread, NULL, write_log, job);
    if (error != 0) {
        errno = error;
        return -1;
    }
    job->started = true;
    return 0;
}

int log_job_finish(LogJob *job)
{
    if (!job->started)
        return 0;
    int error = pthread_join(job->thread, NULL);
    job->started = false;
    if (error != 0) {
        errno = error;
        return -1;
    }
    return job->result;
}

void logger_close(Logger *logger)
{
    if (logger->fd >= 0)
        close(logger->fd);
    if (logger->semaphore_id >= 0)
        semctl(logger->semaphore_id, 0, IPC_RMID);
    logger->fd = -1;
    logger->semaphore_id = -1;
}
