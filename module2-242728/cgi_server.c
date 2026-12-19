#include "server.h"
#include "../integration/live.h"

#include <getopt.h>

volatile sig_atomic_t mws_cgi_stop_requested = 0;
volatile sig_atomic_t mws_cgi_child_signal_seen = 0;

static void stop_handler(int signal_number)
{
    (void)signal_number;
    mws_cgi_stop_requested = 1;
}

static void child_handler(int signal_number)
{
    (void)signal_number;
    /* Fork-on-demand monitor threads perform waitpid() for their CGI children. */
    mws_cgi_child_signal_seen = 1;
}

static int install_signal_handlers(void)
{
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    sigemptyset(&action.sa_mask);
    action.sa_handler = stop_handler;
    if (sigaction(SIGINT, &action, NULL) == -1 ||
        sigaction(SIGTERM, &action, NULL) == -1)
        return -1;

    memset(&action, 0, sizeof(action));
    sigemptyset(&action.sa_mask);
    action.sa_handler = child_handler;
    action.sa_flags = SA_RESTART | SA_NOCLDSTOP;
    if (sigaction(SIGCHLD, &action, NULL) == -1)
        return -1;

    signal(SIGPIPE, SIG_IGN);
    return 0;
}

static int parse_fd_environment(const char *name)
{
    const char *value = getenv(name);
    if (value == NULL || *value == '\0')
        return -1;
    char *end = NULL;
    errno = 0;
    long parsed = strtol(value, &end, 10);
    if (errno != 0 || end == value || *end != '\0' || parsed < 0 || parsed > INT_MAX)
        return -1;
    if (fcntl((int)parsed, F_GETFD) == -1)
        return -1;
    return (int)parsed;
}

static int ensure_fifo(const char *path)
{
    struct stat st;
    if (lstat(path, &st) == 0) {
        if (!S_ISFIFO(st.st_mode)) {
            fprintf(stderr, "Refusing to use %s: it exists but is not a FIFO.\n", path);
            errno = EINVAL;
            return -1;
        }
        return 0;
    }
    if (errno != ENOENT)
        return -1;
    if (mkfifo(path, 0660) == -1 && errno != EEXIST)
        return -1;
    if (lstat(path, &st) == -1 || !S_ISFIFO(st.st_mode)) {
        errno = EINVAL;
        return -1;
    }
    return 0;
}

static int parse_positive(const char *value, int min_value, int max_value, int *out)
{
    char *end = NULL;
    errno = 0;
    long number = strtol(value, &end, 10);
    if (errno != 0 || end == value || *end != '\0' ||
        number < min_value || number > max_value)
        return -1;
    *out = (int)number;
    return 0;
}

static void usage(const char *program)
{
    fprintf(stderr,
        "Usage: %s [--root directory] [--monitors 1..%d] "
        "[--mode fork-on-demand|prefork]\n"
        "M1 response pipe writer must be passed as MWS_CGI_OUT_FD.\n",
        program, MWS_CGI_MAX_MONITORS);
}

