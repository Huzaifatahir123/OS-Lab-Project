#include "cache.h"
#include "../integration/live.h"

#include <getopt.h>
#include <sys/wait.h>

volatile sig_atomic_t mws_cache_stop_requested = 0;
volatile sig_atomic_t mws_cache_flush_requested = 0;

static void signal_handler(int signal_number)
{
    if (signal_number == SIGUSR1)
        mws_cache_flush_requested = 1;
    else
        mws_cache_stop_requested = 1;
}

static int parse_fd_environment(const char *name)
{
    const char *value = getenv(name);
    if (value == NULL || *value == '\0')
        return -1;
    char *end = NULL;
    errno = 0;
    long fd = strtol(value, &end, 10);
    if (errno || end == value || *end || fd < 0 || fd > INT_MAX ||
        fcntl((int)fd, F_GETFD) == -1)
        return -1;
    return (int)fd;
}

static int ensure_fifo(const char *path)
{
    struct stat st;
    if (lstat(path, &st) == 0)
        return S_ISFIFO(st.st_mode) ? 0 : (errno = EINVAL, -1);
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
    if (errno || end == value || *end || number < min_value || number > max_value)
        return -1;
    *out = (int)number;
    return 0;
}

static void usage(const char *program)
{
    fprintf(stderr,
        "Usage: %s [--root directory] [--max-mb 1..256] [--eviction lru|lfu] "
        "[--snapshot file] [--rate-state file] [--log-file file]\n"
        "M1 cache-response pipe writer FD is supplied as MWS_CACHE_RES_FD.\n",
        program);
}


static int build_archiver_path(const char *argv0, char path[PATH_MAX])
{
    ssize_t length = readlink("/proc/self/exe", path, PATH_MAX - 1);
    if (length < 0) {
        if (argv0 == NULL || strlen(argv0) >= PATH_MAX) {
            errno = ENAMETOOLONG;
            return -1;
        }
        snprintf(path, PATH_MAX, "%s", argv0);
    } else {
        path[length] = '\0';
    }

    char *slash = strrchr(path, '/');
    if (slash == NULL) {
        errno = EINVAL;
        return -1;
    }
    slash[1] = '\0';
    size_t used = strlen(path);
    const char *name = "log_archiver";
    if (used + strlen(name) >= PATH_MAX) {
        errno = ENAMETOOLONG;
        return -1;
    }
    strcat(path, name);
    return 0;
}

static int start_log_archiver(MwsCacheServer *server, const char *argv0)
{
    int descriptors[2];
    if (pipe(descriptors) == -1)
        return -1;

    char executable[PATH_MAX];
    if (build_archiver_path(argv0, executable) == -1) {
        int saved = errno;
        close(descriptors[0]);
        close(descriptors[1]);
        errno = saved;
        return -1;
    }

    pid_t pid = fork();
    if (pid == -1) {
        int saved = errno;
        close(descriptors[0]);
        close(descriptors[1]);
        errno = saved;
        return -1;
    }
    if (pid == 0) {
        close(descriptors[1]);
        if (dup2(descriptors[0], STDIN_FILENO) == -1)
            _exit(126);
        close(descriptors[0]);
        if (server->lookup_fifo_fd >= 0) close(server->lookup_fifo_fd);
        if (server->cgi_log_fifo_fd >= 0) close(server->cgi_log_fifo_fd);
        if (server->response_pipe_fd >= 0) close(server->response_pipe_fd);
        if (server->cache_snapshot_fd >= 0) close(server->cache_snapshot_fd);
        if (server->rate_shared_fd >= 0) close(server->rate_shared_fd);
        if (server->rate_disk_fd >= 0) close(server->rate_disk_fd);
        execl(executable, executable, server->archive_log_path, (char *)NULL);
        perror("exec log_archiver");
        _exit(127);
    }

    close(descriptors[0]);
    server->archive_pipe_fd = descriptors[1];
    server->archiver_pid = pid;
    return 0;
}

static void stop_log_archiver(MwsCacheServer *server)
{
    if (server->archive_pipe_fd >= 0) {
        close(server->archive_pipe_fd);
        server->archive_pipe_fd = -1;
    }
    if (server->archiver_pid > 0) {
        int status;
        while (waitpid(server->archiver_pid, &status, 0) == -1 && errno == EINTR)
            ;
        server->archiver_pid = -1;
    }
}

