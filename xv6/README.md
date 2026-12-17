# Member 1 xv6 syscall — pending source-tree integration

Required user API from the proposal:

```c
int netstats(int *active_conns, int *queued_reqs);
```

This cannot safely be implemented as a drop-in file without seeing the exact xv6 variant and repository. xv6-public (x86) and xv6-riscv differ in syscall dispatch, user stubs, process structures, and kernel APIs. The intended behavior is to return current server/network metrics through kernel-maintained counters, not to inspect Linux process state from xv6.

When the group's xv6 tree is available, inspect its syscall dispatch and existing process/FD accounting first. Then add the syscall number, kernel entry point, user declaration/stub, and the kernel-maintained counters required by the proposal. Do not add Linux pthread, semaphore, or POSIX shared-memory code to xv6.
