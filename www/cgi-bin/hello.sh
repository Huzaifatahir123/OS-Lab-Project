#!/bin/sh
printf 'Content-Type: text/plain\r\n\r\n'
printf 'Hello from Huzaifa CGI module (shell script).\n'
printf 'REQUEST_METHOD=%s\n' "$REQUEST_METHOD"
printf 'QUERY_STRING=%s\n' "$QUERY_STRING"
