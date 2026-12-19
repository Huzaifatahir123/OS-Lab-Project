#include "cache.h"

#include <time.h>

static uint64_t monotonic_now_ns(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000000000ULL + (uint64_t)now.tv_nsec;
}

static int find_or_allocate_entry(SharedRateLimiter *shared, const char *ip,
                                  uint64_t now_ns, uint64_t now_epoch,
                                  IpRateEntry **result)
{
    IpRateEntry *free_entry = NULL;
    for (uint32_t i = 0; i < shared->entry_count && i < MWS_MAX_IP_ENTRIES; i++) {
        IpRateEntry *entry = &shared->entries[i];
        if (entry->in_use && strncmp(entry->ip, ip, MWS_IP_LEN) == 0) {
            *result = entry;
            return 0;
        }
        if (!entry->in_use && free_entry == NULL)
            free_entry = entry;
    }
    if (free_entry == NULL) {
        errno = ENOSPC;
        return -1;
    }
    memset(free_entry, 0, sizeof(*free_entry));
    snprintf(free_entry->ip, sizeof(free_entry->ip), "%s", ip);
    free_entry->in_use = 1;
    free_entry->tokens_milli = (uint64_t)shared->burst_capacity * MWS_TOKEN_SCALE;
    free_entry->last_refill_mono_ns = now_ns;
    free_entry->last_seen_mono_ns = now_ns;
    free_entry->window_start_mono_ns = now_ns;
    free_entry->ban_until_epoch_sec = 0;
    (void)now_epoch;
    *result = free_entry;
    return 0;
}

/*
 * Returns 1 when allowed, 0 when blocked, and -1 on a synchronization/error
 * condition. A depleted bucket is temporarily banned for 60 seconds; this is
 * a deliberately visible teaching-project policy and can be tuned later.
 */
int mws_rate_limiter_consume(SharedRateLimiter *shared, const char *ip,
                             uint64_t token_cost_milli)
{
    if (shared == NULL || ip == NULL || ip[0] == '\0' || token_cost_milli == 0) {
        errno = EINVAL;
        return -1;
    }
    uint64_t now_ns = monotonic_now_ns();
    uint64_t now_epoch = (uint64_t)time(NULL);
    if (pthread_mutex_lock(&shared->lock) != 0)
        return -1;

    if (shared->emergency_lockdown) {
        pthread_mutex_unlock(&shared->lock);
        return 0;
    }

    IpRateEntry *entry = NULL;
    if (find_or_allocate_entry(shared, ip, now_ns, now_epoch, &entry) == -1) {
        pthread_mutex_unlock(&shared->lock);
        return 0;
    }

    if (entry->is_banned &&
        (entry->ban_until_epoch_sec == 0 || entry->ban_until_epoch_sec > now_epoch)) {
        entry->blocked_requests++;
        entry->last_seen_mono_ns = now_ns;
        pthread_mutex_unlock(&shared->lock);
        return 0;
    }
    if (entry->is_banned) {
        entry->is_banned = 0;
        entry->ban_until_epoch_sec = 0;
    }

    uint64_t elapsed = now_ns >= entry->last_refill_mono_ns
                     ? now_ns - entry->last_refill_mono_ns : 0;
    uint64_t rate = shared->max_requests_per_sec ? shared->max_requests_per_sec : 1;
    uint64_t refill = (elapsed * rate * MWS_TOKEN_SCALE) / 1000000000ULL;
    uint64_t capacity = (uint64_t)(shared->burst_capacity ? shared->burst_capacity : 1) * MWS_TOKEN_SCALE;
    if (refill > 0) {
        entry->tokens_milli = entry->tokens_milli + refill > capacity
                            ? capacity : entry->tokens_milli + refill;
        entry->last_refill_mono_ns = now_ns;
    }

    entry->last_seen_mono_ns = now_ns;
    if (now_ns - entry->window_start_mono_ns >= 1000000000ULL) {
        entry->window_start_mono_ns = now_ns;
        entry->window_requests = 0;
    }
    entry->window_requests++;
    entry->total_requests++;

    if (entry->tokens_milli < token_cost_milli) {
        entry->blocked_requests++;
        entry->is_banned = 1;
        entry->ban_until_epoch_sec = now_epoch + 60;
        pthread_mutex_unlock(&shared->lock);
        return 0;
    }

    entry->tokens_milli -= token_cost_milli;
    pthread_mutex_unlock(&shared->lock);
    return 1;
}
