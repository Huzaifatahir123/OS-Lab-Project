#include "server.h"

#include <poll.h>

static atomic_int cache_response_fd = -1;
static atomic_int cgi_response_fd = -1;
static pthread_mutex_t cache_rpc_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t cgi_rpc_mtx = PTHREAD_MUTEX_INITIALIZER;

static int parse_fd_environment(const char *name)
{
    const char *value = getenv(name);
    if (value == NULL || *value == '\0')
        return -1;
    char *end = NULL;
    errno = 0;
    long fd = strtol(value, &end, 10);
    if (errno != 0 || end == value || *end != '\0' || fd < 0 || fd > INT_MAX)
        return -1;
    if (fcntl((int)fd, F_GETFD) == -1)
        return -1;
    return (int)fd;
}

void ipc_init_from_environment(void)
{
    cache_response_fd = parse_fd_environment("MWS_CACHE_RES_FD");
    cgi_response_fd = parse_fd_environment("MWS_CGI_OUT_FD");

    if (cache_response_fd >= 0)
        fcntl(cache_response_fd, F_SETFD, FD_CLOEXEC);
    if (cgi_response_fd >= 0)
        fcntl(cgi_response_fd, F_SETFD, FD_CLOEXEC);
}

void ipc_close(void)
{
    /* The pipe descriptors are inherited from the group launcher, not owned here. */
    cache_response_fd = -1;
    cgi_response_fd = -1;
}

static int write_fifo_record(const char *path, const void *record, size_t size)
{
    int fd = open(path, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd == -1)
        return -1;

    ssize_t written;
    do {
        written = write(fd, record, size);
    } while (written == -1 && errno == EINTR);

    int saved_errno = errno;
    close(fd);
    errno = saved_errno;
    return written == (ssize_t)size ? 0 : -1;
}

static int read_exact_timeout(int fd, void *buffer, size_t length, int timeout_ms)
{
    unsigned char *out = (unsigned char *)buffer;
    size_t received = 0;

    while (received < length) {
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = POLLIN | POLLHUP;
        pfd.revents = 0;
        int ready;
        do {
            ready = poll(&pfd, 1, timeout_ms);
        } while (ready == -1 && errno == EINTR);
        if (ready <= 0) {
            if (ready == 0)
                errno = ETIMEDOUT;
            return -1;
        }

        ssize_t n = read(fd, out + received, length - received);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN)
                continue;
            return -1;
        }
        if (n == 0) {
            errno = EPIPE;
            return -1;
        }
        received += (size_t)n;
    }
    return 0;
}

static const char *status_reason(uint32_t status)
{
    switch (status) {
    case 200: return "OK";
    case 201: return "Created";
    case 204: return "No Content";
    case 301: return "Moved Permanently";
    case 302: return "Found";
    case 400: return "Bad Request";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 429: return "Too Many Requests";
    case 500: return "Internal Server Error";
    case 502: return "Bad Gateway";
    case 503: return "Service Unavailable";
    case 504: return "Gateway Timeout";
    default: return "OK";
    }
}

static int send_pipe_response(int client_fd, uint32_t status,
                              uint32_t headers_len, uint64_t body_len,
                              int response_fd)
{
    if (headers_len > MWS_RESPONSE_HEADER_MAX || body_len > MWS_RESPONSE_BODY_MAX) {
        errno = EMSGSIZE;
        return -1;
    }

    char *headers = NULL;
    if (headers_len > 0) {
        headers = malloc((size_t)headers_len + 1);
        if (headers == NULL)
            return -1;
        if (read_exact_timeout(response_fd, headers, headers_len, MWS_IPC_TIMEOUT_MS) == -1) {
            free(headers);
            return -1;
        }
        headers[headers_len] = '\0';
    }

    char status_line[128];
    int line_len = snprintf(status_line, sizeof(status_line), "HTTP/1.1 %u %s\r\n",
                            status, status_reason(status));
    if (line_len < 0 || (size_t)line_len >= sizeof(status_line) ||
        http_send_all(client_fd, status_line, (size_t)line_len) == -1) {
        free(headers);
        return -1;
    }

    if (headers_len > 0 && http_send_all(client_fd, headers, headers_len) == -1) {
        free(headers);
        return -1;
    }
    free(headers);

    /* The IPC contract says headers_len excludes the final empty CRLF. */
    if (http_send_all(client_fd, "Connection: close\r\n\r\n", 21) == -1)
        return -1;

    unsigned char body_buffer[8192];
    uint64_t remaining = body_len;
    while (remaining > 0) {
        size_t chunk = remaining > sizeof(body_buffer) ? sizeof(body_buffer) : (size_t)remaining;
        if (read_exact_timeout(response_fd, body_buffer, chunk, MWS_IPC_TIMEOUT_MS) == -1)
            return -1;
        if (http_send_all(client_fd, body_buffer, chunk) == -1)
            return -1;
        remaining -= chunk;
    }
    return 0;
}

