#ifndef MINI_WEB_SERVER_COMMON_H
#define MINI_WEB_SERVER_COMMON_H

/*
 * Shared definitions for the Mini Web Request Server.
 *
 * This header is for the Linux user-space server modules. xv6 kernel syscall
 * structures should be declared separately inside the xv6 source tree.
 */

#include <stdint.h>
#include <pthread.h>
#include <limits.h>

/* Named FIFO paths from the project architecture. */
#define MWS_CACHE_LOOKUP_FIFO "/tmp/cache_lookup"
#define MWS_CGI_REQUEST_FIFO  "/tmp/cgi_req_fifo"
#define MWS_CGI_LOG_FIFO      "/tmp/cgi_log_fifo"

/* POSIX shared-memory object name: shm_open() names start with '/'. */
#define MWS_RATE_LIMITER_SHM  "/mini_web_rate_limiter"

#define MWS_PROTOCOL_VERSION  1U
#define MWS_SHM_MAGIC         0x4D575352U /* "MWSR" */
#define MWS_DISK_MAGIC        0x4D575344U /* "MWSD" */

/* Fixed-size IPC field limits. */
#define MWS_METHOD_LEN        8
#define MWS_URI_LEN           1024
#define MWS_SCRIPT_PATH_LEN   256
#define MWS_QUERY_LEN         1024
#define MWS_CONTENT_TYPE_LEN  128
#define MWS_CGI_BODY_MAX      2048

/* IPv4 and IPv6 textual addresses, including the terminating '\0'. */
#define MWS_IP_LEN            46
#define MWS_MAX_IP_ENTRIES    1024

/* Token values are stored in thousandths: 1000 == one request token. */
#define MWS_TOKEN_SCALE       1000ULL
#define MWS_NORMAL_REQUEST_COST  MWS_TOKEN_SCALE
#define MWS_CGI_REQUEST_COST     (5ULL * MWS_TOKEN_SCALE)

/* Values carried in CacheResponseHeader.cache_status. */
typedef enum {
    MWS_CACHE_MISS = 0,
    MWS_CACHE_HIT  = 1
} MwsCacheStatus;

/* -------------------------- M1 -> M3: cache FIFO ------------------------- */

/* Write one complete CacheLookupRequest to /tmp/cache_lookup. */
typedef struct {
    uint64_t request_id;
    uint32_t client_fd_tag; /* Correlation tag only; not an FD usable by M3. */
    char method[MWS_METHOD_LEN];
    char uri[MWS_URI_LEN];
} CacheLookupRequest;

/* ------------------------- M3 -> M1: cache pipe -------------------------- */

/*
 * Pipe framing:
 *   1. Write/read one CacheResponseHeader.
 *   2. Read headers_len raw header bytes.
 *   3. Read body_len raw body bytes.
 *
 * On MWS_CACHE_MISS, headers_len and body_len should both be zero.
 */
typedef struct {
    uint64_t request_id;
    uint32_t cache_status; /* MwsCacheStatus */
    uint32_t http_status;  /* e.g. 200 */
    uint32_t headers_len;
    uint64_t body_len;
} CacheResponseHeader;

/* -------------------------- M1 -> M2: CGI FIFO --------------------------- */

/*
 * Write one complete CgiRequest to /tmp/cgi_req_fifo.
 * The body is included so POST-style CGI requests can be forwarded too.
 * body_len must be <= MWS_CGI_BODY_MAX. The complete struct is designed to
 * fit within Linux PIPE_BUF so concurrent FIFO writes remain atomic.
 */
typedef struct {
    uint64_t request_id;
    uint32_t client_fd_tag; /* Correlation tag only; M1 retains the client FD. */
    uint32_t body_len;
    char method[MWS_METHOD_LEN];
    char script_path[MWS_SCRIPT_PATH_LEN];
    char query_string[MWS_QUERY_LEN];
    char content_type[MWS_CONTENT_TYPE_LEN];
    char body[MWS_CGI_BODY_MAX];
} CgiRequest;

/* ------------------------- M2 -> M1: CGI pipe ---------------------------- */

