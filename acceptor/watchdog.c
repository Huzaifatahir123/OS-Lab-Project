#include "server.h"

#include <sys/wait.h>

static volatile sig_atomic_t watchdog_stopping = 0;
static volatile sig_atomic_t watchdog_child = -1;

static void watchdog_signal_handler(int signal_number)
{
    watchdog_stopping = 1;
    pid_t child = (pid_t)watchdog_child;
    if (child > 0)
        kill(child, signal_number);
}

int watchdog_run(const char *program_path, const ServerConfig *config)
{
    char port[16], workers[16];
    snprintf(port, sizeof(port), "%d", config->port);
    snprintf(workers, sizeof(workers), "%d", config->worker_count);
    const char *scheduler = config->policy == MWS_SCHED_SRPT ? "srpt" : "fifo";

    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_handler = watchdog_signal_handler;
    sigemptyset(&action.sa_mask);
    sigaction(SIGINT, &action, NULL);
    sigaction(SIGTERM, &action, NULL);

    int rapid_failures = 0;
    while (!watchdog_stopping) {
        time_t child_started = time(NULL);
        pid_t child = fork();
        if (child == -1) {
            perror("fork");
            return 1;
        }
        if (child == 0) {
            char *const child_args[] = {
                (char *)program_path,
                "--internal-listener",
                "--port", port,
                "--root", (char *)config->document_root,
                "--workers", workers,
                "--scheduler", (char *)scheduler,
                NULL
            };
            execv(program_path, child_args);
            perror("execv");
            _exit(127);
        }

        watchdog_child = child;
        int status = 0;
        pid_t waited;
        do {
            waited = waitpid(child, &status, 0);
        } while (waited == -1 && errno == EINTR && !watchdog_stopping);
        watchdog_child = -1;

        if (watchdog_stopping)
            break;
        if (waited == -1) {
            perror("waitpid");
            return 1;
        }
        if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
            break;

        if (time(NULL) - child_started >= 10)
            rapid_failures = 0;
        else
            rapid_failures++;
        if (rapid_failures >= 5) {
            fprintf(stderr, "Listener failed repeatedly. Watchdog stopped after 5 rapid failures.\n");
            return 1;
        }

        fprintf(stderr, "Listener exited unexpectedly; watchdog restarting it in 2 seconds.\n");
        struct timespec delay = { .tv_sec = 2, .tv_nsec = 0 };
        while (nanosleep(&delay, &delay) == -1 && errno == EINTR && !watchdog_stopping)
            ;
    }

    watchdog_child = -1;
    return 0;
}

