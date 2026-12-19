#include "server.h"

#include <netinet/tcp.h>

static volatile sig_atomic_t listener_stopping = 0;
static int listener_wakeup_fd = -1;

static void listener_signal_handler(int signal_number)
{
    (void)signal_number;
    listener_stopping = 1;
    if (listener_wakeup_fd >= 0) {
        const unsigned char byte = 1;
        ssize_t written = write(listener_wakeup_fd, &byte, sizeof(byte));
        if (written == -1 && errno != EAGAIN && errno != EWOULDBLOCK)
            listener_stopping = 1;
    }
}

static int make_nonblocking(int fd)
{
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags == -1)
        return -1;
    return fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

static int setup_listener_socket(int port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd == -1)
        return -1;

    int yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    struct sockaddr_in address;
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    address.sin_port = htons((uint16_t)port);

    if (bind(fd, (struct sockaddr *)&address, sizeof(address)) == -1 ||
        listen(fd, 128) == -1 || make_nonblocking(fd) == -1) {
        int saved_errno = errno;
        close(fd);
        errno = saved_errno;
        return -1;
    }
    return fd;
}

static void set_client_timeouts(int client_fd)
{
    struct timeval timeout;
    timeout.tv_sec = 5;
    timeout.tv_usec = 0;
    setsockopt(client_fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    timeout.tv_sec = 15;
    setsockopt(client_fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
}

static void reject_bad_request(int client_fd, int parse_result)
{
    if (parse_result == -3)
        http_send_error(client_fd, 408, NULL, "Request timed out.\n");
    else if (parse_result == -4)
        http_send_error(client_fd, 413, NULL, "Request body is too large.\n");
    else if (parse_result == -2)
        http_send_error(client_fd, 413, NULL, "Request headers are too large.\n");
    else
        http_send_error(client_fd, 400, NULL, "Malformed HTTP request.\n");
}

static void *acceptor_thread(void *argument)
{
    Server *server = (Server *)argument;
    struct pollfd descriptors[2];
    descriptors[0].fd = server->listen_fd;
    descriptors[0].events = POLLIN;
    descriptors[1].fd = server->signal_pipe[0];
    descriptors[1].events = POLLIN;

    while (!listener_stopping) {
        int ready = poll(descriptors, 2, -1);
        if (ready == -1) {
            if (errno == EINTR)
                continue;
            perror("poll");
            break;
        }

        if (descriptors[1].revents & (POLLIN | POLLHUP | POLLERR))
            break;
        if (!(descriptors[0].revents & POLLIN))
            continue;

        for (;;) {
            struct sockaddr_in client_address;
            socklen_t address_length = sizeof(client_address);
            int client_fd = accept(server->listen_fd,
                                   (struct sockaddr *)&client_address,
                                   &address_length);
            if (client_fd == -1) {
                if (errno == EINTR)
                    continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK)
                    break;
                if (listener_stopping)
                    break;
                perror("accept");
                break;
            }

            set_client_timeouts(client_fd);
            atomic_fetch_add(&server->active_connections, 1);
            HttpRequest request;
            memset(&request, 0, sizeof(request));
            request.client_fd = client_fd;
            request.request_id = atomic_fetch_add(&server->next_request_id, 1) + 1;
            if (inet_ntop(AF_INET, &client_address.sin_addr,
                          request.client_ip, sizeof(request.client_ip)) == NULL)
                snprintf(request.client_ip, sizeof(request.client_ip), "unknown");

            /* Proposal requirement: check blacklist immediately after accept(). */
            if (rate_limiter_is_blocked(server->rate_limiter, request.client_ip)) {
                http_send_error(client_fd, 429, NULL,
                                "Request blocked by the server rate limiter.\n");
                close(client_fd);
                atomic_fetch_sub(&server->active_connections, 1);
                continue;
            }

            int parse_result = http_read_request(client_fd, &request);
            if (parse_result != 0) {
                reject_bad_request(client_fd, parse_result);
                close(client_fd);
                atomic_fetch_sub(&server->active_connections, 1);
                continue;
            }

            request.accepted_at_ns = mws_monotonic_ns();
            request.estimated_bytes = http_estimate_size(server->config.document_root, &request);
            if (queue_push(&server->queue, &request) == -1) {
                close(client_fd);
                atomic_fetch_sub(&server->active_connections, 1);
                if (listener_stopping)
                    break;
                continue;
            }
            /* Dashboard polling is excluded so its own heartbeat does not inflate traffic rate. */
            if (strcmp(request.path, "/api/metrics") != 0)
                atomic_fetch_add(&server->total_requests, 1);
        }
    }

    sem_post(&server->acceptor_done);
    return NULL;
}


static int configure_signals(Server *server)
{
    if (pipe(server->signal_pipe) == -1)
        return -1;
    make_nonblocking(server->signal_pipe[0]);
    make_nonblocking(server->signal_pipe[1]);
    fcntl(server->signal_pipe[0], F_SETFD, FD_CLOEXEC);
    fcntl(server->signal_pipe[1], F_SETFD, FD_CLOEXEC);

    listener_wakeup_fd = server->signal_pipe[1];
    listener_stopping = 0;

    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_handler = listener_signal_handler;
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGINT, &action, NULL) == -1 ||
        sigaction(SIGTERM, &action, NULL) == -1)
        return -1;

    signal(SIGPIPE, SIG_IGN);
    return 0;
}