/*
 * Pipe framing:
 *   1. Write/read one CgiResponseHeader.
 *   2. Read headers_len raw HTTP-header bytes.
 *   3. Read body_len raw stdout/body bytes.
 */
typedef struct {
    uint64_t request_id;
    int32_t exit_code;
    uint32_t http_status; /* e.g. 200, 500, or 504 */
    uint32_t headers_len;
    uint64_t body_len;
} CgiResponseHeader;

/* -------------------------- M2 -> M3: log FIFO --------------------------- */

/* Write one complete CgiLogMessage to /tmp/cgi_log_fifo. */
typedef struct {
    uint64_t request_id;
    uint64_t duration_ms;
    uint32_t http_status;
    int32_t exit_code;
    char script_uri[MWS_SCRIPT_PATH_LEN];
} CgiLogMessage;

/* ---------------- Shared-memory rate limiter / IP blacklist ------------- */

/*
 * Runtime entry. All fields are protected by SharedRateLimiter.lock.
 * *_mono_ns values use CLOCK_MONOTONIC and are runtime-only; do not restore
 * those timestamps directly after a reboot.
 */
typedef struct {
    char ip[MWS_IP_LEN];
    uint8_t in_use;
    uint8_t is_banned;
    uint8_t reserved_flags[2];

    uint64_t tokens_milli;
    uint64_t last_refill_mono_ns;
    uint64_t last_seen_mono_ns;
    uint64_t blocked_until_mono_ns;

    /* Wall-clock expiry allows an explicit ban to survive a restart. */
    uint64_t ban_until_epoch_sec; /* 0 means no automatic expiry. */

    uint64_t total_requests;
    uint64_t blocked_requests;
    uint64_t window_start_mono_ns;
    uint32_t window_requests;
    uint32_t reserved;
} IpRateEntry;

/*
 * Shared by M1, M2, and M3 through shm_open() + mmap().
 * Initialize lock exactly once with PTHREAD_PROCESS_SHARED before publishing
 * the shared-memory object to the other processes.
 */
typedef struct {
    uint32_t magic;              /* Must equal MWS_SHM_MAGIC. */
    uint32_t version;            /* Must equal MWS_PROTOCOL_VERSION. */
    uint32_t struct_size;
    uint32_t entry_count;

    uint32_t max_requests_per_sec;
    uint32_t burst_capacity;
    uint32_t emergency_lockdown; /* 0 = off, 1 = on. */
    uint32_t reserved;

    pthread_mutex_t lock;        /* Process-shared mutex. */
    IpRateEntry entries[MWS_MAX_IP_ENTRIES];
} SharedRateLimiter;

/*
 * Disk snapshot for the memory-mapped persistence file.
 * Deliberately excludes pthread_mutex_t and monotonic-clock timestamps:
 * pthread mutex bytes must never be persisted/restored, and monotonic times
 * are not meaningful across reboots.
 */
typedef struct {
    char ip[MWS_IP_LEN];
    uint8_t in_use;
    uint8_t is_banned;
    uint8_t reserved_flags[2];
    uint64_t ban_until_epoch_sec;
    uint64_t total_requests;
    uint64_t blocked_requests;
} PersistedIpEntry;

typedef struct {
    uint32_t magic;              /* Must equal MWS_DISK_MAGIC. */
    uint32_t version;
    uint32_t entry_count;
    uint32_t max_requests_per_sec;
    uint32_t burst_capacity;
    uint32_t emergency_lockdown;
    PersistedIpEntry entries[MWS_MAX_IP_ENTRIES];
} RateLimiterDiskState;


/* Ensure FIFO records can be written atomically on the target Linux system. */
#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L && defined(PIPE_BUF)
_Static_assert(sizeof(CacheLookupRequest) <= PIPE_BUF,
               "CacheLookupRequest must fit in PIPE_BUF");
_Static_assert(sizeof(CgiRequest) <= PIPE_BUF,
               "CgiRequest must fit in PIPE_BUF");
_Static_assert(sizeof(CgiLogMessage) <= PIPE_BUF,
               "CgiLogMessage must fit in PIPE_BUF");
#endif

#endif /* MINI_WEB_SERVER_COMMON_H */
