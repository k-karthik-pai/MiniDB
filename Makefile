CC = gcc
CFLAGS = -std=c17 -O2 -Wall -Wextra -Wpedantic
CPPFLAGS = -Isrc
ifeq ($(OS),Windows_NT)
EXT = .exe
PYTHON = py
else
EXT =
PYTHON = python3
endif

ENGINE = src/pager.c src/table.c src/tree.c
HEADERS = src/db.h src/internal.h

.PHONY: all test benchmark
all: minidb$(EXT) minidb-bench$(EXT)

minidb$(EXT): $(ENGINE) $(HEADERS) src/cli.c
	$(CC) $(CPPFLAGS) $(CFLAGS) $(ENGINE) src/cli.c -o $@

minidb-bench$(EXT): $(ENGINE) $(HEADERS) benchmark/bench.c
	$(CC) $(CPPFLAGS) $(CFLAGS) $(ENGINE) benchmark/bench.c -o $@

test: minidb$(EXT)
	$(PYTHON) tests/test_minidb.py

benchmark: minidb-bench$(EXT)
	$(PYTHON) benchmark/run.py