int run_listener(const ServerConfig *config)
{
    if (config == NULL)
        return 1;

    Server server;
    memset(&server, 0, sizeof(server));
    server.listen_fd = -1;
    server.signal_pipe[0] = -1;
    server.signal_pipe[1] = -1;
    server.rate_limiter_fd = -1;
    server.config = *config;
    atomic_init(&server.next_request_id, 1000);
    atomic_init(&server.total_requests, 0);
    atomic_init(&server.completed_requests, 0);
    atomic_init(&server.total_latency_ns, 0);
    atomic_init(&server.active_connections, 0);
    for (int i = 0; i < MWS_MAX_WORKERS; i++)
        atomic_init(&server.worker_busy[i], 0);
    clock_gettime(CLOCK_MONOTONIC, &server.started_at);

    if (configure_signals(&server) == -1) {
        perror("signal setup");
        return 1;
    }

    server.listen_fd = setup_listener_socket(server.config.port);
    if (server.listen_fd == -1) {
        perror("listen socket");
        close(server.signal_pipe[0]);
        close(server.signal_pipe[1]);
        return 1;
    }

    if (rate_limiter_open(&server.rate_limiter, &server.rate_limiter_fd) == -1) {
        fprintf(stderr, "Warning: shared-memory rate limiter unavailable (%s); blacklist checks disabled.\n",
                strerror(errno));
    }

    ipc_init_from_environment();

    if (queue_init(&server.queue, MWS_QUEUE_CAPACITY, server.config.policy) == -1) {
        perror("queue_init");
        rate_limiter_close(server.rate_limiter, server.rate_limiter_fd);
        close(server.listen_fd);
        close(server.signal_pipe[0]);
        close(server.signal_pipe[1]);
        ipc_close();
        return 1;
    }

    if (sem_init(&server.acceptor_done, 0, 0) == -1) {
        perror("sem_init");
        queue_destroy(&server.queue);
        rate_limiter_close(server.rate_limiter, server.rate_limiter_fd);
        close(server.listen_fd);
        close(server.signal_pipe[0]);
        close(server.signal_pipe[1]);
        ipc_close();
        return 1;
    }

    int workers_created = 0;
    for (int i = 0; i < server.config.worker_count; i++) {
        server.worker_contexts[i].server = &server;
        server.worker_contexts[i].worker_index = i;
        int error = pthread_create(&server.workers[i], NULL, worker_thread,
                                   &server.worker_contexts[i]);
        if (error != 0) {
            fprintf(stderr, "Unable to create worker %d: %s\n", i, strerror(error));
            break;
        }
        workers_created++;
    }
    server.workers_started = workers_created;
    if (workers_created == 0) {
        fprintf(stderr, "No worker threads could be created.\n");
        queue_stop(&server.queue);
        sem_destroy(&server.acceptor_done);
        queue_destroy(&server.queue);
        rate_limiter_close(server.rate_limiter, server.rate_limiter_fd);
        close(server.listen_fd);
        close(server.signal_pipe[0]);
        close(server.signal_pipe[1]);
        ipc_close();
        return 1;
    }

    pthread_attr_t acceptor_attr;
    pthread_attr_init(&acceptor_attr);
    pthread_attr_setdetachstate(&acceptor_attr, PTHREAD_CREATE_DETACHED);
    pthread_t acceptor;
    int acceptor_error = pthread_create(&acceptor, &acceptor_attr, acceptor_thread, &server);
    pthread_attr_destroy(&acceptor_attr);
    if (acceptor_error != 0) {
        fprintf(stderr, "Unable to create acceptor thread: %s\n", strerror(acceptor_error));
        listener_stopping = 1;
        queue_stop(&server.queue);
        for (int i = 0; i < workers_created; i++)
            sem_post(&server.queue.filled_slots);
        for (int i = 0; i < workers_created; i++)
            pthread_join(server.workers[i], NULL);
        sem_destroy(&server.acceptor_done);
        queue_destroy(&server.queue);
        rate_limiter_close(server.rate_limiter, server.rate_limiter_fd);
        close(server.listen_fd);
        close(server.signal_pipe[0]);
        close(server.signal_pipe[1]);
        ipc_close();
        return 1;
    }

    printf("Mini Web Request Server listening on port %d\n", server.config.port);
    printf("Document root: %s\n", server.config.document_root);
    printf("Workers: %d | Scheduling: %s | Queue capacity: %d\n",
           workers_created,
           server.config.policy == MWS_SCHED_SRPT ? "SRPT" : "FIFO",
           MWS_QUEUE_CAPACITY);
    fflush(stdout);

    while (sem_wait(&server.acceptor_done) == -1 && errno == EINTR)
        ;

    close(server.listen_fd);
    queue_stop(&server.queue);
    for (int i = 0; i < workers_created; i++)
        sem_post(&server.queue.filled_slots);
    for (int i = 0; i < workers_created; i++)
        pthread_join(server.workers[i], NULL);

    printf("Server stopped. Active requests remaining: %d\n",
           atomic_load(&server.active_connections));

    sem_destroy(&server.acceptor_done);
    queue_destroy(&server.queue);
    rate_limiter_close(server.rate_limiter, server.rate_limiter_fd);
    ipc_close();
    close(server.signal_pipe[0]);
    close(server.signal_pipe[1]);
    listener_wakeup_fd = -1;
    return 0;
}
