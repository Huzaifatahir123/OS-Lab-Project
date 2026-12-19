#include "server.h"

#include <ctype.h>
#include <sys/sendfile.h>

static const char *status_text(int status)
{
    switch (status) {
    case 200: return "OK";
    case 201: return "Created";
    case 204: return "No Content";
    case 206: return "Partial Content";
    case 301: return "Moved Permanently";
    case 302: return "Found";
    case 304: return "Not Modified";
    case 400: return "Bad Request";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 408: return "Request Timeout";
    case 413: return "Payload Too Large";
    case 429: return "Too Many Requests";
    case 500: return "Internal Server Error";
    case 501: return "Not Implemented";
    case 502: return "Bad Gateway";
    case 503: return "Service Unavailable";
    default: return "Error";
    }
}

int http_send_all(int fd, const void *buffer, size_t length)
{
    const char *data = (const char *)buffer;
    size_t sent = 0;
    while (sent < length) {
        ssize_t n = send(fd, data + sent, length - sent, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (n == 0)
            return -1;
        sent += (size_t)n;
    }
    return 0;
}

void http_send_error(int client_fd, int status, const char *reason, const char *message)
{
    const char *text = reason != NULL ? reason : status_text(status);
    const char *body = message != NULL ? message : text;
    char header[512];
    int body_len = (int)strlen(body);
    int n = snprintf(header, sizeof(header),
                     "HTTP/1.1 %d %s\r\n"
                     "Content-Type: text/plain; charset=utf-8\r\n"
                     "Content-Length: %d\r\n"
                     "Connection: close\r\n\r\n",
                     status, text, body_len);
    if (n > 0 && (size_t)n < sizeof(header)) {
        http_send_all(client_fd, header, (size_t)n);
        http_send_all(client_fd, body, (size_t)body_len);
    }
}

static char *find_header_end(char *buffer, size_t length)
{
    if (length < 4)
        return NULL;
    for (size_t i = 0; i + 3 < length; i++) {
        if (buffer[i] == '\r' && buffer[i + 1] == '\n' &&
            buffer[i + 2] == '\r' && buffer[i + 3] == '\n')
            return buffer + i;
    }
    return NULL;
}

static int parse_content_length(char *headers, size_t header_length, size_t *body_length,
                                char *content_type, size_t content_type_size)
{
    *body_length = 0;
    if (content_type_size > 0)
        content_type[0] = '\0';

    char *line = strstr(headers, "\r\n");
    if (line == NULL)
        return -1;
    line += 2;
    char *limit = headers + header_length;

    while (line < limit) {
        char *end = strstr(line, "\r\n");
        if (end == NULL || end > limit)
            break;
        if (end == line)
            break;

        size_t line_len = (size_t)(end - line);
        if (line_len > 15 && strncasecmp(line, "Content-Length:", 15) == 0) {
            char value[32];
            size_t value_len = line_len - 15;
            if (value_len >= sizeof(value))
                return -1;
            memcpy(value, line + 15, value_len);
            value[value_len] = '\0';
            char *start = value;
            while (isspace((unsigned char)*start)) start++;
            char *tail = NULL;
            errno = 0;
            unsigned long long parsed = strtoull(start, &tail, 10);
            while (tail != NULL && isspace((unsigned char)*tail)) tail++;
            if (errno != 0 || tail == start || (tail != NULL && *tail != '\0'))
                return -1;
            if (parsed > MWS_HTTP_BODY_MAX)
                return -2;
            *body_length = (size_t)parsed;
        } else if (line_len > 13 && strncasecmp(line, "Content-Type:", 13) == 0 &&
                   content_type_size > 0) {
            size_t value_len = line_len - 13;
            const char *value = line + 13;
            while (value_len > 0 && isspace((unsigned char)*value)) {
                value++;
                value_len--;
            }
            if (value_len >= content_type_size)
                value_len = content_type_size - 1;
            memcpy(content_type, value, value_len);
            content_type[value_len] = '\0';
        }
        line = end + 2;
    }
    return 0;
}

int http_read_request(int client_fd, HttpRequest *request)
{
    if (request == NULL)
        return -1;

    char buffer[MWS_HTTP_HEADER_MAX + MWS_HTTP_BODY_MAX + 1];
    size_t used = 0;
    size_t header_length = 0;
    size_t body_length = 0;
    size_t expected = 0;
    int have_header = 0;

    struct timeval timeout;
    timeout.tv_sec = 5;
    timeout.tv_usec = 0;
    setsockopt(client_fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));

    while (used < sizeof(buffer) - 1) {
        ssize_t n = recv(client_fd, buffer + used, sizeof(buffer) - 1 - used, 0);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return errno == EAGAIN || errno == EWOULDBLOCK ? -3 : -1;
        }
        if (n == 0)
            return -1;
        used += (size_t)n;
        buffer[used] = '\0';

        if (!have_header) {
            char *end = find_header_end(buffer, used);
            if (end == NULL) {
                if (used >= MWS_HTTP_HEADER_MAX)
                    return -2;
                continue;
            }
            header_length = (size_t)(end - buffer) + 4;
            if (header_length > MWS_HTTP_HEADER_MAX)
                return -2;

            int parsed = parse_content_length(buffer, header_length - 2,
                                              &body_length, request->content_type,
                                              sizeof(request->content_type));
            if (parsed == -2)
                return -4;
            if (parsed != 0)
                return -1;
            expected = header_length + body_length;
            have_header = 1;
        }
        if (have_header && used >= expected)
            break;
    }

    if (!have_header || used < expected)
        return -1;

    char *line_end = strstr(buffer, "\r\n");
    if (line_end == NULL)
        return -1;
    *line_end = '\0';
    char uri[MWS_URI_LEN + MWS_QUERY_LEN + 2];
    char version[16];
    if (sscanf(buffer, "%7s %2048s %15s", request->method, uri, version) != 3)
        return -1;
    if (uri[0] != '/' || strncmp(version, "HTTP/", 5) != 0)
        return -1;

    snprintf(request->http_version, sizeof(request->http_version), "%s", version);
    char *question = strchr(uri, '?');
    if (question != NULL) {
        *question = '\0';
        if (strlen(question + 1) >= sizeof(request->query))
            return -1;
        snprintf(request->query, sizeof(request->query), "%s", question + 1);
    } else {
        request->query[0] = '\0';
    }
    if (strlen(uri) >= sizeof(request->path))
        return -1;
    snprintf(request->path, sizeof(request->path), "%s", uri);

    request->body_len = body_length;
    if (body_length > 0)
        memcpy(request->body, buffer + header_length, body_length);
    return 0;
}

