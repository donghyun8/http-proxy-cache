#include "proxy.h"

#include <fcntl.h>
#include <openssl/evp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int cache_prepare(CacheEntry *entry, const char *data_dir, const char *url)
{
    memset(entry, 0, sizeof(*entry));
    entry->fd = -1;
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned digest_length;
    if (EVP_Digest(url, strlen(url), digest, &digest_length, EVP_sha1(), NULL) != 1 ||
        digest_length != 20)
        return -1;
    char hash[41];
    for (unsigned i = 0; i < digest_length; ++i)
        snprintf(hash + i * 2, 3, "%02x", digest[i]);

    char cache_root[PATH_MAX];
    int size = snprintf(cache_root, sizeof(cache_root), "%s/cache", data_dir);
    if (size < 0 || (size_t)size >= sizeof(cache_root) || mkdir_if_missing(cache_root) < 0)
        return -1;
    size = snprintf(entry->directory, sizeof(entry->directory), "%s/%.3s", cache_root, hash);
    if (size < 0 || (size_t)size >= sizeof(entry->directory) ||
        mkdir_if_missing(entry->directory) < 0)
        return -1;
    size = snprintf(entry->final_path, sizeof(entry->final_path), "%s/%s",
                    entry->directory, hash + 3);
    return size >= 0 && (size_t)size < sizeof(entry->final_path) ? 0 : -1;
}

int cache_open(const CacheEntry *entry)
{
    return open(entry->final_path, O_RDONLY);
}

int cache_begin(CacheEntry *entry)
{
    int size = snprintf(entry->temporary_path, sizeof(entry->temporary_path), "%s/.pending-XXXXXX",
                        entry->directory);
    if (size < 0 || (size_t)size >= sizeof(entry->temporary_path))
        return -1;
    entry->fd = mkstemp(entry->temporary_path);
    return entry->fd < 0 ? -1 : 0;
}

int cache_commit(CacheEntry *entry)
{
    int result = close(entry->fd);
    entry->fd = -1;
    if (result < 0)
        return -1;
    /* Publish only a complete response. Concurrent readers never see a partial file. */
    if (rename(entry->temporary_path, entry->final_path) < 0)
        return -1;
    entry->temporary_path[0] = '\0';
    return 0;
}

void cache_abort(CacheEntry *entry)
{
    if (entry->fd >= 0) {
        close(entry->fd);
        entry->fd = -1;
    }
    if (entry->temporary_path[0] != '\0') {
        unlink(entry->temporary_path);
        entry->temporary_path[0] = '\0';
    }
}
