#include "cache.h"
#include "../integration/live.h"

#include <arpa/inet.h>

static int write_archive_record(int fd, const MwsArchiveRecord *record)
{
    const unsigned char *data = (const unsigned char *)record;
    size_t written_total = 0;
    while (written_total < sizeof(*record)) {
        ssize_t n = write(fd, data + written_total, sizeof(*record) - written_total);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (n == 0) {
            errno = EPIPE;
            return -1;
        }
        written_total += (size_t)n;
    }
    return 0;
}

int mws_cache_archive_stats(MwsCacheServer *server)
{
    if (server == NULL || server->archive_pipe_fd < 0)
        return 0;

    MwsArchiveRecord record;
    memset(&record, 0, sizeof(record));
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    record.timestamp_epoch_ms = (uint64_t)now.tv_sec * 1000ULL +
                                (uint64_t)now.tv_nsec / 1000000ULL;

    if (sem_wait(&server->stats_sem) == -1)
        return -1;
    record.stats = server->stats;
    sem_post(&server->stats_sem);

    pthread_rwlock_rdlock(&server->cache_mtx);
    record.cache_bytes = server->current_cache_bytes;
    pthread_rwlock_unlock(&server->cache_mtx);

    return write_archive_record(server->archive_pipe_fd, &record);
}

static int write_all(int fd, const void *buffer, size_t length)
{
    const unsigned char *data = (const unsigned char *)buffer;
    size_t done = 0;
    while (done < length) {
        ssize_t n = write(fd, data + done, length - done);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (n == 0) {
            errno = EPIPE;
            return -1;
        }
        done += (size_t)n;
    }
    return 0;
}

static const char *mime_type(const char *path)
{
    const char *ext = strrchr(path, '.');
    if (ext == NULL) return "application/octet-stream";
    if (!strcasecmp(ext, ".html") || !strcasecmp(ext, ".htm")) return "text/html; charset=utf-8";
    if (!strcasecmp(ext, ".css")) return "text/css";
    if (!strcasecmp(ext, ".js")) return "application/javascript";
    if (!strcasecmp(ext, ".json")) return "application/json";
    if (!strcasecmp(ext, ".txt")) return "text/plain; charset=utf-8";
    if (!strcasecmp(ext, ".png")) return "image/png";
    if (!strcasecmp(ext, ".jpg") || !strcasecmp(ext, ".jpeg")) return "image/jpeg";
    if (!strcasecmp(ext, ".gif")) return "image/gif";
    if (!strcasecmp(ext, ".svg")) return "image/svg+xml";
    return "application/octet-stream";
}

static int path_inside_root(const char *root, const char *path)
{
    size_t n = strlen(root);
    return strncmp(root, path, n) == 0 && (path[n] == '/' || path[n] == '\0');
}

static int load_static_file(MwsCacheServer *server, const char *uri,
                            char **headers, uint32_t *headers_len,
                            unsigned char **body, uint64_t *body_len)
{
    char relative[PATH_MAX];
    if (strcmp(uri, "/") == 0)
        snprintf(relative, sizeof(relative), "index.html");
    else {
        if (uri[0] != '/' || strstr(uri, "..") != NULL) {
            errno = EACCES;
            return -1;
        }
        if (strlen(uri + 1) >= sizeof(relative)) {
            errno = ENAMETOOLONG;
            return -1;
        }
        snprintf(relative, sizeof(relative), "%s", uri + 1);
    }

    char candidate[PATH_MAX], resolved[PATH_MAX];
    int n = snprintf(candidate, sizeof(candidate), "%s/%s", server->document_root, relative);
    if (n < 0 || (size_t)n >= sizeof(candidate)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    if (realpath(candidate, resolved) == NULL)
        return -1;
    if (!path_inside_root(server->document_root, resolved)) {
        errno = EACCES;
        return -1;
    }

    int fd = open(resolved, O_RDONLY | O_CLOEXEC);
    if (fd == -1)
        return -1;
    struct stat st;
    if (fstat(fd, &st) == -1 || !S_ISREG(st.st_mode) || st.st_size < 0 ||
        (uint64_t)st.st_size > MWS_CACHE_MAX_OBJECT) {
        close(fd);
        errno = EFBIG;
        return -1;
    }

    size_t length = (size_t)st.st_size;
    unsigned char *data = length ? malloc(length) : NULL;
    if (length && data == NULL) {
        close(fd);
        return -1;
    }
    size_t received = 0;
    while (received < length) {
        ssize_t r = read(fd, data + received, length - received);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            free(data);
            close(fd);
            return -1;
        }
        if (r == 0)
            break;
        received += (size_t)r;
    }
    close(fd);
    if (received != length) {
        free(data);
        errno = EIO;
        return -1;
    }

    char header_buffer[512];
    n = snprintf(header_buffer, sizeof(header_buffer),
                 "Content-Type: %s\r\nContent-Length: %zu\r\n",
                 mime_type(resolved), length);
    if (n < 0 || (size_t)n >= sizeof(header_buffer)) {
        free(data);
        errno = EOVERFLOW;
        return -1;
    }
    char *header_copy = malloc((size_t)n + 1U);
    if (header_copy == NULL) {
        free(data);
        return -1;
    }
    memcpy(header_copy, header_buffer, (size_t)n + 1U);
    *headers = header_copy;
    *headers_len = (uint32_t)n;
    *body = data;
    *body_len = length;
    return 0;
}

