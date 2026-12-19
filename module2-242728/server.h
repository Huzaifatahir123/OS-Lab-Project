#ifndef MWS_CGI_SERVER_H
#define MWS_CGI_SERVER_H

#define _POSIX_C_SOURCE 200809L
#include "../common.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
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
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#define MWS_CGI_QUEUE_CAPACITY 64
#define MWS_CGI_MAX_MONITORS 16
#define MWS_CGI_MONITOR_STACK (256U * 1024U)
#define MWS_CGI_TIMEOUT_SECONDS 5
#define MWS_CGI_TIMEOUT_GRACE_MS 6000
#define MWS_CGI_OUTPUT_MAX (8U * 1024U * 1024U)
#define MWS_CGI_HEADER_MAX (32U * 1024U)
#define MWS_CGI_FIFO_POLL_MS 250

typedef struct {
    CgiRequest items[MWS_CGI_QUEUE_CAPACITY];
    size_t head;
    size_t count;
    int stopping;
    pthread_mutex_t mutex;
    pthread_cond_t not_empty;
    pthread_cond_t not_full;
} CgiRequestQueue;

typedef struct {
    pid_t pid;
    uint64_t request_id;
    int active;
    char method[MWS_METHOD_LEN];
    char script_path[MWS_SCRIPT_PATH_LEN];
    char query_string[MWS_QUERY_LEN];
    char content_type[MWS_CONTENT_TYPE_LEN];
    uint32_t body_len;
} CgiEnvironmentRecord;

typedef struct {
    char document_root[PATH_MAX];
    int monitor_count;
    int prefork_mode;
    int prefork_worker_mode; /* Set only in a long-lived pre-fork worker process. */
    int prefork_worker_count;
    int prefork_worker_read_fds[MWS_CGI_MAX_MONITORS];
    int prefork_worker_write_fds[MWS_CGI_MAX_MONITORS];
    pid_t prefork_worker_pids[MWS_CGI_MAX_MONITORS];
    int fifo_fd;
    int response_fd;
    pthread_t dispatcher_thread;
    pthread_t monitor_threads[MWS_CGI_MAX_MONITORS];
    int monitors_created;
    CgiRequestQueue queue;
    sem_t max_cgi_procs;
    pthread_mutex_t env_mtx;
    CgiEnvironmentRecord env_table[MWS_CGI_MAX_MONITORS];
    pthread_mutex_t response_pipe_mtx;
    atomic_uint_fast64_t completed;
    atomic_uint_fast64_t timed_out;
    atomic_uint_fast64_t failed;
} CgiServer;

extern volatile sig_atomic_t mws_cgi_stop_requested;
extern volatile sig_atomic_t mws_cgi_child_signal_seen;

int cgi_queue_init(CgiRequestQueue *queue);
int cgi_queue_push(CgiRequestQueue *queue, const CgiRequest *request);
int cgi_queue_pop(CgiRequestQueue *queue, CgiRequest *request);
void cgi_queue_stop(CgiRequestQueue *queue);
void cgi_queue_destroy(CgiRequestQueue *queue);

void *cgi_dispatcher_thread(void *argument);
void *cgi_monitor_thread(void *argument);
int cgi_execute_request(CgiServer *server, int monitor_index,
                        const CgiRequest *request);
int cgi_start_prefork_workers(CgiServer *server);
void cgi_stop_prefork_workers(CgiServer *server);

#endif
