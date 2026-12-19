CC ?= gcc
CPPFLAGS += -I..
CFLAGS ?= -std=c11 -D_XOPEN_SOURCE=700 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Wpedantic -O2 -g
LDLIBS += -pthread -lrt

SOURCES = cache_server.c cache_ipc.c cache_store.c cache_persist.c rate_limit.c log_archiver.c
OBJECTS = $(SOURCES:.c=.o)

.PHONY: all clean
all: cache_server log_archiver

cache_server: $(filter-out log_archiver.o,$(OBJECTS))
	$(CC) $(CFLAGS) $(filter-out log_archiver.o,$(OBJECTS)) -o $@ $(LDLIBS)

log_archiver: log_archiver.o
	$(CC) $(CFLAGS) log_archiver.o -o $@ $(LDLIBS)

%.o: %.c cache.h ../common.h ../integration/live.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

clean:
	rm -f $(OBJECTS) cache_server log_archiver cache_snapshot.bin rate_limiter_state.bin server_stats.log
