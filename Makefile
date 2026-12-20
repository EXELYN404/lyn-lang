CC ?= cc
CFLAGS ?= -std=c11 -D_GNU_SOURCE -O2 -Wall -Wextra -Wno-unused-parameter
PREFIX ?= /usr/local

SRC = compiler/base.c compiler/lex.c compiler/parse.c compiler/check.c \
      compiler/gen.c compiler/fmt.c compiler/prove.c compiler/main.c compiler/lsp.c compiler/runtime_blob.c

all: lyn

compiler/runtime_blob.c: runtime/lyn_runtime.h runtime/rt_core.c runtime/rt_json.c \
                         runtime/rt_crypto.c runtime/rt_db.c runtime/rt_http.c runtime/rt_net.c runtime/rt_concurrency.c \
                         runtime/rt_std.c runtime/rt_ai.c runtime/rt_glue.c scripts/embed_runtime.py
	python3 scripts/embed_runtime.py runtime > compiler/runtime_blob.c

lyn: compiler/runtime_blob.c $(SRC) compiler/lyn.h
	$(CC) $(CFLAGS) -o lyn $(SRC)

install: lyn
	install -d $(PREFIX)/bin $(PREFIX)/share/lyn
	install -m 0755 lyn $(PREFIX)/bin/lyn
	rm -rf $(PREFIX)/share/lyn/runtime $(PREFIX)/share/lyn/std
	cp -R runtime $(PREFIX)/share/lyn/runtime
	cp -R std $(PREFIX)/share/lyn/std
	chmod -R a+rX $(PREFIX)/share/lyn/runtime $(PREFIX)/share/lyn/std
	install -m 0644 SPEC.md $(PREFIX)/share/lyn/SPEC.md

test: lyn
	python3 tests/run_tests.py

clean:
	rm -f lyn compiler/runtime_blob.c

.PHONY: all install test clean
