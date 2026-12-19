#!/bin/sh
# Run from the project root while the group launcher is serving on 8081.
set -eu
test -x ./build/MWS || { echo 'Build with make qt first.' >&2; exit 1; }
url=http://127.0.0.1:8081
for path in index.html index.html 'cgi-bin/hello.sh?qt'; do
    curl -fsS --max-time 12 "$url/$path" >/dev/null
done
./build/MWS --smoke-test