static const char *mime_type(const char *path)
{
    const char *ext = strrchr(path, '.');
    if (ext == NULL) return "application/octet-stream";
    if (strcasecmp(ext, ".html") == 0 || strcasecmp(ext, ".htm") == 0) return "text/html; charset=utf-8";
    if (strcasecmp(ext, ".css") == 0) return "text/css";
    if (strcasecmp(ext, ".js") == 0) return "application/javascript";
    if (strcasecmp(ext, ".json") == 0) return "application/json";
    if (strcasecmp(ext, ".txt") == 0) return "text/plain; charset=utf-8";
    if (strcasecmp(ext, ".png") == 0) return "image/png";
    if (strcasecmp(ext, ".jpg") == 0 || strcasecmp(ext, ".jpeg") == 0) return "image/jpeg";
    if (strcasecmp(ext, ".gif") == 0) return "image/gif";
    if (strcasecmp(ext, ".svg") == 0) return "image/svg+xml";
    if (strcasecmp(ext, ".ico") == 0) return "image/x-icon";
    if (strcasecmp(ext, ".pdf") == 0) return "application/pdf";
    return "application/octet-stream";
}

static int path_is_inside_root(const char *root, const char *resolved)
{
    size_t root_len = strlen(root);
    if (strncmp(root, resolved, root_len) != 0)
        return 0;
    return resolved[root_len] == '/' || resolved[root_len] == '\0';
}

