# Keep the original Linux paths while storing source by registration number.
.PHONY: all group layout qt clean bench
all: group
layout:
	@for pair in acceptor:module1-242821 cgi:module2-242728 cache:module3-242689; do \
		name=$${pair%:*}; dest=$${pair#*:}; \
		if [ ! -e "$$name" ]; then ln -s "$$dest" "$$name" || exit 1; fi; \
		test "$$(readlink "$$name")" = "$$dest" || { echo "Conflicting path $$name"; exit 1; }; \
	done
group: layout
	$(MAKE) -f integration/linux.mk group
qt: group
	mkdir -p build
	cd build && $(QMAKE) ../app/MWS.pro && $(MAKE)
QMAKE ?= qmake6
bench: layout
	mkdir -p build
	$(CC) -std=c11 -D_XOPEN_SOURCE=700 -O1 -I. graphs/bench.c acceptor/request_queue.c cache/cache_store.c -pthread -lm -o build/bench
clean: layout
	$(MAKE) -f integration/linux.mk clean
	$(MAKE) -C cgi clean
	rm -f cache/*.o cache/cache_server cache/log_archiver build/bench