int main(int argc, char **argv)
{
    CgiServer server;
    memset(&server, 0, sizeof(server));
    server.fifo_fd = -1;
    server.response_fd = parse_fd_environment("MWS_CGI_OUT_FD");
    server.monitor_count = 4;
    snprintf(server.document_root, sizeof(server.document_root), "www");
    for (int i = 0; i < MWS_CGI_MAX_MONITORS; i++) {
        server.prefork_worker_read_fds[i] = -1;
        server.prefork_worker_write_fds[i] = -1;
        server.prefork_worker_pids[i] = -1;
    }

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--root") == 0 && i + 1 < argc) {
            const char *root = argv[++i];
            if (strlen(root) >= sizeof(server.document_root)) {
                usage(argv[0]);
                return 2;
            }
            snprintf(server.document_root, sizeof(server.document_root), "%s", root);
        } else if (strcmp(argv[i], "--monitors") == 0 && i + 1 < argc) {
            if (parse_positive(argv[++i], 1, MWS_CGI_MAX_MONITORS,
                               &server.monitor_count) == -1) {
                usage(argv[0]);
                return 2;
            }
        } else if (strcmp(argv[i], "--mode") == 0 && i + 1 < argc) {
            const char *mode = argv[++i];
            if (strcmp(mode, "fork-on-demand") == 0)
                server.prefork_mode = 0;
            else if (strcmp(mode, "prefork") == 0)
                server.prefork_mode = 1;
            else {
                usage(argv[0]);
                return 2;
            }
        } else {
            usage(argv[0]);
            return 2;
        }
    }

    char resolved_root[PATH_MAX];
    if (realpath(server.document_root, resolved_root) == NULL) {
        perror("realpath document root");
        return 1;
    }
    snprintf(server.document_root, sizeof(server.document_root), "%s", resolved_root);

    if (install_signal_handlers() == -1) {
        perror("sigaction");
        return 1;
    }
    if (ensure_fifo(MWS_CGI_REQUEST_FIFO) == -1) {
        perror("create CGI request FIFO");
        return 1;
    }

    server.fifo_fd = open(MWS_CGI_REQUEST_FIFO, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (server.fifo_fd == -1) {
        perror("open CGI request FIFO");
        return 1;
    }
    if (server.response_fd < 0)
        fprintf(stderr, "Warning: MWS_CGI_OUT_FD is not set; CGI responses cannot be returned to M1.\n");

    if (cgi_queue_init(&server.queue) == -1) {
        perror("initialize CGI queue");
        close(server.fifo_fd);
        return 1;
    }
    if (sem_init(&server.max_cgi_procs, 0, (unsigned int)server.monitor_count) == -1) {
        perror("sem_init max_cgi_procs");
        cgi_queue_destroy(&server.queue);
        close(server.fifo_fd);
        return 1;
    }
    int env_mutex_ready = pthread_mutex_init(&server.env_mtx, NULL) == 0;
    int response_mutex_ready = env_mutex_ready &&
        pthread_mutex_init(&server.response_pipe_mtx, NULL) == 0;
    if (!env_mutex_ready || !response_mutex_ready) {
        fprintf(stderr, "Unable to initialize CGI mutexes.\n");
        if (env_mutex_ready)
            pthread_mutex_destroy(&server.env_mtx);
        sem_destroy(&server.max_cgi_procs);
        cgi_queue_destroy(&server.queue);
        close(server.fifo_fd);
        return 1;
    }
    atomic_init(&server.completed, 0);
    atomic_init(&server.timed_out, 0);
    atomic_init(&server.failed, 0);

    live_attach();
    if(live) live->warm=server.prefork_mode;
    if ((live || server.prefork_mode) && cgi_start_prefork_workers(&server) == -1) {
        perror("start pre-forked CGI workers");
        goto cleanup_error;
    }

    int result = pthread_create(&server.dispatcher_thread, NULL,
                                cgi_dispatcher_thread, &server);
    if (result != 0) {
        fprintf(stderr, "Unable to create CGI dispatcher: %s\n", strerror(result));
        goto cleanup_error;
    }

    if (live || !server.prefork_mode) {
        for (int i = 0; i < server.monitor_count; i++) {
            pthread_attr_t attr;
            int attr_result = pthread_attr_init(&attr);
            if (attr_result != 0) {
                fprintf(stderr, "Unable to initialize monitor attributes: %s\n",
                        strerror(attr_result));
                mws_cgi_stop_requested = 1;
                break;
            }
            attr_result = pthread_attr_setstacksize(&attr, MWS_CGI_MONITOR_STACK);
            if (attr_result != 0) {
                fprintf(stderr, "Unable to set 256 KB monitor stack: %s\n",
                        strerror(attr_result));
                pthread_attr_destroy(&attr);
                mws_cgi_stop_requested = 1;
                break;
            }
            result = pthread_create(&server.monitor_threads[i], &attr,
                                    cgi_monitor_thread, &server);
            pthread_attr_destroy(&attr);
            if (result != 0) {
                fprintf(stderr, "Unable to create CGI monitor %d: %s\n",
                        i, strerror(result));
                mws_cgi_stop_requested = 1;
                break;
            }
            server.monitors_created++;
        }
        if (server.monitors_created == 0)
            mws_cgi_stop_requested = 1;
        printf("CGI mode: fork-on-demand; monitor threads=%d; 256 KB stack each.\n",
               server.monitors_created);
    } else {
        printf("CGI mode: pre-forked warm worker pool; workers=%d.\n",
               server.prefork_worker_count);
    }
    if(live) live->cgi=getpid();
    printf("CGI handler ready. FIFO=%s; max concurrent scripts=%d.\n",
           MWS_CGI_REQUEST_FIFO, server.monitor_count);
    fflush(stdout);

    pthread_join(server.dispatcher_thread, NULL);
    if (live || server.prefork_mode) cgi_stop_prefork_workers(&server);
    if(live || !server.prefork_mode) {
        cgi_queue_stop(&server.queue);
        for (int i = 0; i < server.monitors_created; i++)
            pthread_join(server.monitor_threads[i], NULL);
    }

    printf("On-demand monitors stopped. completed=%llu timed_out=%llu failed=%llu\n",
           (unsigned long long)atomic_load(&server.completed),
           (unsigned long long)atomic_load(&server.timed_out),
           (unsigned long long)atomic_load(&server.failed));

    pthread_mutex_destroy(&server.response_pipe_mtx);
    pthread_mutex_destroy(&server.env_mtx);
    sem_destroy(&server.max_cgi_procs);
    cgi_queue_destroy(&server.queue);
    close(server.fifo_fd);
    return 0;

cleanup_error:
    mws_cgi_stop_requested = 1;
    if (server.prefork_mode)
        cgi_stop_prefork_workers(&server);
    pthread_mutex_destroy(&server.response_pipe_mtx);
    pthread_mutex_destroy(&server.env_mtx);
    sem_destroy(&server.max_cgi_procs);
    cgi_queue_destroy(&server.queue);
    close(server.fifo_fd);
    return 1;
}

Live *live;