static int send_cache_response(MwsCacheServer *server,
                               const CacheResponseHeader *header,
                               const char *headers, const unsigned char *body)
{
    if (server->response_pipe_fd < 0)
        return 0;
    pthread_mutex_lock(&server->response_pipe_mtx);
    int result = write_all(server->response_pipe_fd, header, sizeof(*header));
    if (result == 0 && header->headers_len)
        result = write_all(server->response_pipe_fd, headers, header->headers_len);
    if (result == 0 && header->body_len)
        result = write_all(server->response_pipe_fd, body, (size_t)header->body_len);
    pthread_mutex_unlock(&server->response_pipe_mtx);
    return result;
}

static void count_lookup(MwsCacheServer *server, int hit)
{
    if (sem_wait(&server->stats_sem) == -1)
        return;
    server->stats.lookups++;
    if (hit)
        server->stats.hits++;
    else
        server->stats.misses++;
    sem_post(&server->stats_sem);
}

static void process_lookup(MwsCacheServer *server, const CacheLookupRequest *request)
{
    CacheResponseHeader response;
    memset(&response, 0, sizeof(response));
    response.request_id = request->request_id;
    response.cache_status = MWS_CACHE_MISS;

    if (strncmp(request->method, "GET", MWS_METHOD_LEN) != 0) {
        count_lookup(server, 0);
        (void)send_cache_response(server, &response, NULL, NULL);
        return;
    }

    char *headers = NULL;
    uint32_t headers_len = 0;
    unsigned char *body = NULL;
    uint64_t body_len = 0;
    int found = mws_cache_get(server, request->uri, &headers,
                              &headers_len, &body, &body_len);
    if (found == 1) {
        response.cache_status = MWS_CACHE_HIT;
        response.http_status = 200;
        response.headers_len = headers_len;
        response.body_len = body_len;
        count_lookup(server, 1);
        if (send_cache_response(server, &response, headers, body) == -1)
            perror("write cache hit response pipe");
        free(headers);
        free(body);
        return;
    }

    count_lookup(server, 0);
    /* On MISS M1 serves the file normally. M3 warms the cache for the next GET. */
    if (load_static_file(server, request->uri, &headers, &headers_len,
                         &body, &body_len) == 0) {
        (void)mws_cache_insert(server, request->uri, headers, headers_len, body, body_len);
        free(headers);
        free(body);
    }
    if (send_cache_response(server, &response, NULL, NULL) == -1)
        perror("write cache miss response pipe");
}

void *mws_cache_lookup_thread(void *argument)
{
    MwsCacheServer *server = (MwsCacheServer *)argument;
    unsigned char pending[sizeof(CacheLookupRequest) * 16U];
    size_t used = 0;

    while (!mws_cache_stop_requested) {
        struct pollfd pfd = { .fd = server->lookup_fifo_fd, .events = POLLIN };
        int ready = poll(&pfd, 1, MWS_CACHE_FIFO_POLL_MS);
        if (ready < 0) {
            if (errno == EINTR)
                continue;
            perror("poll cache lookup FIFO");
            break;
        }
        if (ready == 0 || !(pfd.revents & POLLIN))
            continue;
        if (used == sizeof(pending))
            used = 0;
        ssize_t n = read(server->lookup_fifo_fd, pending + used, sizeof(pending) - used);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
                continue;
            perror("read cache lookup FIFO");
            break;
        }
        if (n == 0)
            continue;
        used += (size_t)n;
        while (used >= sizeof(CacheLookupRequest)) {
            CacheLookupRequest request;
            memcpy(&request, pending, sizeof(request));
            memmove(pending, pending + sizeof(request), used - sizeof(request));
            used -= sizeof(request);
            request.method[MWS_METHOD_LEN - 1] = '\0';
            request.uri[MWS_URI_LEN - 1] = '\0';
            process_lookup(server, &request);
        }
    }
    return NULL;
}