static int serve_static_file(Server *server, const HttpRequest *request, int client_fd)
{
    if (strcmp(request->method, "GET") != 0 && strcmp(request->method, "HEAD") != 0) {
        http_send_error(client_fd, 405, NULL, "Only GET and HEAD are supported for static files.\n");
        return 0;
    }

    char relative[PATH_MAX];
    if (strcmp(request->path, "/") == 0)
        snprintf(relative, sizeof(relative), "index.html");
    else
        snprintf(relative, sizeof(relative), "%s", request->path + 1);

    char candidate[PATH_MAX];
    int n = snprintf(candidate, sizeof(candidate), "%s/%s", server->config.document_root, relative);
    if (n < 0 || (size_t)n >= sizeof(candidate)) {
        http_send_error(client_fd, 400, NULL, "Invalid path.\n");
        return 0;
    }

    char resolved[PATH_MAX];
    if (realpath(candidate, resolved) == NULL) {
        http_send_error(client_fd, 404, NULL, "File not found.\n");
        return 0;
    }
    if (!path_is_inside_root(server->config.document_root, resolved)) {
        http_send_error(client_fd, 403, NULL, "Access denied.\n");
        return 0;
    }

    int file_fd = open(resolved, O_RDONLY | O_CLOEXEC);
    if (file_fd == -1) {
        http_send_error(client_fd, errno == EACCES ? 403 : 404, NULL, "Unable to open file.\n");
        return 0;
    }

    struct stat st;
    if (fstat(file_fd, &st) == -1 || !S_ISREG(st.st_mode)) {
        close(file_fd);
        http_send_error(client_fd, 404, NULL, "File not found.\n");
        return 0;
    }

    char header[1024];
    n = snprintf(header, sizeof(header),
                 "HTTP/1.1 200 OK\r\n"
                 "Content-Type: %s\r\n"
                 "Content-Length: %lld\r\n"
                 "Connection: close\r\n\r\n",
                 mime_type(resolved), (long long)st.st_size);
    if (n < 0 || (size_t)n >= sizeof(header) || http_send_all(client_fd, header, (size_t)n) == -1) {
        close(file_fd);
        return -1;
    }

    if (strcmp(request->method, "HEAD") != 0) {
        off_t offset = 0;
        while (offset < st.st_size) {
            ssize_t sent = sendfile(client_fd, file_fd, &offset, 64 * 1024);
            if (sent < 0) {
                if (errno == EINTR)
                    continue;
                close(file_fd);
                return -1;
            }
            if (sent == 0)
                break;
        }
    }
    close(file_fd);
    return 0;
}

uint64_t http_estimate_size(const char *root, const HttpRequest *request)
{
    if (strncmp(request->path, "/cgi-bin/", 9) == 0)
        return 1024U * 1024U;

    char relative[PATH_MAX];
    if (strcmp(request->path, "/") == 0)
        snprintf(relative, sizeof(relative), "index.html");
    else
        snprintf(relative, sizeof(relative), "%s", request->path + 1);

    char candidate[PATH_MAX], resolved[PATH_MAX];
    if (snprintf(candidate, sizeof(candidate), "%s/%s", root, relative) < 0)
        return UINT64_MAX / 2;
    if (realpath(candidate, resolved) == NULL)
        return UINT64_MAX / 2;
    if (!path_is_inside_root(root, resolved))
        return UINT64_MAX / 2;

    struct stat st;
    if (stat(resolved, &st) == -1 || !S_ISREG(st.st_mode) || st.st_size < 0)
        return UINT64_MAX / 2;
    return (uint64_t)st.st_size;
}