int ipc_try_cache(const HttpRequest *request, int client_fd)
{
    if (request == NULL || cache_response_fd < 0 || strcmp(request->method, "GET") != 0)
        return 0;

    pthread_mutex_lock(&cache_rpc_mtx);

    CacheLookupRequest message;
    memset(&message, 0, sizeof(message));
    message.request_id = request->request_id;
    message.client_fd_tag = (uint32_t)request->client_fd;
    snprintf(message.method, sizeof(message.method), "%s", request->method);
    snprintf(message.uri, sizeof(message.uri), "%s", request->path);

    int result = 0;
    if (write_fifo_record(MWS_CACHE_LOOKUP_FIFO, &message, sizeof(message)) == -1) {
        pthread_mutex_unlock(&cache_rpc_mtx);
        return 0;
    }

    CacheResponseHeader response;
    if (read_exact_timeout(cache_response_fd, &response, sizeof(response), MWS_IPC_TIMEOUT_MS) == -1) {
        /* Do not reuse a potentially desynchronized shared response pipe. */
        cache_response_fd = -1;
        pthread_mutex_unlock(&cache_rpc_mtx);
        return 0;
    }

    if (response.request_id != request->request_id) {
        cache_response_fd = -1;
        pthread_mutex_unlock(&cache_rpc_mtx);
        return 0;
    }

    if (response.cache_status == MWS_CACHE_HIT) {
        result = send_pipe_response(client_fd, response.http_status,
                                    response.headers_len, response.body_len,
                                    cache_response_fd) == 0 ? 1 : -1;
        if (result == -1)
            cache_response_fd = -1;
    } else if (response.cache_status != MWS_CACHE_MISS) {
        cache_response_fd = -1;
    }

    pthread_mutex_unlock(&cache_rpc_mtx);
    return result;
}

/* One reader drains each complete frame. Clients may finish out of order.
 * Stack records remain linked until the waiting worker takes ownership. */
typedef struct Pending {
    struct Pending *next;
    uint64_t id;
    CgiResponseHeader header;
    char *data;
} Pending;
static Pending *pending;
static pthread_cond_t changed=PTHREAD_COND_INITIALIZER;
static int reading;

static void receive_cgi(void) {
    CgiResponseHeader h;
    char *buf=NULL;
    if(read_exact_timeout(cgi_response_fd,&h,sizeof h,MWS_IPC_TIMEOUT_MS)==0 &&
       h.headers_len<=MWS_RESPONSE_HEADER_MAX && h.body_len<=MWS_RESPONSE_BODY_MAX) {
        size_t n=h.headers_len+h.body_len;
        buf=malloc(n+1);
        if(buf && read_exact_timeout(cgi_response_fd,buf,n,MWS_IPC_TIMEOUT_MS)<0) {
            free(buf);
            buf=NULL;
        }
    }
    pthread_mutex_lock(&cgi_rpc_mtx);
    if(!buf) cgi_response_fd=-1;
    else {
        for(Pending *p=pending;p;p=p->next)
            if(p->id==h.request_id && !p->data) {
                p->header=h;
                p->data=buf;
                buf=NULL;
                break;
            }
        free(buf);
    }
    reading=0;
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&cgi_rpc_mtx);
}

int ipc_run_cgi(const HttpRequest *request, int client_fd)
{
    if (request == NULL || cgi_response_fd < 0)
        return 0;
    if (request->body_len > MWS_CGI_BODY_MAX)
        return -1;

    pthread_mutex_lock(&cgi_rpc_mtx);

    CgiRequest message;
    memset(&message, 0, sizeof(message));
    message.request_id = request->request_id;
    message.client_fd_tag = (uint32_t)request->client_fd;
    message.body_len = (uint32_t)request->body_len;
    snprintf(message.method, sizeof(message.method), "%s", request->method);
    size_t script_length = strnlen(request->path, sizeof(request->path));
    if (script_length >= sizeof(message.script_path)) {
        pthread_mutex_unlock(&cgi_rpc_mtx);
        errno = ENAMETOOLONG;
        return -1;
    }
    memcpy(message.script_path, request->path, script_length + 1);
    snprintf(message.query_string, sizeof(message.query_string), "%s", request->query);
    snprintf(message.content_type, sizeof(message.content_type), "%s", request->content_type);
    if (request->body_len > 0)
        memcpy(message.body, request->body, request->body_len);

    if (write_fifo_record(MWS_CGI_REQUEST_FIFO, &message, sizeof(message)) == -1) {
        pthread_mutex_unlock(&cgi_rpc_mtx);
        return 0;
    }

    Pending mine={.id=message.request_id,.next=pending};
    pending=&mine;
    while(!mine.data && cgi_response_fd>=0) {
        if(reading) pthread_cond_wait(&changed,&cgi_rpc_mtx);
        else {
            reading=1;
            pthread_mutex_unlock(&cgi_rpc_mtx);
            receive_cgi();
            pthread_mutex_lock(&cgi_rpc_mtx);
        }
    }
    Pending **link=&pending;
    while(*link!=&mine) link=&(*link)->next;
    *link=mine.next;
    pthread_mutex_unlock(&cgi_rpc_mtx);
    if(!mine.data) return -1;
    CgiResponseHeader h=mine.header;
    char line[128];
    int n=snprintf(line,sizeof line,"HTTP/1.1 %u %s\r\n",h.http_status,status_reason(h.http_status));
    if(!http_send_all(client_fd,line,n) && !http_send_all(client_fd,mine.data,h.headers_len)
        && !http_send_all(client_fd,"Connection: close\r\n\r\n",21))
        (void)http_send_all(client_fd,mine.data+h.headers_len,h.body_len);
    free(mine.data);
    return 1;
}
