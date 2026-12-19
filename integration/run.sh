#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
if pgrep -x 'mws|cgi_server|cache_server|group_launcher' >/dev/null; then
  echo "An MWS process is already running. Stop it before starting another group."
  exit 1
fi
python3 - <<'PY'
import socket
with socket.socket() as sock:
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.bind(('127.0.0.1', 8081))
PY
make -B group
./integration/group_launcher 8081 fifo &
pid=$!
trap 'kill -TERM "$pid" 2>/dev/null || true; wait "$pid" || true' EXIT
trap 'exit 0' INT TERM
python3 - <<'PY'
import json, time, urllib.request
for i in range(80):
    try:
        with urllib.request.urlopen('http://127.0.0.1:8081/api/metrics',timeout=2) as r:
            sample=json.load(r)
        if all(k in sample for k in ('acceptor','cache','cgi','shield')):
            break
    except OSError:
        pass
    time.sleep(.25)
else:
    raise SystemExit('Group failed to become ready')
PY
kill -0 "$pid"
if ! python3 integration/check.py 8081; then
  echo 'Integration test failed. Leaving the dashboard available for diagnosis.'
fi
if ! python3 - <<'PY'
import urllib.request, json, time, os
base='http://127.0.0.1:8081/'
with urllib.request.urlopen(base+'cgi-bin/hello.py?ubuntu=1',timeout=10) as r:
    body=r.read()
assert b'QUERY_STRING=ubuntu=1' in body, body[:120]
time.sleep(.7)
with urllib.request.urlopen(base+'api/metrics',timeout=4) as r:
    m=json.load(r)
assert m['cgi']['script']=='/cgi-bin/hello.py' and m['cgi']['status']==200
print('PASS: Python CGI, HTTP 200, duration',m['cgi']['durationMs'],'ms')
if os.environ.get('MWS_REPORT'):
    with open(os.environ['MWS_REPORT'],'w') as out:
        json.dump(m,out,indent=2)
PY
then echo 'Python CGI check failed. Check the CGI panel.'; fi
echo "Ready at http://127.0.0.1:8081/ • Ctrl+C to stop"
if command -v xdg-open >/dev/null; then xdg-open http://127.0.0.1:8081/ >/dev/null 2>&1 & fi
wait "$pid"
