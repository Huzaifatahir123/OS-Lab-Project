CC := gcc
CPPFLAGS := -I.
CFLAGS := -std=c11 -D_XOPEN_SOURCE=700 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Wpedantic -O2 -g
LDLIBS := -pthread -lrt

SOURCES := acceptor/main.c acceptor/watchdog.c acceptor/acceptor.c \
           acceptor/worker.c acceptor/request_queue.c acceptor/http.c \
           acceptor/rate_limiter.c acceptor/ipc.c
OBJECTS := $(SOURCES:.c=.o)

.PHONY: all clean

all: mws

mws: $(OBJECTS)
	$(CC) $(CFLAGS) $(OBJECTS) -o $@ $(LDLIBS)

acceptor/%.o: acceptor/%.c acceptor/server.h common.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

clean:
	rm -f $(OBJECTS) mws
