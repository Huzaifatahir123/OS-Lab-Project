#include "server.h"

void *worker_thread(void *argument)
{
    Server *server = (Server *)argument;
    HttpRequest request;

    for (;;) {
        int result = queue_pop(&server->queue, &request);
        if (result == 0)
            break;
        if (result < 0)
            continue;

        (void)http_handle_request(server, &request);
        shutdown(request.client_fd, SHUT_RDWR);
        close(request.client_fd);
        atomic_fetch_sub(&server->active_connections, 1);
    }
    return NULL;
}

