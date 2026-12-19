#include "server.h"
#include "../integration/live.h"

#include <sys/resource.h>
#include <sys/file.h>

static uint64_t monotonic_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000ULL + (uint64_t)now.tv_nsec / 1000000ULL;
}

static int write_all(int fd, const void *buffer, size_t length)
{
    const unsigned char *bytes = (const unsigned char *)buffer;
    size_t sent = 0;
    while (sent < length) {
        ssize_t n = write(fd, bytes + sent, length - sent);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (n == 0) {
            errno = EPIPE;
            return -1;
        }
        sent += (size_t)n;
    }
    return 0;
}

static int read_child_output(int fd, unsigned char **output, size_t *output_len,
                             int *timed_out)
{
    size_t capacity = 8192;
    size_t length = 0;
    unsigned char *buffer = malloc(capacity);
    if (buffer == NULL)
        return -1;
    uint64_t deadline = monotonic_ms() + MWS_CGI_TIMEOUT_GRACE_MS;
    int eof = 0;

    while (!eof) {
        uint64_t now = monotonic_ms();
        if (now >= deadline) {
            *timed_out = 1;
            break;
        }
        int timeout = (int)(deadline - now);
        if (timeout > 250)
            timeout = 250;
        struct pollfd pfd = { .fd = fd, .events = POLLIN | POLLHUP };
        int ready = poll(&pfd, 1, timeout);
        if (ready < 0) {
            if (errno == EINTR)
                continue;
            free(buffer);
            return -1;
        }
        if (ready == 0)
            continue;

        for (;;) {
            if (capacity - length < 4096) {
                if (capacity >= MWS_CGI_OUTPUT_MAX) {
                    *timed_out = 0;
                    free(buffer);
                    errno = EFBIG;
                    return -1;
                }
                size_t next = capacity * 2;
                if (next > MWS_CGI_OUTPUT_MAX)
                    next = MWS_CGI_OUTPUT_MAX;
                unsigned char *grown = realloc(buffer, next);
                if (grown == NULL) {
                    free(buffer);
                    return -1;
                }
                buffer = grown;
                capacity = next;
            }
            ssize_t n = read(fd, buffer + length, capacity - length);
            if (n > 0) {
                length += (size_t)n;
                if (length >= MWS_CGI_OUTPUT_MAX) {
                    unsigned char extra;
                    ssize_t extra_read = read(fd, &extra, 1);
                    if (extra_read > 0) {
                        free(buffer);
                        errno = EFBIG;
                        return -1;
                    }
                }
                continue;
            }
            if (n == 0) {
                eof = 1;
                break;
            }
            if (errno == EINTR)
                continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK)
                break;
            free(buffer);
            return -1;
        }
    }

    if (*timed_out) {
        free(buffer);
        errno = ETIMEDOUT;
        return -1;
    }
    *output = buffer;
    *output_len = length;
    return 0;
}

static int path_is_inside(const char *root, const char *path)
{
    size_t root_len = strlen(root);
    return strncmp(root, path, root_len) == 0 &&
           (path[root_len] == '/' || path[root_len] == '\0');
}

