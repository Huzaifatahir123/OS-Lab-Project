#include "cache.h"

static int read_exact_record(int fd, MwsArchiveRecord *record)
{
    unsigned char *destination = (unsigned char *)record;
    size_t received = 0;
    while (received < sizeof(*record)) {
        ssize_t n = read(fd, destination + received, sizeof(*record) - received);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (n == 0) {
            if (received == 0)
                return 0;
            errno = EPIPE;
            return -1;
        }
        received += (size_t)n;
    }
    return 1;
}

static int append_record(int fd, const MwsArchiveRecord *record)
{
    time_t seconds = (time_t)(record->timestamp_epoch_ms / 1000ULL);
    struct tm local_time;
    char timestamp[40];
    if (localtime_r(&seconds, &local_time) == NULL ||
        strftime(timestamp, sizeof(timestamp), "%Y-%m-%d %H:%M:%S", &local_time) == 0) {
        snprintf(timestamp, sizeof(timestamp), "epoch-ms:%llu",
                 (unsigned long long)record->timestamp_epoch_ms);
    }

    char line[1024];
    int length = snprintf(line, sizeof(line),
        "%s cache_bytes=%zu lookups=%llu hits=%llu misses=%llu evictions=%llu "
        "cgi_requests=%llu cgi_successes=%llu cgi_failures=%llu cgi_timeouts=%llu "
        "cgi_duration_total_ms=%llu\n",
        timestamp, record->cache_bytes,
        (unsigned long long)record->stats.lookups,
        (unsigned long long)record->stats.hits,
        (unsigned long long)record->stats.misses,
        (unsigned long long)record->stats.evictions,
        (unsigned long long)record->stats.cgi_requests,
        (unsigned long long)record->stats.cgi_successes,
        (unsigned long long)record->stats.cgi_failures,
        (unsigned long long)record->stats.cgi_timeouts,
        (unsigned long long)record->stats.cgi_duration_total_ms);
    if (length < 0 || (size_t)length >= sizeof(line)) {
        errno = EMSGSIZE;
        return -1;
    }

    size_t sent = 0;
    while (sent < (size_t)length) {
        ssize_t n = write(fd, line + sent, (size_t)length - sent);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (n == 0) {
            errno = EIO;
            return -1;
        }
        sent += (size_t)n;
    }
    return fdatasync(fd);
}

int main(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : "cache/server_stats.log";
    int log_fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0660);
    if (log_fd == -1) {
        perror("open statistics archive");
        return 1;
    }

    for (;;) {
        MwsArchiveRecord record;
        int result = read_exact_record(STDIN_FILENO, &record);
        if (result == 0)
            break;
        if (result == -1) {
            perror("read statistics record");
            close(log_fd);
            return 1;
        }
        if (append_record(log_fd, &record) == -1) {
            perror("write statistics archive");
            close(log_fd);
            return 1;
        }
    }

    close(log_fd);
    return 0;
}
