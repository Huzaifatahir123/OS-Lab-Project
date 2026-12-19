#ifndef LIVE_H
#define LIVE_H
#include <sys/mman.h>
#include <stdatomic.h>
#include <unistd.h>
#include <stdlib.h>
#include <fcntl.h>

/* A private, inherited mapping per launch. Only lock-free Linux x86-64 atomics. */
typedef struct {
    atomic_int cgi, cache, warm, lfu, applied, flush;
    atomic_int pid[32];
    atomic_ulong hits, misses, evictions, bytes, capacity, logs;
    atomic_ulong executions, timeouts, duration;
    atomic_int status, code;
    char script[256];
    atomic_flag writing;
} Live;
extern Live *live;
static inline void live_attach(void) {
    char *value = getenv("MWS_LIVE_FD");
    if (!value) return;
    int fd = atoi(value);
    live = mmap(NULL,sizeof *live,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
    if (live == MAP_FAILED) { perror("live mmap"); exit(1); }
    close(fd);
}
static inline void live_lock(void) {
    while (atomic_flag_test_and_set(&live->writing)) sched_yield();
}
static inline void live_unlock(void) { atomic_flag_clear(&live->writing); }
#endif
