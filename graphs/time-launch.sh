#!/bin/bash
set -eu
mkdir -p build
python3 - <<'PY'
from pathlib import Path
p = Path('cgi/cgi_handler.c').read_text()
before='    if (launch_script(script,'
after='    if(live) live->pid[monitor_index+(server->prefork_worker_mode?16:0)]=child;'
assert p.count(before)==p.count(after)==1
p=p.replace(before,'    struct timespec t0,t1; clock_gettime(CLOCK_MONOTONIC,&t0);\n'+before)
p=p.replace(after,'    clock_gettime(CLOCK_MONOTONIC,&t1); fprintf(stderr,"SPAWN,%lld\\n",(long long)(t1.tv_sec-t0.tv_sec)*1000000+(t1.tv_nsec-t0.tv_nsec)/1000);\n'+after)
Path('build/timed.c').write_text(p)
PY
cc -std=c11 -D_XOPEN_SOURCE=700 -D_POSIX_C_SOURCE=200809L -O1 -Icgi build/timed.c cgi/cgi_dispatcher.c cgi/cgi_prefork.c cgi/cgi_queue.c cgi/cgi_server.c -pthread -lrt -o cgi/cgi_server
