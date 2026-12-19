#!/usr/bin/env python3
import os

body = (
    "Hello from Huzaifa CGI module (Python script).\n"
    f"REQUEST_METHOD={os.environ.get('REQUEST_METHOD', '')}\n"
    f"QUERY_STRING={os.environ.get('QUERY_STRING', '')}\n"
)
print("Content-Type: text/plain; charset=utf-8")
print()
print(body, end="")