static int resolve_script(const CgiServer *server, const char *script_uri,
                          char resolved[PATH_MAX])
{
    if (script_uri == NULL || strncmp(script_uri, "/cgi-bin/", 9) != 0 ||
        strstr(script_uri, "..") != NULL) {
        errno = EACCES;
        return -1;
    }
    char candidate[PATH_MAX];
    int n = snprintf(candidate, sizeof(candidate), "%s%s", server->document_root,
                     script_uri);
    if (n < 0 || (size_t)n >= sizeof(candidate)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    if (realpath(candidate, resolved) == NULL)
        return -1;
    if (!path_is_inside(server->document_root, resolved)) {
        errno = EACCES;
        return -1;
    }
    struct stat st;
    if (stat(resolved, &st) == -1)
        return -1;
    if (!S_ISREG(st.st_mode) || access(resolved, R_OK) == -1) {
        errno = EACCES;
        return -1;
    }
    return 0;
}

static void set_environment_record(CgiServer *server, int slot, pid_t pid,
                                   const CgiRequest *request)
{
    pthread_mutex_lock(&server->env_mtx);
    CgiEnvironmentRecord *record = &server->env_table[slot];
    memset(record, 0, sizeof(*record));
    record->pid = pid;
    record->request_id = request->request_id;
    record->active = 1;
    snprintf(record->method, sizeof(record->method), "%s", request->method);
    snprintf(record->script_path, sizeof(record->script_path), "%s", request->script_path);
    snprintf(record->query_string, sizeof(record->query_string), "%s", request->query_string);
    snprintf(record->content_type, sizeof(record->content_type), "%s", request->content_type);
    record->body_len = request->body_len;
    pthread_mutex_unlock(&server->env_mtx);
}

static void clear_environment_record(CgiServer *server, int slot)
{
    pthread_mutex_lock(&server->env_mtx);
    memset(&server->env_table[slot], 0, sizeof(server->env_table[slot]));
    pthread_mutex_unlock(&server->env_mtx);
}

static int make_cgi_environment(const CgiRequest *request, const char *resolved_script,
                                char **envp, char method[64], char query[1200],
                                char content_type[192], char content_length[64],
                                char script_name[320], char script_filename[PATH_MAX + 32])
{
    snprintf(method, 64, "REQUEST_METHOD=%s", request->method);
    snprintf(query, 1200, "QUERY_STRING=%s", request->query_string);
    snprintf(content_type, 192, "CONTENT_TYPE=%s",
             request->content_type[0] ? request->content_type : "application/octet-stream");
    snprintf(content_length, 64, "CONTENT_LENGTH=%u", request->body_len);
    snprintf(script_name, 320, "SCRIPT_NAME=%s", request->script_path);
    snprintf(script_filename, PATH_MAX + 32, "SCRIPT_FILENAME=%s", resolved_script);

    envp[0] = (char *)"GATEWAY_INTERFACE=CGI/1.1";
    envp[1] = (char *)"SERVER_PROTOCOL=HTTP/1.1";
    envp[2] = (char *)"SERVER_SOFTWARE=MiniWebRequestServer/1.0";
    envp[3] = (char *)"REDIRECT_STATUS=200";
    envp[4] = (char *)"PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin";
    envp[5] = method;
    envp[6] = query;
    envp[7] = content_type;
    envp[8] = content_length;
    envp[9] = script_name;
    envp[10] = script_filename;
    envp[11] = NULL;
    return 0;
}

static int launch_script(const char *script, const CgiRequest *request,
                         pid_t *child_pid, int *stdin_write_fd, int *stdout_read_fd)
{
    int input_pipe[2] = { -1, -1 };
    int output_pipe[2] = { -1, -1 };
    if (pipe(input_pipe) == -1 || pipe(output_pipe) == -1) {
        if (input_pipe[0] >= 0) close(input_pipe[0]);
        if (input_pipe[1] >= 0) close(input_pipe[1]);
        if (output_pipe[0] >= 0) close(output_pipe[0]);
        if (output_pipe[1] >= 0) close(output_pipe[1]);
        return -1;
    }

    char env_method[64], env_query[1200], env_type[192], env_length[64];
    char env_name[320], env_filename[PATH_MAX + 32];
    char *envp[12];
    make_cgi_environment(request, script, envp, env_method, env_query, env_type,
                         env_length, env_name, env_filename);

    pid_t pid = fork();
    if (pid == -1) {
        int saved = errno;
        close(input_pipe[0]); close(input_pipe[1]);
        close(output_pipe[0]); close(output_pipe[1]);
        errno = saved;
        return -1;
    }
    if (pid == 0) {
        dup2(input_pipe[0], STDIN_FILENO);
        dup2(output_pipe[1], STDOUT_FILENO);
        close(input_pipe[0]); close(input_pipe[1]);
        close(output_pipe[0]); close(output_pipe[1]);

        for(int fd=3;fd<256;fd++) close(fd);
        struct sigaction default_action;
        memset(&default_action, 0, sizeof(default_action));
        default_action.sa_handler = SIG_DFL;
        sigemptyset(&default_action.sa_mask);
        sigaction(SIGALRM, &default_action, NULL);
        sigaction(SIGCHLD, &default_action, NULL);
        alarm(MWS_CGI_TIMEOUT_SECONDS);

        const char *extension = strrchr(script, '.');
        if (extension != NULL && strcmp(extension, ".py") == 0) {
            char *const args[] = { (char *)"python3", (char *)script, NULL };
            execve("/usr/bin/python3", args, envp);
        } else if (extension != NULL && strcmp(extension, ".sh") == 0) {
            char *const args[] = { (char *)"sh", (char *)script, NULL };
            execve("/bin/sh", args, envp);
        } else {
            char *const args[] = { (char *)script, NULL };
            execve(script, args, envp);
        }
        _exit(127);
    }

    close(input_pipe[0]);
    close(output_pipe[1]);
    int flags = fcntl(output_pipe[0], F_GETFL, 0);
    if (flags >= 0)
        (void)fcntl(output_pipe[0], F_SETFL, flags | O_NONBLOCK);
    *child_pid = pid;
    *stdin_write_fd = input_pipe[1];
    *stdout_read_fd = output_pipe[0];
    return 0;
}

static int parse_status_line(const char *line, size_t length, uint32_t *status)
{
    if (length < 10 || strncasecmp(line, "Status:", 7) != 0)
        return 0;
    const char *p = line + 7;
    const char *end = line + length;
    while (p < end && (*p == ' ' || *p == '\t')) p++;
    if (end - p < 3 || p[0] < '0' || p[0] > '9' ||
        p[1] < '0' || p[1] > '9' || p[2] < '0' || p[2] > '9')
        return -1;
    *status = (uint32_t)((p[0] - '0') * 100 + (p[1] - '0') * 10 + (p[2] - '0'));
    return 1;
}

static int normalize_cgi_output(const unsigned char *output, size_t output_len,
                                uint32_t *status_out, char **headers_out,
                                uint32_t *headers_len_out, unsigned char **body_out,
                                uint64_t *body_len_out)
{
    const unsigned char *separator = NULL;
    size_t separator_length = 0;
    for (size_t i = 0; i + 3 < output_len; i++) {
        if (memcmp(output + i, "\r\n\r\n", 4) == 0) {
            separator = output + i;
            separator_length = 4;
            break;
        }
    }
    if (separator == NULL) {
        for (size_t i = 0; i + 1 < output_len; i++) {
            if (output[i] == '\n' && output[i + 1] == '\n') {
                separator = output + i;
                separator_length = 2;
                break;
            }
        }
    }

    size_t raw_header_len = separator ? (size_t)(separator - output) : 0;
    size_t body_offset = separator ? raw_header_len + separator_length : 0;
    size_t body_length = output_len - body_offset;
    const unsigned char *raw_body = output + body_offset;

    char *headers = calloc(1, MWS_CGI_HEADER_MAX);
    if (headers == NULL)
        return -1;
    size_t used = 0;
    int has_content_type = 0;
    uint32_t status = 200;

    size_t cursor = 0;
    while (cursor < raw_header_len) {
        size_t end = cursor;
        while (end < raw_header_len && output[end] != '\n') end++;
        size_t line_end = end;
        if (line_end > cursor && output[line_end - 1] == '\r') line_end--;
        size_t line_len = line_end - cursor;
        if (line_len > 0) {
            int status_result = parse_status_line((const char *)output + cursor,
                                                  line_len, &status);
            if (status_result < 0) {
                free(headers);
                errno = EPROTO;
                return -1;
            }
            if (status_result == 0) {
                if (line_len > 15 && strncasecmp((const char *)output + cursor,
                                                  "Content-Length:", 15) == 0) {
                    /* Replace any CGI-supplied length with the actual byte count. */
                } else {
                    if (line_len > 13 && strncasecmp((const char *)output + cursor,
                                                      "Content-Type:", 13) == 0)
                        has_content_type = 1;
                    if (used + line_len + 2 >= MWS_CGI_HEADER_MAX) {
                        free(headers);
                        errno = EMSGSIZE;
                        return -1;
                    }
                    memcpy(headers + used, output + cursor, line_len);
                    used += line_len;
                    headers[used++] = '\r';
                    headers[used++] = '\n';
                }
            }
        }
        cursor = end + 1;
    }

    if (!has_content_type) {
        const char *default_type = "Content-Type: text/plain; charset=utf-8\r\n";
        size_t n = strlen(default_type);
        if (used + n >= MWS_CGI_HEADER_MAX) {
            free(headers);
            errno = EMSGSIZE;
            return -1;
        }
        memcpy(headers + used, default_type, n);
        used += n;
    }

    char length_line[64];
    int length_line_size = snprintf(length_line, sizeof(length_line),
                                    "Content-Length: %zu\r\n", body_length);
    if (length_line_size < 0 || used + (size_t)length_line_size >= MWS_CGI_HEADER_MAX ||
        used + (size_t)length_line_size > UINT32_MAX) {
        free(headers);
        errno = EMSGSIZE;
        return -1;
    }
    memcpy(headers + used, length_line, (size_t)length_line_size);
    used += (size_t)length_line_size;

    unsigned char *body = NULL;
    if (body_length > 0) {
        body = malloc(body_length);
        if (body == NULL) {
            free(headers);
            return -1;
        }
        memcpy(body, raw_body, body_length);
    }

    *status_out = status;
    *headers_out = headers;
    *headers_len_out = (uint32_t)used;
    *body_out = body;
    *body_len_out = body_length;
    return 0;
}

static int send_response(CgiServer *server, const CgiResponseHeader *header,
                         const char *headers, const unsigned char *body)
{
    if (server->response_fd < 0)
        return 0;

    if (live || server->prefork_worker_mode) {
        int lock_fd = open("/tmp/mws_cgi_response.lock", O_CREAT | O_RDWR | O_CLOEXEC, 0660);
        if (lock_fd == -1)
            return -1;
        if (flock(lock_fd, LOCK_EX) == -1) {
            close(lock_fd);
            return -1;
        }
        int result = write_all(server->response_fd, header, sizeof(*header));
        if (result == 0 && header->headers_len > 0)
            result = write_all(server->response_fd, headers, header->headers_len);
        if (result == 0 && header->body_len > 0)
            result = write_all(server->response_fd, body, (size_t)header->body_len);
        flock(lock_fd, LOCK_UN);
        close(lock_fd);
        return result;
    }

    pthread_mutex_lock(&server->response_pipe_mtx);
    int result = write_all(server->response_fd, header, sizeof(*header));
    if (result == 0 && header->headers_len > 0)
        result = write_all(server->response_fd, headers, header->headers_len);
    if (result == 0 && header->body_len > 0)
        result = write_all(server->response_fd, body, (size_t)header->body_len);
    pthread_mutex_unlock(&server->response_pipe_mtx);
    return result;
}

static _Thread_local uint64_t elapsed;
static void log_cgi_result(const CgiRequest *request, uint64_t duration_ms,
                           uint32_t status, int exit_code)
{
    if(live) {
        live_lock();
        live->executions++;
        if(status==504) live->timeouts++;
        live->duration=duration_ms;
        live->status=status;
        live->code=exit_code;
        snprintf(live->script,sizeof live->script,"%s",request->script_path);
        live_unlock();
    }
    int fd = open(MWS_CGI_LOG_FIFO, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd == -1)
        return; /* Hanzla's statistics service may not be running yet. */

    CgiLogMessage message;
    memset(&message, 0, sizeof(message));
    message.request_id = request->request_id;
    message.duration_ms = duration_ms;
    message.http_status = status;
    message.exit_code = exit_code;
    snprintf(message.script_uri, sizeof(message.script_uri), "%s", request->script_path);
    ssize_t n;
    do {
        n = write(fd, &message, sizeof(message));
    } while (n == -1 && errno == EINTR);
    if (n != (ssize_t)sizeof(message) && n >= 0)
        fprintf(stderr, "Warning: partial CGI log FIFO write.\n");
    close(fd);
}

static int send_simple_response(CgiServer *server, const CgiRequest *request,
                                uint32_t status, int exit_code,
                                const char *message)
{
    char header_text[256];
    size_t body_len = strlen(message);
    int n = snprintf(header_text, sizeof(header_text),
                     "Content-Type: text/plain; charset=utf-8\r\nContent-Length: %zu\r\n",
                     body_len);
    if (n < 0 || (size_t)n >= sizeof(header_text))
        return -1;
    CgiResponseHeader response;
    memset(&response, 0, sizeof(response));
    response.request_id = request->request_id;
    response.exit_code = exit_code;
    response.http_status = status;
    response.headers_len = (uint32_t)n;
    response.body_len = body_len;
    int result = send_response(server, &response, header_text,
                               (const unsigned char *)message);
    log_cgi_result(request, elapsed, status, exit_code);
    return result;
}

int cgi_execute_request(CgiServer *server, int monitor_index,
                        const CgiRequest *request)
{
    elapsed=0;
    if (request->body_len > MWS_CGI_BODY_MAX)
        return send_simple_response(server, request, 413, -1, "CGI request body too large.\n");

    char script[PATH_MAX];
    if (resolve_script(server, request->script_path, script) == -1)
        return send_simple_response(server, request, 404, -1, "CGI script not found.\n");

    int input_fd = -1, output_fd = -1;
    pid_t child = -1;
    uint64_t started = monotonic_ms();
    if (launch_script(script, request, &child, &input_fd, &output_fd) == -1)
        return send_simple_response(server, request, 500, -1, "Unable to start CGI script.\n");

    if(live) live->pid[monitor_index+(server->prefork_worker_mode?16:0)]=child;
    set_environment_record(server, monitor_index, child, request);

    if (request->body_len > 0 && write_all(input_fd, request->body, request->body_len) == -1) {
        /* A script that exits without consuming stdin is still allowed to finish. */
    }
    close(input_fd);

    unsigned char *raw_output = NULL;
    size_t raw_output_len = 0;
    int timed_out = 0;
    int read_result = read_child_output(output_fd, &raw_output, &raw_output_len, &timed_out);
    close(output_fd);

    int status = 0;
    if(timed_out || read_result<0) kill(child,SIGKILL);
    int wait_result;
    do {
        wait_result = waitpid(child, &status, WNOHANG);
        if(wait_result==0) {
            if(monotonic_ms()-started >= 5100) { timed_out=1; kill(child,SIGKILL); }
            nanosleep(&(struct timespec){0,1000000},NULL);
        }
    } while (wait_result == 0 || (wait_result == -1 && errno == EINTR));
    int exit_code = wait_result == child && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    int alarm_timeout = wait_result == child && WIFSIGNALED(status) && WTERMSIG(status) == SIGALRM;
    uint64_t duration = monotonic_ms() - started;
    elapsed=duration;
    if(live) live->pid[monitor_index+(server->prefork_worker_mode?16:0)]=0;
    clear_environment_record(server, monitor_index);

    if (timed_out || alarm_timeout) {
        atomic_fetch_add(&server->timed_out, 1);
        free(raw_output);
        return send_simple_response(server, request, 504, -1,
                                    "CGI script exceeded the 5 second timeout.\n");
    }
    if (read_result == -1 || wait_result != child || exit_code != 0) {
        atomic_fetch_add(&server->failed, 1);
        free(raw_output);
        return send_simple_response(server, request, 500, exit_code,
                                    "CGI script failed or produced invalid output.\n");
    }

    uint32_t http_status = 200;
    uint32_t headers_len = 0;
    uint64_t body_len = 0;
    char *headers = NULL;
    unsigned char *body = NULL;
    if (normalize_cgi_output(raw_output, raw_output_len, &http_status,
                             &headers, &headers_len, &body, &body_len) == -1) {
        free(raw_output);
        atomic_fetch_add(&server->failed, 1);
        return send_simple_response(server, request, 502, exit_code,
                                    "CGI response headers could not be parsed.\n");
    }
    free(raw_output);

    CgiResponseHeader response;
    memset(&response, 0, sizeof(response));
    response.request_id = request->request_id;
    response.exit_code = exit_code;
    response.http_status = http_status;
    response.headers_len = headers_len;
    response.body_len = body_len;
    int sent = send_response(server, &response, headers, body);
    free(headers);
    free(body);

    atomic_fetch_add(&server->completed, 1);
    log_cgi_result(request, duration, http_status, exit_code);
    return sent;
}

void *cgi_monitor_thread(void *argument)
{
    static atomic_int next_slot = 0;
    CgiServer *server = (CgiServer *)argument;
    int monitor_index = atomic_fetch_add(&next_slot, 1);
    if (monitor_index >= MWS_CGI_MAX_MONITORS)
        return NULL;

    CgiRequest request;
    for (;;) {
        int popped = cgi_queue_pop(&server->queue, &request);
        if (popped <= 0)
            break;
        while (sem_wait(&server->max_cgi_procs) == -1 && errno == EINTR)
            ;
        (void)cgi_execute_request(server, monitor_index, &request);
        sem_post(&server->max_cgi_procs);
    }
    return NULL;
}
