# Member 3 — Cache & Statistics (Hanzla)

Copy these files into the existing repository's `cache/` directory. This module uses the repository's root-level `common.h` exactly as committed by the group. **Do not replace `common.h`** and do not replace the root `Makefile`.

## Responsibilities implemented here

- In-memory hash-table cache keyed by URI for GET requests.
- LRU and LFU eviction selection (`--eviction lru|lfu`).
- `cache_mtx` is a POSIX reader-writer lock protecting the hash table.
- `stats_sem` is a binary semaphore protecting live metrics.
- One cache-lookup thread reads `/tmp/cache_lookup` and replies over the inherited cache response pipe.
- One eviction/statistics thread processes CGI logs, runs eviction, reports metrics, and attempts `SCHED_FIFO` scheduling at a high priority. If the OS denies real-time scheduling, the thread falls back to normal scheduling and prints a notice.
- Cache snapshot persistence uses an `mmap()`-backed file (default `cache/cache_snapshot.bin`).
- The IP reputation snapshot uses an `mmap()`-backed `RateLimiterDiskState` file (default `cache/rate_limiter_state.bin`).
- The module attaches to M1's existing POSIX shared-memory object `/mini_web_rate_limiter`; it **does not initialize the shared mutex**.
- `SIGUSR1` asks the maintenance thread to flush the cache and rate-limit snapshots and reset live statistics without stopping the server.
- CGI run records are read from `/tmp/cgi_log_fifo` using `CgiLogMessage`.
- A background log-archiver child is created with `fork()` + `exec()` at startup. The maintenance thread sends periodic statistics records to it over an unnamed pipe; it appends and syncs them to `cache/server_stats.log`.

## Build

Run from this directory:

```bash
make
```

Or from the project root:

```bash
make -C cache
```

This builds both `cache_server` and the separate `log_archiver` executable. The server locates and starts `log_archiver` beside its own executable at startup. Do not move one executable without the other. The generated `cache/server_stats.log` is ignored by Git.

## Standalone startup

The cache service expects M1's response-pipe writer FD via `MWS_CACHE_RES_FD`. Without it, this executable can start and warm its local cache, but cannot return cache hits to M1.

```bash
./cache/cache_server --root ./www --max-mb 8 --eviction lru
```

Choose LFU for the comparison run:

```bash
./cache/cache_server --root ./www --max-mb 8 --eviction lfu
```

Send `SIGUSR1` to the cache server process to flush persisted snapshots and reset its live counters. Stop with Ctrl+C or SIGTERM.

## Cache miss/hit behavior with current M1 contract

The current `CacheLookupRequest` only supplies method and URI. On a MISS, M3 tries to read a safe static file from `--root`, warms the in-memory cache, and returns a MISS response to M1. M1 then serves the original file. A subsequent GET for the same URI returns a HIT with the cached HTTP header fields and body. This is intentionally a first-step integration approach; it avoids inventing an INSERT message not defined in the existing `common.h`.

## Exact IPC contract

- M1 -> M3 named FIFO: `/tmp/cache_lookup`, one `CacheLookupRequest` per record.
- M3 -> M1 unnamed pipe: write one `CacheResponseHeader`, then exactly `headers_len` header bytes, then exactly `body_len` body bytes. The writer descriptor is provided through `MWS_CACHE_RES_FD`.
- M2 -> M3 named FIFO: `/tmp/cgi_log_fifo`, one `CgiLogMessage` per record.

## Rate limiter integration status

This package provides `mws_rate_limiter_consume()` in `rate_limit.c` and persistence of the shared `RateLimiterDiskState`. However, the current M1 code only checks whether an IP is already banned or lockdown is active; it does not yet call `mws_rate_limiter_consume()` for every accepted client. The existing `CacheLookupRequest` and `CgiRequest` also do not carry the client IP. Therefore, per-IP token accounting is **not fully active until M1 adds the integration call**.

Suggested M1 integration when the group is ready:

1. Add the prototype from `cache/rate_limit.c` to a small shared header (or `acceptor/server.h`).
2. Add `cache/rate_limit.c` to the root M1 Makefile link sources.
3. In `acceptor.c`, after `accept()` and before queueing, call:

```c
if (mws_rate_limiter_consume(server->rate_limiter,
                             request.client_ip,
                             MWS_NORMAL_REQUEST_COST) == 0) {
    http_send_error(client_fd, 429, NULL, "Rate limit exceeded.\\n");
    close(client_fd);
    atomic_fetch_sub(&server->active_connections, 1);
    continue;
}
```

A later enhancement can charge `MWS_CGI_REQUEST_COST` for CGI routes once the request path has been parsed. Coordinate this shared change with Shahmeer before merging it.

## xv6 syscall

The proposal separately assigns `cachestat(struct sys_mem_info *info)` to Hanzla. That syscall is a kernel-source modification and is not included here because xv6-public and xv6-riscv have different syscall plumbing. Implement it only after the team identifies the exact xv6 source tree.

## Runtime files

`cache_snapshot.bin` and `rate_limiter_state.bin` are generated persistence files. Add these to the repository `.gitignore`; do not commit the runtime snapshots.

## Safety/limitations

- This is a course-project cache service, not a production-grade cache.
- Cache entries are keyed by URI and intended for static GET resources.
- Changing a file under `www/` does not automatically invalidate an existing cached entry; restart with a clean snapshot or add invalidation/versioning before using mutable content.
- High-priority SCHED_FIFO scheduling may require root/CAP_SYS_NICE. Fallback is reported.


## Background log archiver

`cache_server` starts `log_archiver` beside its executable using `fork()` and `exec()`. The maintenance thread periodically snapshots the current counters into an unnamed pipe; the archiver reads fixed-size records and appends them to `cache/server_stats.log`, syncing each record. The server closes the pipe during shutdown and waits for the archiver child. The generated log is ignored by Git.
