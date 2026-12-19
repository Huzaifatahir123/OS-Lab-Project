"""Run in a fresh local group with no other traffic. Uses Python 3 standard library."""
import concurrent.futures as cf
import json
import sys
import time
import urllib.request as http

base = "http://127.0.0.1:" + (sys.argv[1] if len(sys.argv)>1 else "8081")

def get(path):
    with http.urlopen(base+path, timeout=12) as response:
        return response.read()

def metrics():
    return json.loads(get("/api/metrics"))

def control(command):
    request = http.Request(base+"/api/control", command.encode(),
                           {"Content-Type": "application/x-mws"})
    with http.urlopen(request,timeout=5) as response:
        assert json.load(response)["accepted"]

before = metrics()
assert before["source"] == "m1" and before["controls"]
old_rate = before["shield"]["rate"]
assert not before["shield"]["lockdown"] and not any(e["banned"] for e in before["shield"]["entries"])
try:
    control("rate=120")
    time.sleep(1.2)
    with cf.ThreadPoolExecutor(10) as pool:
        for batch in range(5):
            pages = list(pool.map(get, ["/"]*10))
            assert pages[0] and all(page == pages[0] for page in pages)
    for mode in ("ondemand","prefork"):
        control(mode)
        queries = ["case="+str(i) for i in range(4)]
        with cf.ThreadPoolExecutor(4) as pool:
            replies = list(pool.map(get, ["/cgi-bin/hello.sh?"+q for q in queries]))
        for q,body in zip(queries,replies):
            assert ("QUERY_STRING="+q).encode() in body
    time.sleep(0.8)
    after = metrics()
    assert after["requestsTotal"]-before["requestsTotal"]==58
    assert after["cgi"]["count"]-before["cgi"]["count"]==8
    assert after["cache"]["hits"]-before["cache"]["hits"]>=49
    assert after["cache"]["cgiLogs"]-before["cache"]["cgiLogs"]==8
    print(json.dumps(after,indent=2))
    print("PASS: 50 static requests, 8 correlated CGI replies, cache and log counts")
finally:
    control(before["cgi"]["mode"])
    control("rate="+str(old_rate))
