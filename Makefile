CC ?= cc
CFLAGS ?= -std=c11 -D_GNU_SOURCE -O2 -Wall -Wextra -Wno-unused-parameter
PREFIX ?= /usr/local

SRC = compiler/base.c compiler/lex.c compiler/parse.c compiler/check.c \
      compiler/gen.c compiler/fmt.c compiler/main.c compiler/runtime_blob.c

all: lyn

compiler/runtime_blob.c: runtime/lyn_runtime.h runtime/rt_core.c runtime/rt_json.c \
                         runtime/rt_crypto.c runtime/rt_db.c runtime/rt_http.c \
                         runtime/rt_ai.c runtime/rt_glue.c scripts/embed_runtime.py
	python3 scripts/embed_runtime.py runtime > compiler/runtime_blob.c

lyn: compiler/runtime_blob.c $(SRC)
	$(CC) $(CFLAGS) -o lyn $(SRC)

install: lyn
	install -d $(PREFIX)/bin
	install -m 0755 lyn $(PREFIX)/bin/lyn

test: lyn
	python3 tests/run_tests.py

clean:
	rm -f lyn compiler/runtime_blob.c

.PHONY: all install test clean
