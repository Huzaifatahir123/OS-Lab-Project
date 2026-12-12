#include "server.h"

#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>

static int initialize_shared_limiter(SharedRateLimiter *shared)
{
    memset(shared, 0, sizeof(*shared));

    pthread_mutexattr_t attr;
    if (pthread_mutexattr_init(&attr) != 0)
        return -1;
    if (pthread_mutexattr_setpshared(&attr, PTHREAD_PROCESS_SHARED) != 0) {
        pthread_mutexattr_destroy(&attr);
        return -1;
    }
    if (pthread_mutex_init(&shared->lock, &attr) != 0) {
        pthread_mutexattr_destroy(&attr);
        return -1;
    }
    pthread_mutexattr_destroy(&attr);

    shared->version = MWS_PROTOCOL_VERSION;
    shared->struct_size = (uint32_t)sizeof(*shared);
    shared->entry_count = MWS_MAX_IP_ENTRIES;
    shared->max_requests_per_sec = 10;
    shared->burst_capacity = 20;
    shared->emergency_lockdown = 0;
    __sync_synchronize();
    shared->magic = MWS_SHM_MAGIC;
    return 0;
}

int rate_limiter_open(SharedRateLimiter **shared, int *shared_fd)
{
    if (shared == NULL || shared_fd == NULL) {
        errno = EINVAL;
        return -1;
    }
    *shared = NULL;
    *shared_fd = -1;

    int fd = shm_open(MWS_RATE_LIMITER_SHM, O_RDWR | O_CREAT, 0660);
    if (fd == -1)
        return -1;

    /* Serialize first-time setup so M1/M2/M3 cannot initialize the mutex twice. */
    if (flock(fd, LOCK_EX) == -1) {
        close(fd);
        return -1;
    }

    struct stat st;
    if (fstat(fd, &st) == -1) {
        flock(fd, LOCK_UN);
        close(fd);
        return -1;
    }

    if (st.st_size == 0) {
        if (ftruncate(fd, (off_t)sizeof(SharedRateLimiter)) == -1) {
            flock(fd, LOCK_UN);
            close(fd);
            return -1;
        }
    } else if ((size_t)st.st_size != sizeof(SharedRateLimiter)) {
        flock(fd, LOCK_UN);
        close(fd);
        errno = EPROTO;
        return -1;
    }

    void *mapping = mmap(NULL, sizeof(SharedRateLimiter), PROT_READ | PROT_WRITE,
                         MAP_SHARED, fd, 0);
    if (mapping == MAP_FAILED) {
        flock(fd, LOCK_UN);
        close(fd);
        return -1;
    }

    SharedRateLimiter *state = (SharedRateLimiter *)mapping;
    if (state->magic == 0) {
        if (initialize_shared_limiter(state) == -1) {
            munmap(mapping, sizeof(SharedRateLimiter));
            flock(fd, LOCK_UN);
            close(fd);
            errno = EINVAL;
            return -1;
        }
    } else if (state->magic != MWS_SHM_MAGIC ||
               state->version != MWS_PROTOCOL_VERSION ||
               state->struct_size != sizeof(SharedRateLimiter)) {
        munmap(mapping, sizeof(SharedRateLimiter));
        flock(fd, LOCK_UN);
        close(fd);
        errno = EPROTO;
        return -1;
    }

    flock(fd, LOCK_UN);
    *shared = state;
    *shared_fd = fd;
    return 0;
}

int rate_limiter_is_blocked(SharedRateLimiter *shared, const char *ip)
{
    if (shared == NULL || ip == NULL)
        return 0;

    int blocked = 0;
    uint64_t now = (uint64_t)time(NULL);

    if (pthread_mutex_lock(&shared->lock) != 0)
        return 0;

    if (shared->emergency_lockdown != 0) {
        blocked = 1;
    } else {
        for (uint32_t i = 0; i < shared->entry_count && i < MWS_MAX_IP_ENTRIES; i++) {
            IpRateEntry *entry = &shared->entries[i];
            if (!entry->in_use || strncmp(entry->ip, ip, MWS_IP_LEN) != 0)
                continue;
            if (entry->is_banned) {
                if (entry->ban_until_epoch_sec == 0 || entry->ban_until_epoch_sec > now) {
                    blocked = 1;
                } else {
                    entry->is_banned = 0;
                    entry->ban_until_epoch_sec = 0;
                }
            }
            break;
        }
    }

    pthread_mutex_unlock(&shared->lock);
    return blocked;
}

void rate_limiter_close(SharedRateLimiter *shared, int shared_fd)
{
    if (shared != NULL)
        munmap(shared, sizeof(SharedRateLimiter));
    if (shared_fd >= 0)
        close(shared_fd);
}
