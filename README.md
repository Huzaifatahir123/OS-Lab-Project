# Mini Web Request Server • B15

CS325L • BSCSev-V-B • [Group repository](https://github.com/Huzaifatahir123/OS-Lab-Project)

| Member | Registration | Source | Responsibility |
|---|---|---|---|
| Shahmeer | 242821 | module1-242821 | Acceptor, request queue and workers |
| Huzaifa | 242728 | module2-242728 | CGI execution and monitoring |
| Hanzla | 242689 | module3-242689 | Cache, statistics and persistence |

## Run on Ubuntu

Use a fresh checkout on a Linux filesystem. A VMware shared folder may not support Unix symlinks, so extract the ZIP under your Ubuntu home directory. Use GCC, GNU Make, Python 3, Bash and a browser. Run as an ordinary user from the repository root. Only run one instance because the FIFO paths and limiter are shared.

    make -B group
    ./integration/group_launcher 8081 fifo

Open http://127.0.0.1:8081/ locally. Stop with Ctrl+C. To start in the other modes, run

    CGI_MODE=prefork EVICTION=lfu ./integration/group_launcher 8081 srpt

The root Makefile creates local aliases acceptor, cgi and cache pointing to the three registration-number folders. It delegates to integration/linux.mk. All source is in the numbered folders. Use only trusted CGI programs. The development server and its controls are for a local lab.

## Verification

In a second terminal from the same directory, with no other client sending application requests, run

    python3 integration/check.py 8081

The check issues 50 static GETs and eight CGI queries across two modes. It temporarily changes the token rate and restores it afterward. For a combined build, test and browser launch on a stopped system, run bash integration/run.sh instead of the separate commands. See integration/Linux.md for control behavior and recovery. The API is GET /api/metrics. Metrics and control requests do not increase the application request counter.

## Optional Qt window

With Qt 6 development files, Qt WebEngine Widgets and qmake6 installed, run make qt and then ./build/MWS in a second terminal while the group is running. Each tab selects a section of the same dashboard. The native wrapper needs a Qt-equipped lab-machine test. Firefox was used for the Ubuntu demonstration.

## Evidence and boundaries

- report/B15-Report.pdf contains the architecture, module chapters, integration tests and team roles. Screenshots are in report/screens.
- graphs/ contains the benchmark harness, CSV data and graphs. Read graphs/README.md before comparing results.
- extra-feature/ describes the mapped rate limiter and its cross-module implementation.
- The Linux application was tested before repackaging. integration/linux-run.log and graphs/ubuntu-metrics.json document the respective QEMU and VMware runs.
- xv6/ contains the syscall design note only. There is no kernel baseline or validated syscall patch set in this branch. See patches/README.md.
- The earlier module notes describe standalone development. Use the commands above for integrated operation.