static void update_cgi_stats(MwsCacheServer *server, const CgiLogMessage *message)
{
    if (sem_wait(&server->stats_sem) == -1)
        return;
    server->stats.cgi_requests++;
    server->stats.cgi_duration_total_ms += message->duration_ms;
    if (message->http_status >= 200 && message->http_status < 400)
        server->stats.cgi_successes++;
    else if (message->http_status == 504)
        server->stats.cgi_timeouts++;
    else
        server->stats.cgi_failures++;
    sem_post(&server->stats_sem);
}

static void drain_cgi_log_fifo(MwsCacheServer *server)
{
    static unsigned char pending[sizeof(CgiLogMessage) * 16U];
    static size_t used = 0;
    if (used == sizeof(pending))
        used = 0;
    ssize_t n = read(server->cgi_log_fifo_fd, pending + used, sizeof(pending) - used);
    if (n <= 0)
        return;
    used += (size_t)n;
    while (used >= sizeof(CgiLogMessage)) {
        CgiLogMessage message;
        memcpy(&message, pending, sizeof(message));
        memmove(pending, pending + sizeof(message), used - sizeof(message));
        used -= sizeof(message);
        update_cgi_stats(server, &message);
    }
}

void *mws_cache_maintenance_thread(void *argument)
{
    MwsCacheServer *server = (MwsCacheServer *)argument;
    uint64_t last_report = mws_cache_now_ns();
    while (!mws_cache_stop_requested) {
        struct pollfd pfd = { .fd = server->cgi_log_fifo_fd, .events = POLLIN };
        int ready = poll(&pfd, 1, MWS_CACHE_FIFO_POLL_MS);
        if (ready > 0 && (pfd.revents & POLLIN))
            drain_cgi_log_fifo(server);
        else if (ready < 0 && errno != EINTR)
            perror("poll CGI log FIFO");

        if(live) {
            pthread_rwlock_wrlock(&server->cache_mtx);
            server->eviction_policy=live->lfu ? MWS_EVICT_LFU : MWS_EVICT_LRU;
            live->applied=server->eviction_policy==MWS_EVICT_LFU;
            live->bytes=server->current_cache_bytes;
            pthread_rwlock_unlock(&server->cache_mtx);
            if(sem_wait(&server->stats_sem)==0) {
                live->hits=server->stats.hits;
                live->misses=server->stats.misses;
                live->logs=server->stats.cgi_requests;
                live->evictions=server->stats.evictions;
                sem_post(&server->stats_sem);
            }
            if(atomic_exchange(&live->flush,0)) mws_cache_flush_requested=1;
        }
        mws_cache_evict_if_needed(server);

        uint64_t now = mws_cache_now_ns();
        if (now - last_report >= (uint64_t)MWS_CACHE_STATS_INTERVAL_MS * 1000000ULL) {
            MwsCacheStats snapshot;
            memset(&snapshot, 0, sizeof(snapshot));
            if (sem_wait(&server->stats_sem) == 0) {
                snapshot = server->stats;
                sem_post(&server->stats_sem);
            }
            pthread_rwlock_rdlock(&server->cache_mtx);
            size_t bytes = server->current_cache_bytes;
            pthread_rwlock_unlock(&server->cache_mtx);
            printf("[M3 stats] lookups=%llu hits=%llu misses=%llu evictions=%llu "
                   "cache_bytes=%zu CGI=%llu success=%llu failures=%llu timeouts=%llu\n",
                   (unsigned long long)snapshot.lookups,
                   (unsigned long long)snapshot.hits,
                   (unsigned long long)snapshot.misses,
                   (unsigned long long)snapshot.evictions,
                   bytes,
                   (unsigned long long)snapshot.cgi_requests,
                   (unsigned long long)snapshot.cgi_successes,
                   (unsigned long long)snapshot.cgi_failures,
                   (unsigned long long)snapshot.cgi_timeouts);
            fflush(stdout);
            if (mws_cache_archive_stats(server) == -1 && errno != EPIPE)
                perror("send statistics to log archiver");
            last_report = now;
        }

        if (mws_cache_flush_requested) {
            mws_cache_flush_requested = 0;
            if (mws_cache_persistence_flush(server) == -1)
                perror("flush cache snapshot");
            if (mws_rate_limiter_persist(server) == -1)
                perror("persist rate limiter state");
            if (mws_cache_archive_stats(server) == -1 && errno != EPIPE)
                perror("archive statistics before reset");
            if (sem_wait(&server->stats_sem) == 0) {
                memset(&server->stats, 0, sizeof(server->stats));
                sem_post(&server->stats_sem);
            }
            printf("SIGUSR1: cache and rate-limit state flushed; live counters reset.\n");
            fflush(stdout);
        }
    }

    (void)mws_cache_persistence_flush(server);
    (void)mws_rate_limiter_persist(server);
    (void)mws_cache_archive_stats(server);
    return NULL;
}
