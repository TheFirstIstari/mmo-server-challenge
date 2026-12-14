CC ?= cc
CSTD = -std=gnu11 -D_GNU_SOURCE
WARN = -Wall -Wextra -Werror -Wno-unused-parameter
OPT = -O3 -march=native -flto -ffp-contract=off
CFLAGS ?= $(CSTD) $(WARN) $(OPT)
LDFLAGS = -pthread -lm

SRC = $(filter-out src/test_%.c,$(wildcard src/*.c))
TESTS = $(patsubst src/test_%.c,build/test_%,$(wildcard src/test_*.c))
TESTS_SAN = $(patsubst src/test_%.c,build/test_%-san,$(wildcard src/test_*.c))

all: bin/abyss-server

bin/abyss-server: $(SRC) | bin
	$(CC) $(CFLAGS) -o $@ $(SRC) $(LDFLAGS)

LIB = src/proto.c src/util.c src/udp.c src/sim.c src/fanout.c src/game.c src/terrain.c src/tx.c

build/test_%: src/test_%.c $(LIB) | build
	$(CC) $(CSTD) -g -O1 -Wall -Wextra -Werror -o $@ $^ $(LDFLAGS)

build/test_%-san: src/test_%.c $(LIB) | build
	$(CC) $(CSTD) -g -O1 -Wall -Wextra -Werror -fsanitize=address,undefined -o $@ $^ $(LDFLAGS)

test: $(TESTS) $(TESTS_SAN)
	for t in $(TESTS) $(TESTS_SAN); do ./$$t || exit 1; done

bin build:
	mkdir -p $@

clean:
	rm -rf bin build

.PHONY: all test clean
