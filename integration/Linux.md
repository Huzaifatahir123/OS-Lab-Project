# MWS Control Room • B15

## Run in Ubuntu

Extract the archive to a fresh folder outside the existing checkout. Stop any other MWS instances first because the FIFO paths and rate limiter are shared across processes on the same Linux system. Open the extracted folder in VS Code. In the integrated terminal run

    bash integration/run.sh

The script builds the group, runs local checks with Python and opens Firefox or the default browser. For subsequent starts without tests use

    ./integration/group_launcher 8081 fifo

Visit http://127.0.0.1:8081/ in Ubuntu Firefox. Use Ctrl+C in the launcher terminal to shut down. To start with the other policies use

    CGI_MODE=prefork EVICTION=lfu ./integration/group_launcher 8081 srpt

For a quick check in another Ubuntu terminal with no competing traffic, run

    python3 integration/check.py 8081

The check temporarily increases the token rate and exercises both CGI modes. It restores the mode and rate on exit. Use a fresh session with the original 2x burst ratio. Only run trusted local scripts. The integrated launcher listens on loopback only. Controls are local and unauthenticated. Do not expose it through a proxy.

## Read a traffic spike

Hover over Request volume or focus it and use the arrow keys. Click or tap to pin a sample. Press Escape to release it. The tooltip shows the local time at the end of the interval. Request rate is completed requests divided by the measured interval. CGI results and cache lookups are changes between polls. Queue depth and worker activity are instantaneous readings at the end of the interval.

Recent activity retains the last 150 local rows and highlights the pinned interval when still present. The list starts after the first successful poll. It combines events between polls, including the latest CGI result, and cannot reconstruct every request. Use the search field to filter by module, script or result. Refreshing starts a new browser history. The time filters preserve up to 15 minutes of available samples.

## Demo

1. Open the dashboard, then open /cgi-bin/hello.sh?demo=1 in a second tab. Watch the CGI result and M3 log count. Very fast scripts may finish between one-second polls.
2. Request the same static file twice. A cold lookup warms M3, then a hit serves the cached body. Refresh the source snapshot when changing assets. M3 can reload old assets after restart. For development use a fresh extracted directory.
3. Switch FIFO or SRPT with an empty queue. SRPT here orders queued jobs by estimated bytes without interrupting running work. Switching CGI mode chooses the dispatch path for new requests. Both monitor threads and the warm pool are initialized at group startup. LRU or LFU takes effect on the next maintenance tick.
4. Rate Shield charges one token per regular request and five per CGI. Depletion bans a client for 60 seconds. Local metrics and control requests stay available. Keep the dashboard open during lockdown. If necessary, recover from Ubuntu with

       curl -fsS -H 'Content-Type: application/x-mws' --data unlock http://127.0.0.1:8081/api/control
       curl -fsS -H 'Content-Type: application/x-mws' --data unban=127.0.0.1 http://127.0.0.1:8081/api/control

5. Flush snapshot saves the cache and limiter state and resets M3 counters. It does not purge cached files. The event list shows locally observed changes, so it may combine multiple requests between samples.

## Measurement details

M1 counts completed application requests, excluding control, metrics, malformed and rate-rejected requests. Mean latency covers acceptance through handling, including queue time. Occupancy is instantaneous. Utilization is busy time divided by listener uptime. The open socket count excludes the current metrics call. Rates are successive count differences divided by elapsed browser time. Cache occupancy is the bytes tracked by M3 in MiB. The CGI duration and status are the last result. The IP list shows token balance at the last request. These are separate samples across processes.

The launcher inherits two unnamed response pipes and a private memory mapping, retaining the three common.h FIFOs and the shared limiter. The CGI reader correlates replies by request ID. The listener watchdog resets M1 totals and scheduler on restart. If either service exits, the launcher shuts down the group. Cache and CGI telemetry are absent in standalone M1.

## Provenance and verification

Compared with Huzaifatahir123/OS-Lab-Project main 2c3ed94 and dev 8d14bdf. Main includes both modules. Dev lacks cache. The original starter C files for M2 and M3 matched main. M1 uses the starter with integration changes. The dashboard is based on the later Graphite files retrieved from the running guest. common.h matches main. Keep the dirty VM checkout intact. Review changes per module on feature branches and reconcile the shared Makefile and integration folder together before a PR to dev. The older module notes describe their standalone baselines.

The original VMware endpoint changed from 3 to 53 after 50 curl requests. The integrated code was cross-compiled with Zig cc targeting x86_64 Linux musl, then exercised in isolated Linux under QEMU. See integration/linux-run.log for raw observations. A DOM test replayed the actual responses against app.js, including an M1-only fallback. Both eight-request runs reached 8 active, 4 queued and 4 busy. They used different process modes and do not establish a speed ranking. Tests included simultaneous CGI, a 504 and successful follow-up, 429, unban, snapshot reset, watchdog restart and shutdown. The timeout and delay fixtures lived in the test VM only.

Ubuntu GCC compiled all three modules. The initial Ubuntu check passed 50 static requests and eight CGI requests with 49 hits and one miss. The wrapper then stopped because curl was absent. The revised launcher passed the same checks in Ubuntu, then ran hello.py with HTTP 200 in 17 ms. Firefox opened the dashboard. The test snapshot in integration/ubuntu-metrics.json was captured before Firefox loaded any assets. The optional recovery examples above require curl. Eviction under memory pressure and restoration across reboot remain unverified. The repository only supplies an xv6 README. No kernel code or xv6 syscalls are included.
