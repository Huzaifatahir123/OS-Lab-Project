#include "server.h"
#include "../integration/live.h"

#include <poll.h>

void *cgi_dispatcher_thread(void *argument)
{
    CgiServer *server = (CgiServer *)argument;
    unsigned char pending[sizeof(CgiRequest) * 8U];
    size_t used = 0;

    while (!mws_cgi_stop_requested) {
        struct pollfd pfd = { .fd = server->fifo_fd, .events = POLLIN };
        int ready = poll(&pfd, 1, MWS_CGI_FIFO_POLL_MS);
        if (ready == -1) {
            if (errno == EINTR)
                continue;
            perror("poll CGI FIFO");
            break;
        }
        if (ready == 0)
            continue;
        if (!(pfd.revents & POLLIN))
            continue;

        if (used == sizeof(pending)) {
            fprintf(stderr, "CGI FIFO accumulator overflow; dropping buffered data.\n");
            used = 0;
        }
        ssize_t amount = read(server->fifo_fd, pending + used, sizeof(pending) - used);
        if (amount < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
                continue;
            perror("read CGI FIFO");
            break;
        }
        if (amount == 0)
            continue;
        used += (size_t)amount;

        while (used >= sizeof(CgiRequest)) {
            CgiRequest request;
            memcpy(&request, pending, sizeof(request));
            memmove(pending, pending + sizeof(request), used - sizeof(request));
            used -= sizeof(request);

            if (request.body_len > MWS_CGI_BODY_MAX) {
                fprintf(stderr, "Rejected CGI request %llu: body length too large.\n",
                        (unsigned long long)request.request_id);
                continue;
            }
            request.method[MWS_METHOD_LEN - 1] = '\0';
            request.script_path[MWS_SCRIPT_PATH_LEN - 1] = '\0';
            request.query_string[MWS_QUERY_LEN - 1] = '\0';
            request.content_type[MWS_CONTENT_TYPE_LEN - 1] = '\0';
            if (live ? live->warm : server->prefork_mode) {
                if (server->prefork_worker_count <= 0) {
                    fprintf(stderr, "No pre-forked CGI workers are available.\n");
                    continue;
                }
                static unsigned int next_worker = 0;
                int worker = (int)(next_worker++ % (unsigned int)server->prefork_worker_count);
                int fd = server->prefork_worker_write_fds[worker];
                const unsigned char *record = (const unsigned char *)&request;
                size_t sent = 0;
                while (sent < sizeof(request)) {
                    ssize_t written = write(fd, record + sent, sizeof(request) - sent);
                    if (written < 0) {
                        if (errno == EINTR)
                            continue;
                        perror("send request to pre-forked CGI worker");
                        break;
                    }
                    sent += (size_t)written;
                }
            } else if (cgi_queue_push(&server->queue, &request) == -1 && errno != ECANCELED) {
                perror("enqueue CGI request");
            }
        }
    }

    cgi_queue_stop(&server->queue);
    return NULL;
}