static int serve_metrics_json(Server *server, int client_fd, const char *method)
{
    char body[4096];
    size_t used = 0;
    const char *scheduler = server->config.policy == MWS_SCHED_SRPT ? "SRPT" : "FIFO";
    const uint64_t total_requests = atomic_load(&server->total_requests);
    const uint64_t completed = atomic_load(&server->completed_requests);
    const uint64_t latency_total_ns = atomic_load(&server->total_latency_ns);
    /* Exclude the /api/metrics connection currently serving this snapshot. */
    const int active_raw = atomic_load(&server->active_connections);
    const int active = active_raw > 0 ? active_raw - 1 : 0;
    const size_t queued = queue_size(&server->queue);
    const int workers_online = server->workers_started;
    int workers_busy = 0;
    for (int i = 0; i < server->workers_started; i++)
        workers_busy += atomic_load(&server->worker_busy[i]) ? 1 : 0;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    double uptime = (double)(now.tv_sec - server->started_at.tv_sec) +
                    (double)(now.tv_nsec - server->started_at.tv_nsec) / 1000000000.0;
    if (uptime < 0.0)
        uptime = 0.0;
    double average_latency_ms = completed == 0 ? 0.0 :
        ((double)latency_total_ns / (double)completed) / 1000000.0;

    int n = snprintf(body, sizeof(body),
        "{\"source\":\"m1\",\"uptimeSeconds\":%.3f,"
        "\"requestsTotal\":%llu,\"activeConnections\":%d,"
        "\"queueDepth\":%zu,\"queueCapacity\":%zu,\"avgLatencyMs\":%.3f,"
        "\"acceptor\":{\"workersOnline\":%d,\"workersBusy\":%d,"
        "\"scheduler\":\"%s\",\"workers\":[",
        uptime, (unsigned long long)total_requests, active, queued,
        server->queue.capacity, average_latency_ms, workers_online, workers_busy, scheduler);
    if (n < 0 || (size_t)n >= sizeof(body))
        return -1;
    used = (size_t)n;

    for (int i = 0; i < workers_online; i++) {
        int busy = atomic_load(&server->worker_busy[i]) ? 1 : 0;
        n = snprintf(body + used, sizeof(body) - used,
                     "%s{\"name\":\"WK-%02d\",\"busy\":%s,\"utilization\":%d}",
                     i == 0 ? "" : ",", i + 1, busy ? "true" : "false", busy ? 100 : 0);
        if (n < 0 || (size_t)n >= sizeof(body) - used)
            return -1;
        used += (size_t)n;
    }

    n = snprintf(body + used, sizeof(body) - used, "]}}\n");
    if (n < 0 || (size_t)n >= sizeof(body) - used)
        return -1;
    used += (size_t)n;

    char header[512];
    n = snprintf(header, sizeof(header),
                 "HTTP/1.1 200 OK\r\n"
                 "Content-Type: application/json; charset=utf-8\r\n"
                 "Cache-Control: no-store, no-cache, must-revalidate\r\n"
                 "Pragma: no-cache\r\n"
                 "X-Content-Type-Options: nosniff\r\n"
                 "Content-Length: %zu\r\n"
                 "Connection: close\r\n\r\n", used);
    if (n < 0 || (size_t)n >= sizeof(header) ||
        http_send_all(client_fd, header, (size_t)n) == -1)
        return -1;
    if (strcmp(method, "HEAD") != 0 && http_send_all(client_fd, body, used) == -1)
        return -1;
    return 0;
}

int http_handle_request(Server *server, HttpRequest *request)
{
    /* This endpoint is live M1 telemetry and intentionally bypasses M3 caching. */
    if (strcmp(request->path, "/api/metrics") == 0) {
        if (strcmp(request->method, "GET") != 0 && strcmp(request->method, "HEAD") != 0) {
            http_send_error(request->client_fd, 405, NULL, "Only GET and HEAD are supported.\n");
            return 0;
        }
        return serve_metrics_json(server, request->client_fd, request->method);
    }

    if (strncmp(request->path, "/cgi-bin/", 9) == 0) {
        int cgi_result = ipc_run_cgi(request, request->client_fd);
        if (cgi_result == 0) {
            http_send_error(request->client_fd, 503, NULL,
                            "CGI handler is not connected. Start the CGI module first.\n");
            return 0;
        }
        if (cgi_result < 0) {
            http_send_error(request->client_fd, 502, NULL, "CGI response failed.\n");
            return -1;
        }
        return 0;
    }

    if (strcmp(request->method, "GET") == 0) {
        int cache_result = ipc_try_cache(request, request->client_fd);
        if (cache_result == 1)
            return 0;
    }

    return serve_static_file(server, request, request->client_fd);
}
