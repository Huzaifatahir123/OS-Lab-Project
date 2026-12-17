#include "server.h"

int cgi_queue_init(CgiRequestQueue *queue)
{
    if (queue == NULL) {
        errno = EINVAL;
        return -1;
    }
    memset(queue, 0, sizeof(*queue));
    if (pthread_mutex_init(&queue->mutex, NULL) != 0)
        return -1;
    if (pthread_cond_init(&queue->not_empty, NULL) != 0) {
        pthread_mutex_destroy(&queue->mutex);
        return -1;
    }
    if (pthread_cond_init(&queue->not_full, NULL) != 0) {
        pthread_cond_destroy(&queue->not_empty);
        pthread_mutex_destroy(&queue->mutex);
        return -1;
    }
    return 0;
}

int cgi_queue_push(CgiRequestQueue *queue, const CgiRequest *request)
{
    if (queue == NULL || request == NULL)
        return -1;
    pthread_mutex_lock(&queue->mutex);
    while (queue->count == MWS_CGI_QUEUE_CAPACITY && !queue->stopping)
        pthread_cond_wait(&queue->not_full, &queue->mutex);
    if (queue->stopping) {
        pthread_mutex_unlock(&queue->mutex);
        errno = ECANCELED;
        return -1;
    }
    size_t tail = (queue->head + queue->count) % MWS_CGI_QUEUE_CAPACITY;
    queue->items[tail] = *request;
    queue->count++;
    pthread_cond_signal(&queue->not_empty);
    pthread_mutex_unlock(&queue->mutex);
    return 0;
}

int cgi_queue_pop(CgiRequestQueue *queue, CgiRequest *request)
{
    if (queue == NULL || request == NULL)
        return -1;
    pthread_mutex_lock(&queue->mutex);
    while (queue->count == 0 && !queue->stopping)
        pthread_cond_wait(&queue->not_empty, &queue->mutex);
    if (queue->count == 0 && queue->stopping) {
        pthread_mutex_unlock(&queue->mutex);
        return 0;
    }
    *request = queue->items[queue->head];
    queue->head = (queue->head + 1) % MWS_CGI_QUEUE_CAPACITY;
    queue->count--;
    pthread_cond_signal(&queue->not_full);
    pthread_mutex_unlock(&queue->mutex);
    return 1;
}

void cgi_queue_stop(CgiRequestQueue *queue)
{
    if (queue == NULL)
        return;
    pthread_mutex_lock(&queue->mutex);
    queue->stopping = 1;
    pthread_cond_broadcast(&queue->not_empty);
    pthread_cond_broadcast(&queue->not_full);
    pthread_mutex_unlock(&queue->mutex);
}

void cgi_queue_destroy(CgiRequestQueue *queue)
{
    if (queue == NULL)
        return;
    pthread_cond_destroy(&queue->not_full);
    pthread_cond_destroy(&queue->not_empty);
    pthread_mutex_destroy(&queue->mutex);
}
