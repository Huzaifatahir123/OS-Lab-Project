#ifndef MWS_SERVER_H
#define MWS_SERVER_H

#define _POSIX_C_SOURCE 200809L

#include "../common.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <semaphore.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define MWS_QUEUE_CAPACITY 128
#define MWS_MAX_WORKERS 32
#define MWS_HTTP_HEADER_MAX 8192
#define MWS_HTTP_BODY_MAX MWS_CGI_BODY_MAX
#define MWS_RESPONSE_HEADER_MAX (32U * 1024U)
#define MWS_RESPONSE_BODY_MAX (32ULL * 1024ULL * 1024ULL)
#define MWS_IPC_TIMEOUT_MS 5000

#define MWS_DEFAULT_PORT 8080
#define MWS_DEFAULT_WORKERS 4
#define MWS_DEFAULT_ROOT "www"

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

typedef enum {
    MWS_SCHED_FIFO = 0,
    MWS_SCHED_SRPT = 1
} MwsSchedulingPolicy;

static inline uint64_t mws_monotonic_ns(void)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
        return 0;
    return (uint64_t)now.tv_sec * 1000000000ULL + (uint64_t)now.tv_nsec;
}

typedef struct {
    int client_fd;
    uint64_t request_id;
    char client_ip[MWS_IP_LEN];
    char method[MWS_METHOD_LEN];
    char path[MWS_URI_LEN];
    char query[MWS_QUERY_LEN];
    char http_version[16];
    char content_type[MWS_CONTENT_TYPE_LEN];
    size_t body_len;
    char body[MWS_HTTP_BODY_MAX];
    uint64_t estimated_bytes;
    uint64_t accepted_at_ns;
} HttpRequest;

typedef struct {
    HttpRequest items[MWS_QUEUE_CAPACITY];
    size_t head;
    size_t count;
    size_t capacity;
    MwsSchedulingPolicy policy;
    int stopping;
    sem_t empty_slots;
    sem_t filled_slots;
    pthread_mutex_t queue_mtx;
} RequestQueue;

typedef struct {
    int port;
    int worker_count;
    char document_root[PATH_MAX];
    MwsSchedulingPolicy policy;
} ServerConfig;

typedef struct Server Server;

typedef struct {
    Server *server;
    int worker_index;
} WorkerContext;

struct Server {
    ServerConfig config;
    int listen_fd;
    int signal_pipe[2];
    sem_t acceptor_done;
    RequestQueue queue;
    pthread_t workers[MWS_MAX_WORKERS];
    WorkerContext worker_contexts[MWS_MAX_WORKERS];
    atomic_int worker_busy[MWS_MAX_WORKERS];
    int workers_started;
    atomic_uint_fast64_t next_request_id;
    atomic_uint_fast64_t total_requests;
    atomic_uint_fast64_t completed_requests;
    atomic_uint_fast64_t total_latency_ns;
    atomic_int active_connections;
    struct timespec started_at;
    SharedRateLimiter *rate_limiter;
    int rate_limiter_fd;
};

/* queue.c */
int queue_init(RequestQueue *queue, size_t capacity, MwsSchedulingPolicy policy);
int queue_push(RequestQueue *queue, const HttpRequest *request);
int queue_pop(RequestQueue *queue, HttpRequest *request);
void queue_stop(RequestQueue *queue);
void queue_destroy(RequestQueue *queue);
size_t queue_size(RequestQueue *queue);

/* http.c */
int http_read_request(int client_fd, HttpRequest *request);
void http_send_error(int client_fd, int status, const char *reason, const char *message);
int http_send_all(int fd, const void *buffer, size_t length);
int http_handle_request(Server *server, HttpRequest *request);
uint64_t http_estimate_size(const char *root, const HttpRequest *request);

/* rate_limiter.c */
int rate_limiter_open(SharedRateLimiter **shared, int *shared_fd);
int rate_limiter_is_blocked(SharedRateLimiter *shared, const char *ip);
void rate_limiter_close(SharedRateLimiter *shared, int shared_fd);

/* ipc.c */
void ipc_init_from_environment(void);
void ipc_close(void);
int ipc_try_cache(const HttpRequest *request, int client_fd);
int ipc_run_cgi(const HttpRequest *request, int client_fd);

/* acceptor.c / worker.c / watchdog.c */
int run_listener(const ServerConfig *config);
void *worker_thread(void *argument);
int watchdog_run(const char *program_path, const ServerConfig *config);

#endif
