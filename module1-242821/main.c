#include "server.h"


static void usage(const char *program)
{
    fprintf(stderr,
            "Usage: %s [--port number] [--root directory] [--workers number] [--scheduler fifo|srpt]\n",
            program);
}

static int parse_integer(const char *value, int minimum, int maximum, int *result)
{
    char *end = NULL;
    errno = 0;
    long parsed = strtol(value, &end, 10);
    if (errno != 0 || end == value || *end != '\0' || parsed < minimum || parsed > maximum)
        return -1;
    *result = (int)parsed;
    return 0;
}

static int parse_config(int argc, char **argv, ServerConfig *config, int start)
{
    config->port = MWS_DEFAULT_PORT;
    config->worker_count = MWS_DEFAULT_WORKERS;
    config->policy = MWS_SCHED_FIFO;
    snprintf(config->document_root, sizeof(config->document_root), "%s", MWS_DEFAULT_ROOT);

    for (int i = start; i < argc; i++) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            if (parse_integer(argv[++i], 1, 65535, &config->port) == -1)
                return -1;
        } else if (strcmp(argv[i], "--root") == 0 && i + 1 < argc) {
            if (strlen(argv[i + 1]) >= sizeof(config->document_root))
                return -1;
            snprintf(config->document_root, sizeof(config->document_root), "%s", argv[++i]);
        } else if (strcmp(argv[i], "--workers") == 0 && i + 1 < argc) {
            if (parse_integer(argv[++i], 1, MWS_MAX_WORKERS, &config->worker_count) == -1)
                return -1;
        } else if (strcmp(argv[i], "--scheduler") == 0 && i + 1 < argc) {
            const char *value = argv[++i];
            if (strcmp(value, "fifo") == 0)
                config->policy = MWS_SCHED_FIFO;
            else if (strcmp(value, "srpt") == 0)
                config->policy = MWS_SCHED_SRPT;
            else
                return -1;
        } else {
            return -1;
        }
    }

    char resolved[PATH_MAX];
    if (realpath(config->document_root, resolved) == NULL)
        return -1;
    snprintf(config->document_root, sizeof(config->document_root), "%s", resolved);
    return 0;
}

int main(int argc, char **argv)
{
    ServerConfig config;
    int internal_listener = argc > 1 && strcmp(argv[1], "--internal-listener") == 0;
    int start = internal_listener ? 2 : 1;

    if (parse_config(argc, argv, &config, start) == -1) {
        usage(argv[0]);
        return 2;
    }

    if (internal_listener)
        return run_listener(&config);

    char executable[PATH_MAX];
    ssize_t length = readlink("/proc/self/exe", executable, sizeof(executable) - 1);
    if (length < 0) {
        if (strlen(argv[0]) >= sizeof(executable)) {
            fprintf(stderr, "Executable path is too long.\n");
            return 1;
        }
        snprintf(executable, sizeof(executable), "%s", argv[0]);
    } else {
        executable[length] = '\0';
    }

    return watchdog_run(executable, &config);
}
