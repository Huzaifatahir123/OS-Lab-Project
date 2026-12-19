# Member 2 — CGI Handlers (Huzaifa)

This folder is the Member 2 module. It uses the root-level `common.h` as the shared IPC contract. **Do not copy a second `common.h` into this folder and do not replace the root Makefile.**

## Features in this module

- A dispatcher thread reads fixed-size `CgiRequest` records from `/tmp/cgi_req_fifo`.
- A bounded request queue supports the fork-on-demand implementation.
- `K` CGI-monitor threads use a custom 256 KB stack in fork-on-demand mode.
- `max_cgi_procs` is a counting semaphore limiting concurrent script execution.
- `env_mtx` protects the CGI child/environment tracking table.
- CGI scripts run in isolated children created with `fork()` and `execve()`.
- `.sh` files are executed through `/bin/sh`; `.py` files through `/usr/bin/python3`; executable programs are invoked directly.
- Each script is limited to 5 seconds. The parent reaps the script with `waitpid()` and reports HTTP 504 on timeout.
- CGI output is normalized into HTTP response headers and body, then framed as `CgiResponseHeader + headers + body` on the inherited M1 response pipe (`MWS_CGI_OUT_FD`).
- Execution records are sent to `/tmp/cgi_log_fifo` using `CgiLogMessage`.
- The alternate pre-fork mode starts a warm pool of long-lived CGI service worker processes. The dispatcher distributes requests to those processes through private unnamed pipes. Each worker still launches the requested script in a separate child.

## Build

From the project root:

```bash
make -C cgi
```

To clean generated files:

```bash
make -C cgi clean
```

## Run modes

The module normally runs under `integration/group_launcher`, which passes the M1 response pipe descriptor in `MWS_CGI_OUT_FD`.

Fork-on-demand mode (default):

```bash
./cgi/cgi_server --root ./www --monitors 4 --mode fork-on-demand
```

Pre-forked warm worker pool:

```bash
./cgi/cgi_server --root ./www --monitors 4 --mode prefork
```

Standalone execution without `MWS_CGI_OUT_FD` is useful for process-startup testing, but M1 cannot receive the generated response unless the response pipe is supplied.

## Sample scripts

The package adds two examples beneath `www/cgi-bin/`:

- `/cgi-bin/hello.sh`
- `/cgi-bin/hello.py`

Run the complete group launcher and browse to one of those routes to test CGI execution.

## Integration contract

- M1 -> M2 named FIFO: `/tmp/cgi_req_fifo`, one `CgiRequest` record per request.
- M2 -> M1 unnamed pipe: inherited descriptor from `MWS_CGI_OUT_FD`; one `CgiResponseHeader`, followed by `headers_len` bytes and `body_len` bytes.
- M2 -> M3 named FIFO: `/tmp/cgi_log_fifo`, one `CgiLogMessage` record per execution.

All message structure definitions come from the same root `common.h`. Coordinate changes to that header with both other members.

## Proposal item still requiring xv6 integration

The proposal assigns Huzaifa `forklimit(int max_children)` to the xv6 kernel. This user-space package does not patch an unknown xv6 tree. Implement the syscall after the group confirms which xv6 source/version is being used.

## Notes

This is a course-project implementation, not a hardened production CGI service. Test only trusted local scripts. CGI processes receive a deliberately small environment rather than inheriting the full server environment.
