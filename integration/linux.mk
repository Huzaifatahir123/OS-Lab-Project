CC := gcc
CPPFLAGS := -I.
CFLAGS := -std=c11 -D_XOPEN_SOURCE=700 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Wpedantic -O2 -g
LDLIBS := -pthread -lrt

SOURCES := acceptor/main.c acceptor/watchdog.c acceptor/acceptor.c \
           acceptor/worker.c acceptor/request_queue.c acceptor/http.c \
           acceptor/rate_limiter.c acceptor/ipc.c cache/rate_limit.c
OBJECTS := $(SOURCES:.c=.o)

.PHONY: all clean

all: mws

.PHONY: group
group: mws integration/group_launcher
	$(MAKE) -C cache
	$(MAKE) -C cgi

integration/group_launcher: integration/group_launcher.c integration/live.h acceptor/rate_limiter.o
	$(CC) $(CPPFLAGS) $(CFLAGS) $< acceptor/rate_limiter.o -o $@ $(LDLIBS)

cache/rate_limit.o: cache/cache.h common.h
acceptor/worker.o: integration/live.h

mws: $(OBJECTS)
	$(CC) $(CFLAGS) $(OBJECTS) -o $@ $(LDLIBS)

acceptor/%.o: acceptor/%.c acceptor/server.h common.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

clean:
	rm -f $(OBJECTS) mws integration/group_launcher
