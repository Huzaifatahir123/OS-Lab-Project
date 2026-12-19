CC ?= gcc
CPPFLAGS += -I..
CFLAGS ?= -std=c11 -D_XOPEN_SOURCE=700 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Wpedantic -O2 -g
LDLIBS += -pthread -lrt

SOURCES = cgi_server.c cgi_dispatcher.c cgi_queue.c cgi_handler.c cgi_prefork.c
OBJECTS = $(SOURCES:.c=.o)

.PHONY: all clean
all: cgi_server

cgi_server: $(OBJECTS)
	$(CC) $(CFLAGS) $(OBJECTS) -o $@ $(LDLIBS)

%.o: %.c server.h ../common.h ../integration/live.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

clean:
	rm -f $(OBJECTS) cgi_server
