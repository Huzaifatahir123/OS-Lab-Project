#include "cache.h"

#include <fcntl.h>

#define RATE_ATTACH_RETRIES 40
#define RATE_ATTACH_DELAY_MS 250

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint64_t used_bytes;
    uint64_t entry_count;
} CacheDiskHeader;

typedef struct {
    uint32_t uri_len;
    uint32_t headers_len;
    uint64_t body_len;
    uint64_t frequency;
} CacheDiskEntryHeader;

static int ensure_parent_directory(const char *path)
{
    char copy[PATH_MAX];
    if (strlen(path) >= sizeof(copy)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    snprintf(copy, sizeof(copy), "%s", path);
    char *slash = strrchr(copy, '/');
    if (slash == NULL)
        return 0;
    *slash = '\0';
    if (copy[0] == '\0')
        return 0;
    if (mkdir(copy, 0775) == -1 && errno != EEXIST)
        return -1;
    return 0;
}

int mws_cache_persistence_open(MwsCacheServer *server)
{
    if (server == NULL)
        return -1;
    if (ensure_parent_directory(server->snapshot_path) == -1)
        return -1;

    size_t desired = sizeof(CacheDiskHeader) + server->max_cache_bytes + 1024U * 1024U;
    server->cache_snapshot_fd = open(server->snapshot_path, O_RDWR | O_CREAT | O_CLOEXEC, 0660);
    if (server->cache_snapshot_fd == -1)
        return -1;
    struct stat st;
    if (fstat(server->cache_snapshot_fd, &st) == -1)
        return -1;
    if ((size_t)st.st_size != desired && ftruncate(server->cache_snapshot_fd, (off_t)desired) == -1)
        return -1;

    server->cache_snapshot_map = mmap(NULL, desired, PROT_READ | PROT_WRITE,
                                      MAP_SHARED, server->cache_snapshot_fd, 0);
    if (server->cache_snapshot_map == MAP_FAILED) {
        server->cache_snapshot_map = NULL;
        return -1;
    }
    server->cache_snapshot_size = desired;
    return 0;
}

int mws_cache_persistence_load(MwsCacheServer *server)
{
    if (server == NULL || server->cache_snapshot_map == NULL)
        return -1;
    CacheDiskHeader header;
    memcpy(&header, server->cache_snapshot_map, sizeof(header));
    if (header.magic != MWS_CACHE_SNAPSHOT_MAGIC ||
        header.version != MWS_CACHE_SNAPSHOT_VERSION ||
        header.used_bytes > server->cache_snapshot_size - sizeof(header))
        return 0;

    unsigned char *base = (unsigned char *)server->cache_snapshot_map + sizeof(header);
    size_t cursor = 0;
    for (uint64_t i = 0; i < header.entry_count; i++) {
        if (cursor + sizeof(CacheDiskEntryHeader) > header.used_bytes)
            break;
        CacheDiskEntryHeader entry_header;
        memcpy(&entry_header, base + cursor, sizeof(entry_header));
        cursor += sizeof(entry_header);
        uint64_t payload = (uint64_t)entry_header.uri_len + entry_header.headers_len + entry_header.body_len;
        if (payload > header.used_bytes - cursor || entry_header.uri_len == 0 ||
            entry_header.uri_len >= MWS_URI_LEN || entry_header.body_len > MWS_CACHE_MAX_OBJECT)
            break;
        char uri[MWS_URI_LEN];
        memcpy(uri, base + cursor, entry_header.uri_len);
        uri[entry_header.uri_len] = '\0';
        cursor += entry_header.uri_len;
        const char *headers = (const char *)(base + cursor);
        cursor += entry_header.headers_len;
        const unsigned char *body = base + cursor;
        cursor += (size_t)entry_header.body_len;
        if (mws_cache_insert(server, uri, headers, entry_header.headers_len,
                             body, entry_header.body_len) == 0) {
            unsigned long bucket = mws_cache_hash(uri);
            pthread_rwlock_wrlock(&server->cache_mtx);
            for (MwsCacheEntry *entry = server->buckets[bucket]; entry; entry = entry->next) {
                if (strcmp(entry->uri, uri) == 0) {
                    entry->frequency = entry_header.frequency ? entry_header.frequency : 1;
                    break;
                }
            }
            pthread_rwlock_unlock(&server->cache_mtx);
        }
    }
    return 0;
}

int mws_cache_persistence_flush(MwsCacheServer *server)
{
    if (server == NULL || server->cache_snapshot_map == NULL)
        return -1;
    unsigned char *base = (unsigned char *)server->cache_snapshot_map + sizeof(CacheDiskHeader);
    size_t available = server->cache_snapshot_size - sizeof(CacheDiskHeader);
    size_t cursor = 0;
    uint64_t count = 0;

    pthread_rwlock_rdlock(&server->cache_mtx);
    for (size_t i = 0; i < MWS_CACHE_BUCKETS; i++) {
        for (MwsCacheEntry *entry = server->buckets[i]; entry; entry = entry->next) {
            size_t uri_len = strlen(entry->uri);
            uint64_t payload = sizeof(CacheDiskEntryHeader) + uri_len +
                               entry->headers_len + entry->body_len;
            if (payload > available - cursor)
                continue;
            CacheDiskEntryHeader disk_entry = {
                .uri_len = (uint32_t)uri_len,
                .headers_len = entry->headers_len,
                .body_len = entry->body_len,
                .frequency = entry->frequency
            };
            memcpy(base + cursor, &disk_entry, sizeof(disk_entry));
            cursor += sizeof(disk_entry);
            memcpy(base + cursor, entry->uri, uri_len);
            cursor += uri_len;
            memcpy(base + cursor, entry->headers, entry->headers_len);
            cursor += entry->headers_len;
            if (entry->body_len) {
                memcpy(base + cursor, entry->body, (size_t)entry->body_len);
                cursor += (size_t)entry->body_len;
            }
            count++;
        }
    }
    pthread_rwlock_unlock(&server->cache_mtx);

    CacheDiskHeader header = {
        .magic = MWS_CACHE_SNAPSHOT_MAGIC,
        .version = MWS_CACHE_SNAPSHOT_VERSION,
        .used_bytes = cursor,
        .entry_count = count
    };
    memcpy(server->cache_snapshot_map, &header, sizeof(header));
    if (msync(server->cache_snapshot_map, server->cache_snapshot_size, MS_SYNC) == -1)
        return -1;
    return 0;
}

int mws_rate_limiter_attach(MwsCacheServer *server)
{
    if (server == NULL)
        return -1;
    for (int attempt = 0; attempt < RATE_ATTACH_RETRIES; attempt++) {
        int fd = shm_open(MWS_RATE_LIMITER_SHM, O_RDWR, 0);
        if (fd >= 0) {
            struct stat st;
            if (fstat(fd, &st) == 0 && (size_t)st.st_size == sizeof(SharedRateLimiter)) {
                void *map = mmap(NULL, sizeof(SharedRateLimiter), PROT_READ | PROT_WRITE,
                                 MAP_SHARED, fd, 0);
                if (map != MAP_FAILED) {
                    SharedRateLimiter *shared = (SharedRateLimiter *)map;
                    if (shared->magic == MWS_SHM_MAGIC &&
                        shared->version == MWS_PROTOCOL_VERSION &&
                        shared->struct_size == sizeof(SharedRateLimiter)) {
                        server->rate_shared = shared;
                        server->rate_shared_fd = fd;
                        break;
                    }
                    munmap(map, sizeof(SharedRateLimiter));
                }
            }
            close(fd);
        }
        struct timespec delay = { .tv_sec = 0, .tv_nsec = RATE_ATTACH_DELAY_MS * 1000000L };
        nanosleep(&delay, NULL);
    }
    if (server->rate_shared == NULL) {
        fprintf(stderr, "Warning: unable to attach to M1 shared rate limiter; rate state persistence is disabled.\n");
        return 0;
    }

    if (ensure_parent_directory(server->rate_snapshot_path) == -1)
        return -1;
    server->rate_disk_fd = open(server->rate_snapshot_path, O_RDWR | O_CREAT | O_CLOEXEC, 0660);
    if (server->rate_disk_fd == -1)
        return -1;
    if (ftruncate(server->rate_disk_fd, (off_t)sizeof(RateLimiterDiskState)) == -1)
        return -1;
    void *disk_map = mmap(NULL, sizeof(RateLimiterDiskState), PROT_READ | PROT_WRITE,
                          MAP_SHARED, server->rate_disk_fd, 0);
    if (disk_map == MAP_FAILED)
        return -1;
    server->rate_disk = (RateLimiterDiskState *)disk_map;

    if (server->rate_disk->magic != MWS_DISK_MAGIC ||
        server->rate_disk->version != MWS_PROTOCOL_VERSION) {
        memset(server->rate_disk, 0, sizeof(*server->rate_disk));
        server->rate_disk->magic = MWS_DISK_MAGIC;
        server->rate_disk->version = MWS_PROTOCOL_VERSION;
        server->rate_disk->entry_count = MWS_MAX_IP_ENTRIES;
        server->rate_disk->max_requests_per_sec = 10;
        server->rate_disk->burst_capacity = 20;
        msync(server->rate_disk, sizeof(*server->rate_disk), MS_SYNC);
    }

    /* Restore bans/counters only when the live shared-memory table is empty. */
    int any_live = 0;
    pthread_mutex_lock(&server->rate_shared->lock);
    for (uint32_t i = 0; i < server->rate_shared->entry_count && i < MWS_MAX_IP_ENTRIES; i++) {
        if (server->rate_shared->entries[i].in_use) {
            any_live = 1;
            break;
        }
    }
    if (!any_live) {
        server->rate_shared->max_requests_per_sec = server->rate_disk->max_requests_per_sec;
        server->rate_shared->burst_capacity = server->rate_disk->burst_capacity;
        server->rate_shared->emergency_lockdown = server->rate_disk->emergency_lockdown;
        for (uint32_t i = 0; i < MWS_MAX_IP_ENTRIES; i++) {
            PersistedIpEntry *src = &server->rate_disk->entries[i];
            if (!src->in_use)
                continue;
            IpRateEntry *dst = &server->rate_shared->entries[i];
            memset(dst, 0, sizeof(*dst));
            snprintf(dst->ip, sizeof(dst->ip), "%s", src->ip);
            dst->in_use = src->in_use;
            dst->is_banned = src->is_banned;
            dst->ban_until_epoch_sec = src->ban_until_epoch_sec;
            dst->total_requests = src->total_requests;
            dst->blocked_requests = src->blocked_requests;
            dst->tokens_milli = (uint64_t)server->rate_shared->burst_capacity * MWS_TOKEN_SCALE;
        }
    }
    pthread_mutex_unlock(&server->rate_shared->lock);
    return 0;
}

int mws_rate_limiter_persist(MwsCacheServer *server)
{
    if (server == NULL || server->rate_shared == NULL || server->rate_disk == NULL)
        return 0;
    if (pthread_mutex_lock(&server->rate_shared->lock) != 0)
        return -1;

    memset(server->rate_disk->entries, 0, sizeof(server->rate_disk->entries));
    server->rate_disk->magic = MWS_DISK_MAGIC;
    server->rate_disk->version = MWS_PROTOCOL_VERSION;
    server->rate_disk->entry_count = MWS_MAX_IP_ENTRIES;
    server->rate_disk->max_requests_per_sec = server->rate_shared->max_requests_per_sec;
    server->rate_disk->burst_capacity = server->rate_shared->burst_capacity;
    server->rate_disk->emergency_lockdown = server->rate_shared->emergency_lockdown;
    for (uint32_t i = 0; i < server->rate_shared->entry_count && i < MWS_MAX_IP_ENTRIES; i++) {
        IpRateEntry *src = &server->rate_shared->entries[i];
        if (!src->in_use)
            continue;
        PersistedIpEntry *dst = &server->rate_disk->entries[i];
        snprintf(dst->ip, sizeof(dst->ip), "%s", src->ip);
        dst->in_use = src->in_use;
        dst->is_banned = src->is_banned;
        dst->ban_until_epoch_sec = src->ban_until_epoch_sec;
        dst->total_requests = src->total_requests;
        dst->blocked_requests = src->blocked_requests;
    }
    pthread_mutex_unlock(&server->rate_shared->lock);
    return msync(server->rate_disk, sizeof(*server->rate_disk), MS_SYNC);
}

void mws_rate_limiter_detach(MwsCacheServer *server)
{
    if (server == NULL)
        return;
    if (server->rate_disk != NULL)
        munmap(server->rate_disk, sizeof(RateLimiterDiskState));
    if (server->rate_disk_fd >= 0)
        close(server->rate_disk_fd);
    if (server->rate_shared != NULL)
        munmap(server->rate_shared, sizeof(SharedRateLimiter));
    if (server->rate_shared_fd >= 0)
        close(server->rate_shared_fd);
    server->rate_disk = NULL;
    server->rate_shared = NULL;
    server->rate_disk_fd = -1;
    server->rate_shared_fd = -1;
}

void mws_cache_persistence_close(MwsCacheServer *server)
{
    if (server == NULL)
        return;
    if (server->cache_snapshot_map != NULL)
        munmap(server->cache_snapshot_map, server->cache_snapshot_size);
    if (server->cache_snapshot_fd >= 0)
        close(server->cache_snapshot_fd);
    server->cache_snapshot_map = NULL;
    server->cache_snapshot_fd = -1;
    server->cache_snapshot_size = 0;
}
