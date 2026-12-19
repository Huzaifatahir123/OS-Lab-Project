#include "server.h"

static int wait_semaphore(sem_t *sem)
{
    while (sem_wait(sem) == -1) {
        if (errno != EINTR)
            return -1;
    }
    return 0;
}

int queue_init(RequestQueue *queue, size_t capacity, MwsSchedulingPolicy policy)
{
    if (queue == NULL || capacity == 0 || capacity > MWS_QUEUE_CAPACITY) {
        errno = EINVAL;
        return -1;
    }

    memset(queue, 0, sizeof(*queue));
    queue->capacity = capacity;
    queue->policy = policy;

    if (sem_init(&queue->empty_slots, 0, (unsigned int)capacity) == -1)
        return -1;
    if (sem_init(&queue->filled_slots, 0, 0) == -1) {
        sem_destroy(&queue->empty_slots);
        return -1;
    }
    if (pthread_mutex_init(&queue->queue_mtx, NULL) != 0) {
        sem_destroy(&queue->filled_slots);
        sem_destroy(&queue->empty_slots);
        errno = EINVAL;
        return -1;
    }
    return 0;
}

int queue_push(RequestQueue *queue, const HttpRequest *request)
{
    if (queue == NULL || request == NULL)
        return -1;
    if (wait_semaphore(&queue->empty_slots) == -1)
        return -1;

    if (pthread_mutex_lock(&queue->queue_mtx) != 0) {
        sem_post(&queue->empty_slots);
        return -1;
    }

    if (queue->stopping) {
        pthread_mutex_unlock(&queue->queue_mtx);
        sem_post(&queue->empty_slots);
        errno = ECANCELED;
        return -1;
    }

    size_t insert_at = (queue->head + queue->count) % queue->capacity;

    if (queue->policy == MWS_SCHED_SRPT) {
        /* Keep the ring sorted by estimated response size. Ties stay FIFO. */
        size_t position = queue->count;
        while (position > 0) {
            size_t previous = (queue->head + position - 1) % queue->capacity;
            if (queue->items[previous].estimated_bytes <= request->estimated_bytes)
                break;
            size_t current = (queue->head + position) % queue->capacity;
            queue->items[current] = queue->items[previous];
            position--;
        }
        insert_at = (queue->head + position) % queue->capacity;
    }

    queue->items[insert_at] = *request;
    queue->count++;
    pthread_mutex_unlock(&queue->queue_mtx);
    sem_post(&queue->filled_slots);
    return 0;
}

int queue_pop(RequestQueue *queue, HttpRequest *request)
{
    if (queue == NULL || request == NULL)
        return -1;
    if (wait_semaphore(&queue->filled_slots) == -1)
        return -1;

    pthread_mutex_lock(&queue->queue_mtx);
    if (queue->count == 0 && queue->stopping) {
        pthread_mutex_unlock(&queue->queue_mtx);
        return 0;
    }
    if (queue->count == 0) {
        pthread_mutex_unlock(&queue->queue_mtx);
        return -1;
    }

    *request = queue->items[queue->head];
    queue->head = (queue->head + 1) % queue->capacity;
    queue->count--;
    pthread_mutex_unlock(&queue->queue_mtx);
    sem_post(&queue->empty_slots);
    return 1;
}

void queue_stop(RequestQueue *queue)
{
    if (queue == NULL)
        return;
    pthread_mutex_lock(&queue->queue_mtx);
    queue->stopping = 1;
    pthread_mutex_unlock(&queue->queue_mtx);
}

void queue_destroy(RequestQueue *queue)
{
    if (queue == NULL)
        return;
    pthread_mutex_destroy(&queue->queue_mtx);
    sem_destroy(&queue->filled_slots);
    sem_destroy(&queue->empty_slots);
}

size_t queue_size(RequestQueue *queue)
{
    size_t count;
    pthread_mutex_lock(&queue->queue_mtx);
    count = queue->count;
    pthread_mutex_unlock(&queue->queue_mtx);
    return count;
}
