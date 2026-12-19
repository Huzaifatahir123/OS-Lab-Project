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

## Qt desktop window

On Ubuntu use a normal desktop account. The packages for this build include build-essential, qt6-base-dev, qt6-webengine-dev, qmake6, libgl-dev and curl. Run these commands from the project root with the server initially stopped.

    make qt
    ./integration/group_launcher 8081 fifo

In another terminal in the same folder run

    ./build/MWS

To check the five tabs automatically, close the window, leave the server running with default settings, then run

    sh app/test-qt.sh

The script sends two static requests and one CGI query. The --smoke-test option opens the Qt window, selects all five tabs and checks visibility and live values. Look for five PASS lines and qt-overview.png. Close the server with Ctrl+C. A headless Linux test cannot verify the display driver on the demo computer.

## xv6 demo

In another terminal run make -C xv6 qemu. Inside xv6, run nettest, limittest and cachetest in turn. See [patch instructions](patches/README.md) for dependencies, clean patch verification, authorship and API details.

## Evidence and boundaries

- report/B15-Report.pdf contains the architecture, module chapters, integration tests and team roles. Screenshots are in report/screens.
- graphs/ contains the benchmark harness, CSV data and graphs. Read graphs/README.md before comparing results.
- extra-feature/ describes the mapped rate limiter and its cross-module implementation.
- The original Linux application was tested on Ubuntu and QEMU. integration/linux-run.log and graphs/ubuntu-metrics.json document the respective QEMU and VMware runs.
- The Qt and xv6 checks use separate Linux and xv6 guests. See report/screens, patches/boot.txt and app/qt-test.txt.
- The earlier module notes describe standalone development. Use the commands above for integrated operation.
