#include "cache.h"

uint64_t mws_cache_now_ns(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000000000ULL + (uint64_t)now.tv_nsec;
}

unsigned long mws_cache_hash(const char *text)
{
    unsigned long hash = 5381UL;
    for (const unsigned char *p = (const unsigned char *)text; *p; p++)
        hash = ((hash << 5) + hash) ^ *p;
    return hash % MWS_CACHE_BUCKETS;
}

static void free_entry(MwsCacheEntry *entry)
{
    if (entry == NULL)
        return;
    free(entry->headers);
    free(entry->body);
    free(entry);
}

int mws_cache_get(MwsCacheServer *server, const char *uri,
                  char **headers, uint32_t *headers_len,
                  unsigned char **body, uint64_t *body_len)
{
    if (server == NULL || uri == NULL || headers == NULL || headers_len == NULL ||
        body == NULL || body_len == NULL)
        return -1;

    *headers = NULL;
    *body = NULL;
    *headers_len = 0;
    *body_len = 0;

    unsigned long bucket = mws_cache_hash(uri);
    pthread_rwlock_wrlock(&server->cache_mtx);
    for (MwsCacheEntry *entry = server->buckets[bucket]; entry != NULL; entry = entry->next) {
        if (strcmp(entry->uri, uri) != 0)
            continue;
        char *header_copy = malloc(entry->headers_len + 1U);
        unsigned char *body_copy = entry->body_len ? malloc((size_t)entry->body_len) : NULL;
        if (header_copy == NULL || (entry->body_len && body_copy == NULL)) {
            free(header_copy);
            free(body_copy);
            pthread_rwlock_unlock(&server->cache_mtx);
            return -1;
        }
        memcpy(header_copy, entry->headers, entry->headers_len);
        header_copy[entry->headers_len] = '\0';
        if (entry->body_len)
            memcpy(body_copy, entry->body, (size_t)entry->body_len);
        entry->frequency++;
        entry->last_access_ns = mws_cache_now_ns();
        *headers = header_copy;
        *headers_len = entry->headers_len;
        *body = body_copy;
        *body_len = entry->body_len;
        pthread_rwlock_unlock(&server->cache_mtx);
        return 1;
    }
    pthread_rwlock_unlock(&server->cache_mtx);
    return 0;
}

int mws_cache_insert(MwsCacheServer *server, const char *uri,
                     const char *headers, uint32_t headers_len,
                     const unsigned char *body, uint64_t body_len)
{
    if (server == NULL || uri == NULL || headers == NULL ||
        (body_len > 0 && body == NULL) || body_len > MWS_CACHE_MAX_OBJECT)
        return -1;

    size_t uri_len = strlen(uri);
    size_t total = uri_len + (size_t)headers_len + (size_t)body_len;
    if (total > server->max_cache_bytes)
        return 0;

    MwsCacheEntry *fresh = calloc(1, sizeof(*fresh));
    if (fresh == NULL)
        return -1;
    snprintf(fresh->uri, sizeof(fresh->uri), "%s", uri);
    fresh->headers = malloc((size_t)headers_len + 1U);
    fresh->body = body_len ? malloc((size_t)body_len) : NULL;
    if (fresh->headers == NULL || (body_len && fresh->body == NULL)) {
        free_entry(fresh);
        return -1;
    }
    memcpy(fresh->headers, headers, headers_len);
    fresh->headers[headers_len] = '\0';
    if (body_len)
        memcpy(fresh->body, body, (size_t)body_len);
    fresh->headers_len = headers_len;
    fresh->body_len = body_len;
    fresh->frequency = 1;
    fresh->last_access_ns = mws_cache_now_ns();

    unsigned long bucket = mws_cache_hash(uri);
    pthread_rwlock_wrlock(&server->cache_mtx);
    MwsCacheEntry **link = &server->buckets[bucket];
    while (*link != NULL) {
        if (strcmp((*link)->uri, uri) == 0) {
            MwsCacheEntry *old = *link;
            *link = old->next;
            server->current_cache_bytes -= strlen(old->uri) + old->headers_len + (size_t)old->body_len;
            free_entry(old);
            break;
        }
        link = &(*link)->next;
    }
    fresh->next = server->buckets[bucket];
    server->buckets[bucket] = fresh;
    server->current_cache_bytes += total;
    pthread_rwlock_unlock(&server->cache_mtx);
    return 0;
}

void mws_cache_evict_if_needed(MwsCacheServer *server)
{
    if (server == NULL)
        return;

    for (;;) {
        pthread_rwlock_wrlock(&server->cache_mtx);
        if (server->current_cache_bytes <= server->max_cache_bytes) {
            pthread_rwlock_unlock(&server->cache_mtx);
            return;
        }

        MwsCacheEntry *victim = NULL;
        MwsCacheEntry **victim_link = NULL;
        uint64_t best_value = UINT64_MAX;
        for (size_t i = 0; i < MWS_CACHE_BUCKETS; i++) {
            MwsCacheEntry **link = &server->buckets[i];
            while (*link != NULL) {
                MwsCacheEntry *entry = *link;
                uint64_t score = server->eviction_policy == MWS_EVICT_LFU
                               ? entry->frequency : entry->last_access_ns;
                if (victim == NULL || score < best_value) {
                    victim = entry;
                    victim_link = link;
                    best_value = score;
                }
                link = &entry->next;
            }
        }
        if (victim == NULL || victim_link == NULL) {
            pthread_rwlock_unlock(&server->cache_mtx);
            return;
        }
        *victim_link = victim->next;
        server->current_cache_bytes -= strlen(victim->uri) + victim->headers_len + (size_t)victim->body_len;
        pthread_rwlock_unlock(&server->cache_mtx);
        free_entry(victim);

        if (sem_wait(&server->stats_sem) == 0) {
            server->stats.evictions++;
            sem_post(&server->stats_sem);
        }
    }
}

void mws_cache_clear(MwsCacheServer *server)
{
    if (server == NULL)
        return;
    pthread_rwlock_wrlock(&server->cache_mtx);
    for (size_t i = 0; i < MWS_CACHE_BUCKETS; i++) {
        MwsCacheEntry *entry = server->buckets[i];
        server->buckets[i] = NULL;
        while (entry != NULL) {
            MwsCacheEntry *next = entry->next;
            free_entry(entry);
            entry = next;
        }
    }
    server->current_cache_bytes = 0;
    pthread_rwlock_unlock(&server->cache_mtx);
}
