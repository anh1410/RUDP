CC      ?= gcc
CFLAGS  ?= -O2 -g
CFLAGS  += -std=c11 -Wall -Wextra -Wpedantic -Werror -Iinclude \
           -D_DEFAULT_SOURCE -D_POSIX_C_SOURCE=200809L -pthread
LDFLAGS += -pthread

COMMON  = build/packet.o build/net.o

all: bin/rudp_send bin/rudp_recv bin/test_packet

build/%.o: src/%.c include/rudp.h | build
	$(CC) $(CFLAGS) -c $< -o $@

bin/rudp_send: build/sender.o $(COMMON) | bin
	$(CC) $^ -o $@ $(LDFLAGS)

bin/rudp_recv: build/receiver.o $(COMMON) | bin
	$(CC) $^ -o $@ $(LDFLAGS)

bin/test_packet: tests/test_packet.c $(COMMON) | bin
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS)

build bin:
	mkdir -p $@

test: all
	./bin/test_packet
	./tests/run_transfers.sh

clean:
	rm -rf build bin

.PHONY: all test clean
