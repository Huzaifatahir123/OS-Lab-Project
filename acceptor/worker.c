#include "server.h"

void *worker_thread(void *argument)
{
    WorkerContext *context = (WorkerContext *)argument;
    Server *server = context->server;
    const int worker_index = context->worker_index;
    HttpRequest request;

    for (;;) {
        int result = queue_pop(&server->queue, &request);
        if (result == 0)
            break;
        if (result < 0)
            continue;

        /* Do not count the dashboard's own metrics poll as application workload. */
        const int is_metrics_request = strcmp(request.path, "/api/metrics") == 0;
        if (!is_metrics_request)
            atomic_store(&server->worker_busy[worker_index], 1);

        (void)http_handle_request(server, &request);

        if (!is_metrics_request) {
            const uint64_t finished_at_ns = mws_monotonic_ns();
            if (request.accepted_at_ns > 0 && finished_at_ns >= request.accepted_at_ns) {
                atomic_fetch_add(&server->total_latency_ns,
                                 finished_at_ns - request.accepted_at_ns);
            }
            atomic_fetch_add(&server->completed_requests, 1);
            atomic_store(&server->worker_busy[worker_index], 0);
        }

        shutdown(request.client_fd, SHUT_RDWR);
        close(request.client_fd);
        atomic_fetch_sub(&server->active_connections, 1);
    }
    return NULL;
}
