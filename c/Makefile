CC      ?= clang
CFLAGS  ?= -O2 -g -Wall -Wextra -Wno-unused-parameter -Wno-deprecated-declarations -fobjc-arc
SRC      = src/util.c src/core.c src/main.m
OUT      = build/worktree-manager

all: $(OUT)

$(OUT): $(SRC) src/util.h src/core.h
	@mkdir -p build
	$(CC) $(CFLAGS) -std=gnu11 -o $@ $(SRC) -framework Cocoa -framework WebKit -lpthread

test: $(OUT)
	bash tests/e2e.sh $(OUT)

clean:
	rm -rf build

.PHONY: all test clean