static int create_maintenance_thread(MwsCacheServer *server)
{
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    int error = pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
    if (error == 0)
        error = pthread_attr_setschedpolicy(&attr, SCHED_FIFO);
    struct sched_param parameter;
    memset(&parameter, 0, sizeof(parameter));
    parameter.sched_priority = sched_get_priority_min(SCHED_FIFO) + 1;
    if (error == 0)
        error = pthread_attr_setschedparam(&attr, &parameter);
    if (error == 0)
        error = pthread_create(&server->maintenance_thread, &attr,
                               mws_cache_maintenance_thread, server);
    pthread_attr_destroy(&attr);
    if (error == 0) {
        printf("Eviction/stats thread running with SCHED_FIFO priority %d.\n",
               parameter.sched_priority);
        return 0;
    }

    fprintf(stderr, "Notice: SCHED_FIFO priority unavailable (%s); starting eviction/stats thread with normal scheduling.\n",
            strerror(error));
    return pthread_create(&server->maintenance_thread, NULL,
                          mws_cache_maintenance_thread, server);
}

int main(int argc, char **argv)
{
    MwsCacheServer server;
    memset(&server, 0, sizeof(server));
    server.lookup_fifo_fd = -1;
    server.cgi_log_fifo_fd = -1;
    server.response_pipe_fd = parse_fd_environment("MWS_CACHE_RES_FD");
    server.rate_shared_fd = -1;
    server.rate_disk_fd = -1;
    server.cache_snapshot_fd = -1;
    server.archive_pipe_fd = -1;
    server.archiver_pid = -1;
    server.max_cache_bytes = MWS_CACHE_DEFAULT_MB * 1024U * 1024U;
    server.eviction_policy = MWS_EVICT_LRU;
    snprintf(server.document_root, sizeof(server.document_root), "www");
    snprintf(server.snapshot_path, sizeof(server.snapshot_path), "%s", MWS_CACHE_DEFAULT_SNAPSHOT);
    snprintf(server.rate_snapshot_path, sizeof(server.rate_snapshot_path), "%s", MWS_RATE_DEFAULT_SNAPSHOT);
    snprintf(server.archive_log_path, sizeof(server.archive_log_path), "cache/server_stats.log");

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--root") == 0 && i + 1 < argc) {
            if (strlen(argv[++i]) >= sizeof(server.document_root)) { usage(argv[0]); return 2; }
            snprintf(server.document_root, sizeof(server.document_root), "%s", argv[i]);
        } else if (strcmp(argv[i], "--max-mb") == 0 && i + 1 < argc) {
            int mb;
            if (parse_positive(argv[++i], 1, 256, &mb) == -1) { usage(argv[0]); return 2; }
            server.max_cache_bytes = (size_t)mb * 1024U * 1024U;
        } else if (strcmp(argv[i], "--eviction") == 0 && i + 1 < argc) {
            const char *policy = argv[++i];
            if (strcmp(policy, "lru") == 0) server.eviction_policy = MWS_EVICT_LRU;
            else if (strcmp(policy, "lfu") == 0) server.eviction_policy = MWS_EVICT_LFU;
            else { usage(argv[0]); return 2; }
        } else if (strcmp(argv[i], "--snapshot") == 0 && i + 1 < argc) {
            if (strlen(argv[++i]) >= sizeof(server.snapshot_path)) { usage(argv[0]); return 2; }
            snprintf(server.snapshot_path, sizeof(server.snapshot_path), "%s", argv[i]);
        } else if (strcmp(argv[i], "--rate-state") == 0 && i + 1 < argc) {
            if (strlen(argv[++i]) >= sizeof(server.rate_snapshot_path)) { usage(argv[0]); return 2; }
            snprintf(server.rate_snapshot_path, sizeof(server.rate_snapshot_path), "%s", argv[i]);
        } else if (strcmp(argv[i], "--log-file") == 0 && i + 1 < argc) {
            if (strlen(argv[++i]) >= sizeof(server.archive_log_path)) { usage(argv[0]); return 2; }
            snprintf(server.archive_log_path, sizeof(server.archive_log_path), "%s", argv[i]);
        } else { usage(argv[0]); return 2; }
    }

    char resolved_root[PATH_MAX];
    if (realpath(server.document_root, resolved_root) == NULL) {
        perror("realpath document root");
        return 1;
    }
    snprintf(server.document_root, sizeof(server.document_root), "%s", resolved_root);

    struct sigaction action;
    memset(&action, 0, sizeof(action));
    sigemptyset(&action.sa_mask);
    action.sa_handler = signal_handler;
    if (sigaction(SIGINT, &action, NULL) == -1 ||
        sigaction(SIGTERM, &action, NULL) == -1 ||
        sigaction(SIGUSR1, &action, NULL) == -1) {
        perror("sigaction");
        return 1;
    }
    signal(SIGPIPE, SIG_IGN);

    if (ensure_fifo(MWS_CACHE_LOOKUP_FIFO) == -1 || ensure_fifo(MWS_CGI_LOG_FIFO) == -1) {
        perror("create M3 FIFOs");
        return 1;
    }
    server.lookup_fifo_fd = open(MWS_CACHE_LOOKUP_FIFO, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    server.cgi_log_fifo_fd = open(MWS_CGI_LOG_FIFO, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (server.lookup_fifo_fd == -1 || server.cgi_log_fifo_fd == -1) {
        perror("open M3 FIFOs");
        return 1;
    }
    if (server.response_pipe_fd < 0)
        fprintf(stderr, "Warning: MWS_CACHE_RES_FD is not set; cache hits cannot be returned to M1.\n");

    if (pthread_rwlock_init(&server.cache_mtx, NULL) != 0 ||
        sem_init(&server.stats_sem, 0, 1) == -1 ||
        pthread_mutex_init(&server.response_pipe_mtx, NULL) != 0) {
        fprintf(stderr, "Unable to initialize cache synchronization objects.\n");
        close(server.lookup_fifo_fd);
        close(server.cgi_log_fifo_fd);
        return 1;
    }
    atomic_init(&server.stopping, 0);

    if (mws_cache_persistence_open(&server) == -1) {
        perror("open cache memory-mapped snapshot");
        return 1;
    }
    if (mws_cache_persistence_load(&server) == -1)
        perror("load cache snapshot");
    if (mws_rate_limiter_attach(&server) == -1)
        perror("attach rate limiter persistence");

    live_attach();
    if(live) {
        live->capacity=server.max_cache_bytes;
        live->lfu=server.eviction_policy==MWS_EVICT_LFU;
    }
    if (start_log_archiver(&server, argv[0]) == -1) {
        perror("start background log-archiver process");
        mws_rate_limiter_detach(&server);
        mws_cache_persistence_close(&server);
        close(server.lookup_fifo_fd);
        close(server.cgi_log_fifo_fd);
        pthread_mutex_destroy(&server.response_pipe_mtx);
        sem_destroy(&server.stats_sem);
        pthread_rwlock_destroy(&server.cache_mtx);
        return 1;
    }

    int lookup_error = pthread_create(&server.lookup_thread, NULL,
                                      mws_cache_lookup_thread, &server);
    if (lookup_error != 0) {
        fprintf(stderr, "Unable to create cache lookup thread: %s\n", strerror(lookup_error));
        stop_log_archiver(&server);
        mws_rate_limiter_detach(&server);
        mws_cache_persistence_close(&server);
        return 1;
    }
    int maintenance_error = create_maintenance_thread(&server);
    if (maintenance_error != 0) {
        fprintf(stderr, "Unable to create cache eviction/stats thread: %s\n", strerror(maintenance_error));
        mws_cache_stop_requested = 1;
        pthread_join(server.lookup_thread, NULL);
        stop_log_archiver(&server);
        mws_rate_limiter_detach(&server);
        mws_cache_persistence_close(&server);
        return 1;
    }

    if(live) live->cache=getpid();
    printf("Cache/statistics module ready. lookup FIFO=%s, eviction=%s, capacity=%zu MB\n",
           MWS_CACHE_LOOKUP_FIFO,
           server.eviction_policy == MWS_EVICT_LFU ? "LFU" : "LRU",
           server.max_cache_bytes / (1024U * 1024U));
    printf("Send SIGUSR1 to PID %ld to flush snapshots and reset live statistics.\n", (long)getpid());
    printf("Background log archiver PID=%ld; output=%s\n",
           (long)server.archiver_pid, server.archive_log_path);
    fflush(stdout);

    while (!mws_cache_stop_requested) {
        struct timespec delay = { .tv_sec = 0, .tv_nsec = 200000000L };
        nanosleep(&delay, NULL);
    }
    atomic_store(&server.stopping, 1);
    pthread_join(server.lookup_thread, NULL);
    pthread_join(server.maintenance_thread, NULL);
    stop_log_archiver(&server);

    mws_cache_clear(&server);
    mws_rate_limiter_detach(&server);
    mws_cache_persistence_close(&server);
    pthread_mutex_destroy(&server.response_pipe_mtx);
    sem_destroy(&server.stats_sem);
    pthread_rwlock_destroy(&server.cache_mtx);
    close(server.lookup_fifo_fd);
    close(server.cgi_log_fifo_fd);
    return 0;
}

Live *live;
