#ifndef MWS_CACHE_SERVER_H
#define MWS_CACHE_SERVER_H

#define _POSIX_C_SOURCE 200809L
#include "../common.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#define MWS_CACHE_BUCKETS 257U
#define MWS_CACHE_DEFAULT_MB 8U
#define MWS_CACHE_MAX_OBJECT (16U * 1024U * 1024U)
#define MWS_CACHE_FIFO_POLL_MS 250
#define MWS_CACHE_STATS_INTERVAL_MS 5000
#define MWS_CACHE_SNAPSHOT_MAGIC 0x4D574343U /* MWCC */
#define MWS_CACHE_SNAPSHOT_VERSION 1U
#define MWS_CACHE_DEFAULT_SNAPSHOT "cache/cache_snapshot.bin"
#define MWS_RATE_DEFAULT_SNAPSHOT "cache/rate_limiter_state.bin"

typedef enum {
    MWS_EVICT_LRU = 0,
    MWS_EVICT_LFU = 1
} MwsEvictionPolicy;

typedef struct MwsCacheEntry {
    char uri[MWS_URI_LEN];
    char *headers;
    uint32_t headers_len;
    unsigned char *body;
    uint64_t body_len;
    uint64_t frequency;
    uint64_t last_access_ns;
    struct MwsCacheEntry *next;
} MwsCacheEntry;

typedef struct {
    uint64_t lookups;
    uint64_t hits;
    uint64_t misses;
    uint64_t evictions;
    uint64_t cgi_requests;
    uint64_t cgi_successes;
    uint64_t cgi_failures;
    uint64_t cgi_timeouts;
    uint64_t cgi_duration_total_ms;
} MwsCacheStats;

typedef struct {
    uint64_t timestamp_epoch_ms;
    size_t cache_bytes;
    MwsCacheStats stats;
} MwsArchiveRecord;

typedef struct {
    char document_root[PATH_MAX];
    char archive_log_path[PATH_MAX];
    char snapshot_path[PATH_MAX];
    char rate_snapshot_path[PATH_MAX];
    size_t max_cache_bytes;
    size_t current_cache_bytes;
    MwsEvictionPolicy eviction_policy;

    int lookup_fifo_fd;
    int cgi_log_fifo_fd;
    int response_pipe_fd;
    int archive_pipe_fd;
    pid_t archiver_pid;

    pthread_t lookup_thread;
    pthread_t maintenance_thread;
    pthread_rwlock_t cache_mtx;
    MwsCacheEntry *buckets[MWS_CACHE_BUCKETS];

    sem_t stats_sem; /* Binary semaphore guarding MwsCacheStats. */
    MwsCacheStats stats;
    pthread_mutex_t response_pipe_mtx;

    SharedRateLimiter *rate_shared;
    int rate_shared_fd;
    RateLimiterDiskState *rate_disk;
    int rate_disk_fd;

    void *cache_snapshot_map;
    size_t cache_snapshot_size;
    int cache_snapshot_fd;

    atomic_int stopping;
} MwsCacheServer;

extern volatile sig_atomic_t mws_cache_stop_requested;
extern volatile sig_atomic_t mws_cache_flush_requested;

uint64_t mws_cache_now_ns(void);
unsigned long mws_cache_hash(const char *text);
int mws_cache_get(MwsCacheServer *server, const char *uri,
                  char **headers, uint32_t *headers_len,
                  unsigned char **body, uint64_t *body_len);
int mws_cache_insert(MwsCacheServer *server, const char *uri,
                     const char *headers, uint32_t headers_len,
                     const unsigned char *body, uint64_t body_len);
void mws_cache_evict_if_needed(MwsCacheServer *server);
void mws_cache_clear(MwsCacheServer *server);
void *mws_cache_lookup_thread(void *argument);
void *mws_cache_maintenance_thread(void *argument);
int mws_cache_archive_stats(MwsCacheServer *server);
int mws_cache_persistence_open(MwsCacheServer *server);
int mws_cache_persistence_load(MwsCacheServer *server);
int mws_cache_persistence_flush(MwsCacheServer *server);
void mws_cache_persistence_close(MwsCacheServer *server);
int mws_rate_limiter_attach(MwsCacheServer *server);
int mws_rate_limiter_persist(MwsCacheServer *server);
void mws_rate_limiter_detach(MwsCacheServer *server);
int mws_rate_limiter_consume(SharedRateLimiter *shared, const char *ip,
                             uint64_t token_cost_milli);

#endif
