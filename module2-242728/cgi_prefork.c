#include "server.h"

static int read_exact_record(int fd, CgiRequest *request)
{
    unsigned char *out = (unsigned char *)request;
    size_t received = 0;
    while (received < sizeof(*request)) {
        ssize_t n = read(fd, out + received, sizeof(*request) - received);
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

int cgi_start_prefork_workers(CgiServer *server)
{
    if (server == NULL || server->monitor_count < 1 ||
        server->monitor_count > MWS_CGI_MAX_MONITORS) {
        errno = EINVAL;
        return -1;
    }

    for (int i = 0; i < server->monitor_count; i++) {
        server->prefork_worker_read_fds[i] = -1;
        server->prefork_worker_write_fds[i] = -1;
        server->prefork_worker_pids[i] = -1;
        int descriptors[2];
        if (pipe(descriptors) == -1) {
            perror("pipe for CGI prefork worker");
            return -1;
        }
        server->prefork_worker_read_fds[i] = descriptors[0];
        server->prefork_worker_write_fds[i] = descriptors[1];
    }

    for (int worker = 0; worker < server->monitor_count; worker++) {
        pid_t pid = fork();
        if (pid == -1) {
            perror("fork CGI warm worker");
            cgi_stop_prefork_workers(server);
            return -1;
        }
        if (pid == 0) {
            for (int i = 0; i < server->monitor_count; i++) {
                close(server->prefork_worker_write_fds[i]);
                if (i != worker)
                    close(server->prefork_worker_read_fds[i]);
            }
            if (server->fifo_fd >= 0)
                close(server->fifo_fd);

            /* Parent controls worker lifetime; make SIGTERM terminate this worker. */
            signal(SIGINT, SIG_DFL);
            signal(SIGTERM, SIG_DFL);
            signal(SIGCHLD, SIG_DFL);

            /* Build only the fields used by cgi_execute_request(). Do not copy
             * opaque pthread objects from the parent into the worker process. */
            CgiServer local_server;
            memset(&local_server, 0, sizeof(local_server));
            snprintf(local_server.document_root, sizeof(local_server.document_root),
                     "%s", server->document_root);
            local_server.response_fd = server->response_fd;
            local_server.prefork_worker_mode = 1;
            local_server.prefork_worker_read_fds[worker] =
                server->prefork_worker_read_fds[worker];
            if (pthread_mutex_init(&local_server.env_mtx, NULL) != 0)
                _exit(1);
            if (pthread_mutex_init(&local_server.response_pipe_mtx, NULL) != 0)
                _exit(1);
            atomic_init(&local_server.completed, 0);
            atomic_init(&local_server.timed_out, 0);
            atomic_init(&local_server.failed, 0);

            for (;;) {
                CgiRequest request;
                int result = read_exact_record(local_server.prefork_worker_read_fds[worker], &request);
                if (result <= 0)
                    break;
                request.method[MWS_METHOD_LEN - 1] = '\0';
                request.script_path[MWS_SCRIPT_PATH_LEN - 1] = '\0';
                request.query_string[MWS_QUERY_LEN - 1] = '\0';
                request.content_type[MWS_CONTENT_TYPE_LEN - 1] = '\0';
                if (request.body_len > MWS_CGI_BODY_MAX)
                    continue;
                (void)cgi_execute_request(&local_server, worker, &request);
            }
            close(local_server.prefork_worker_read_fds[worker]);
            _exit(0);
        }

        server->prefork_worker_pids[worker] = pid;
        server->prefork_worker_count++;
    }

    /* The parent only writes to the warm workers' request pipes. */
    for (int i = 0; i < server->monitor_count; i++) {
        close(server->prefork_worker_read_fds[i]);
        server->prefork_worker_read_fds[i] = -1;
    }
    return 0;
}

void cgi_stop_prefork_workers(CgiServer *server)
{
    if (server == NULL)
        return;
    for (int i = 0; i < server->prefork_worker_count; i++) {
        if (server->prefork_worker_pids[i] > 0)
            kill(server->prefork_worker_pids[i], SIGTERM);
    }
    for (int i = 0; i < server->prefork_worker_count; i++) {
        if (server->prefork_worker_pids[i] > 0) {
            int status;
            while (waitpid(server->prefork_worker_pids[i], &status, 0) == -1 && errno == EINTR)
                ;
            server->prefork_worker_pids[i] = -1;
        }
    }
    for (int i = 0; i < server->monitor_count; i++) {
        if (server->prefork_worker_write_fds[i] >= 0) {
            close(server->prefork_worker_write_fds[i]);
            server->prefork_worker_write_fds[i] = -1;
        }
        if (server->prefork_worker_read_fds[i] >= 0) {
            close(server->prefork_worker_read_fds[i]);
            server->prefork_worker_read_fds[i] = -1;
        }
    }
    server->prefork_worker_count = 0;
}
