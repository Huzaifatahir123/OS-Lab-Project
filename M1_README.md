# Mini Web Request Server — Member 1 (Shahmeer)

This folder contains the Linux user-space implementation for **Member 1: Acceptor & Thread Pool**. It is intentionally limited to Shahmeer's responsibilities. Huzaifa's CGI execution engine and Hanzla's cache engine are not implemented here; this module communicates with them through the structures and FIFO/pipe contracts in `common.h`.

## Source layout

```text
mini-web-request-server/
├── common.h
├── Makefile
├── acceptor/
│   ├── main.c
│   ├── watchdog.c
│   ├── acceptor.c
│   ├── worker.c
│   ├── request_queue.c
│   ├── http.c
│   ├── ipc.c
│   ├── rate_limiter.c
│   └── server.h
├── www/
│   └── index.html
└── xv6/
    └── README.md
```

## Included features

- TCP listener on a configurable port.
- Dedicated detached acceptor thread and a configurable pool of joinable workers.
- Bounded ring request queue protected by `empty_slots`, `filled_slots`, and `queue_mtx`.
- FIFO and SRPT/Smallest-File-First request scheduling (`--scheduler fifo|srpt`).
- Basic HTTP/1.1 GET and HEAD static-file handling.
- Path canonicalization to prevent requests from escaping the document root.
- Graceful SIGINT/SIGTERM shutdown, including acceptor wake-up and worker joining.
- Watchdog parent process using `fork()` + `exec()` to start/restart the listener.
- Optional cache and CGI IPC calls using `common.h` message structures.
- POSIX shared-memory blacklist check immediately after `accept()`. A blocked client receives HTTP 429 before it is queued.

## Build on Ubuntu

From the project root in VS Code's integrated terminal:

```bash
make
```

If GCC or Make is missing:

```bash
sudo apt update
sudo apt install build-essential
```

## Run

```bash
./mws --port 8080 --root ./www --workers 4 --scheduler fifo
```

Open this address in Firefox on the Ubuntu VM:

```text
http://127.0.0.1:8080/
```

Try the other scheduling policy:

```bash
./mws --port 8080 --root ./www --workers 4 --scheduler srpt
```

Stop with `Ctrl+C`. The watchdog and listener should both exit cleanly.

The SRPT mode estimates service size from the static file size. CGI requests receive a fixed estimate of 1 MiB. This is the project's Smallest-File-First approximation, not a true measurement of remaining CPU execution time.

## IPC integration contract

This M1 module uses the message structures already defined in `common.h`:

- M1 → M3: `/tmp/cache_lookup` (`CacheLookupRequest`)
- M3 → M1: inherited unnamed pipe descriptor supplied through `MWS_CACHE_RES_FD`
- M1 → M2: `/tmp/cgi_req_fifo` (`CgiRequest`)
- M2 → M1: inherited unnamed pipe descriptor supplied through `MWS_CGI_OUT_FD`

The two response pipe descriptors must be created by the eventual group launcher and inherited by the service processes. They are deliberately optional at this stage: static-file requests work without Huzaifa's and Hanzla's services being present. A `/cgi-bin/` request receives HTTP 503 until the CGI module and its response pipe are connected. Cache lookups are skipped when the cache response pipe is not configured.

For each IPC response, the producer must write one complete response header followed by exactly `headers_len` raw header-field bytes and then exactly `body_len` body bytes. `headers_len` must exclude the final empty CRLF; the header fields should include `Content-Length` and `Content-Type` where appropriate. Keep each response header and its payload together in the same response order. The current M1 bridge serializes calls on each response pipe to prevent worker threads from consuming one another's responses; this is a safe first integration point but limits concurrent cache/CGI RPC throughput. The group can replace this with a request-ID dispatcher when all three modules are ready.

The producer side must ensure the fixed-size FIFO records are read in full. The FIFO request structures fit within Linux `PIPE_BUF`; M1 writes each complete record in one `write()` call.

## Shared-memory rate limiter

M1 opens `/mini_web_rate_limiter` using `shm_open()` and maps `SharedRateLimiter`. If the object does not exist yet, M1 creates and initializes it with a process-shared mutex and default dashboard settings (10 requests/sec, burst 20). Hanzla's module must attach to this same object and must not initialize the mutex again. If an IP entry is marked banned, or emergency lockdown is enabled, M1 rejects that client with HTTP 429 immediately after `accept()`.

The persistent disk snapshot (`RateLimiterDiskState`) is not written by M1; persistence and rate-window/token updates belong to the shared feature implementation coordinated with Hanzla.

## xv6 `netstats` syscall

The Linux M1 server above is separate from the xv6 kernel tree. The proposal assigns Shahmeer:

```c
netstats(int *active_conns, int *queued_reqs)
```

That syscall still needs to be added to the exact xv6 source tree used by the group. xv6-public and xv6-riscv use different syscall tables and kernel files, so do not paste a patch into an unknown version. Once the group adds its xv6 folder/repository, inspect its `syscall.c`, `syscall.h`, `user.h`, `usys.S`/`usys.pl`, and process/network bookkeeping before implementing this syscall.

## Known first-milestone scope

- This accepts one HTTP request per TCP connection and sends `Connection: close`; HTTP keep-alive/pipelining is not implemented yet.
- CGI POST bodies are limited by `MWS_CGI_BODY_MAX` in `common.h` (currently 2048 bytes).
- Rate limiting checks the shared blacklist and emergency lockdown. Hanzla owns token refill, request-rate aggregation, and disk persistence.
- The actual live GUI dashboard is a group-level feature, not implemented by this M1 module.
